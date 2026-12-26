#include "VoxelPyramidStore.h"
#include "PyramidCacheRead.h"
#include "AnvilDynamicMaterials.h"
#include "VoxelClipmapActor.h"
#include "VoxGlintWorkScheduling.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "ClipmapPackedData.h"
#include "Algo/AllOf.h"
#include "Async/ParallelFor.h"
#include "Compression/lz4.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/Crc.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

namespace MinecraftVoxelClipmap
{
static FPyramidCell ReducePyramidCellWithLut(const FPyramidCell (&Children)[8],
    int32 ChildSize, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut, uint8* WideWaterTopDrop = nullptr);

namespace
{
using namespace MinecraftAnvil;
constexpr uint32 FormatVersion = 7; // Wet cells retain their source water elevation.
constexpr char Magic[8] = {'V', 'G', 'P', 'Y', 'R', '0', '0', '1'};
constexpr uint64 MaterialFooterMagic = 0x324C4F434D444756ull;
constexpr int32 RegionBlocks = RegionEdge * ChunkEdge;
constexpr int32 BaseBricks = RegionBlocks / TileEdge;
enum class EBrickKind : uint8 { Air, Uniform, OccludedSolid, Palette };

#pragma pack(push, 1)
struct FDiskHeader
{
    char MagicBytes[8]{};
    uint32 Version = FormatVersion;
    uint64 MaterialLutHash = 0;
    int32 MinY = 0, MaxY = 0; // Inclusive.
    uint8 AnvilHeader[RegionHeaderBytes]{};
    uint32 HeaderCRC32 = 0;
    uint64 LevelOffsets[LevelCount]{};
    uint64 Generation = 0;
    uint32 DirectoryCRC32 = 0;
    uint8 Columns[RegionColumnCount]{};
};

struct FDiskMaterialFooter
{
    uint64 MagicBytes = MaterialFooterMagic;
    uint64 Generation = 0;
    uint64 SceneStamp = 0;
    uint64 BiomeStamp = 0;
    uint8 DynamicColumns[RegionColumnCount]{};
    uint32 CRC = 0;

    uint32 ComputeCRC() const { return FCrc::MemCrc32(this, offsetof(FDiskMaterialFooter, CRC)); }
};

struct FDirectoryEntry
{
    uint64 Offset = 0;
    uint32 Bytes = 0, RawBytes = 0, CRC32 = 0;
    FPyramidCell Uniform;
    EBrickKind Kind = EBrickKind::Air;
    uint8 AllOpaque = 0;
    uint16 HasGeometry = 0;
};
#pragma pack(pop)
static_assert(sizeof(FDirectoryEntry) == 32);

struct FEncodedBrick
{
    FDirectoryEntry Entry;
    TArray<uint8> Payload;
    int64 ScratchOffset = 0;
};

int32 DivFloor(int32 Value, int32 Divisor)
{
    return Value / Divisor - (Value % Divisor < 0);
}

int32 IndexInBrick(int32 X, int32 Y, int32 Z)
{
    return (Y * TileEdge + Z) * TileEdge + X;
}

FPackedClipmapMaterialGpu PackVisual(FCanonicalBlockVisualProps Props)
{
    const uint32 Flags = (Props.bVegetation ? PackedVegetation : 0u) | (Props.bEmissive ? PackedEmissive : 0u);
    return {Props.LinearAlbedoRGB8, uint32(Props.Roughness) | ((Props.bVegetation ? 18u : 9u) << 8) | (Flags << 16)};
}

int32 PackedChannel(uint32 Material, int32 Channel, uint32 Albedo)
{
    const uint32 Id = Material & 4095u;
    const int32 Tint = (Material >> (12 + 4 * Channel)) & 15;
    const int32 Base = !(Material & PyramidWater) && IsCanonicalVisualMaterialId(Id)
        ? int32((Albedo >> (8 * Channel)) & 255u)
        : int32((((Id >> (2 * Channel)) & 3u) << 6) | 63u);
    return (Base * Tint * Tint + 112) / 225;
}

uint16 QuantizeTint(uint32 LinearMaterial)
{
    // Same perceptual residual as the packed shader. The mip reducer works in linear RGB first.
    static const auto TintForByte = []
    {
        TStaticArray<uint8, 256> Table;
        for (int32 I = 0; I < 256; ++I)
            Table[I] = uint8(FMath::RoundToInt(15.0f * FMath::Sqrt(float(I) / float(I | 63))));
        return Table;
    }();
    return TintForByte[LinearMaterial & 255] | (TintForByte[(LinearMaterial >> 8) & 255] << 4)
        | (TintForByte[(LinearMaterial >> 16) & 255] << 8);
}

// Each albedo bucket can generate only this suffix of the perceptual tint ramp.
// Compact its reachable (bucket, tint) pairs into five bits without changing the tint.
constexpr uint32 WetTintFirst[] = {0, 11, 12, 13};
constexpr uint32 WetColorStart[] = {0, 16, 21, 25};
constexpr uint32 WetColorCount = 28;

uint32 EncodePyramidWaterColor(uint32 Material)
{
    uint32 Color = 0;
    for (uint32 Channel = 0; Channel < 3; ++Channel)
    {
        const uint32 Bucket = (Material >> (2 * Channel)) & 3u;
        const uint32 Tint = (Material >> (12 + 4 * Channel)) & 15u;
        checkSlow(Tint >= WetTintFirst[Bucket]);
        const uint32 Code = WetColorStart[Bucket] + Tint - WetTintFirst[Bucket];
        Color |= Code << (5 * Channel);
    }
    return Color;
}

struct FColorAccumulator
{
    int32 RGB[3]{};
    int32 Rough = 0, Sky = 0, Weight = 0, SurfaceTop = -1, Count = 0;
    bool bOpaque = false, bVeg = false, bEmissive = false;
    uint16 CanonIds[8]{};
    int32 CanonWeights[8]{};
    int32 CanonTint[8][3]{};
    int32 CanonCount = 0;

    void Add(uint32 Material, int32 Height, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut)
    {
        if (!(Material & PyramidPresent)) return;
        const bool bSurface = (Material & PyramidSurface) != 0;
        const int32 W = bSurface ? 4 : 1;
        const uint32 Id = Material & 4095u;
        uint32 Albedo = 0;
        if (!(Material & PyramidWater) && IsCanonicalVisualMaterialId(Id))
        {
            const int32 DynamicSlot = int32(Id - CanonicalVisualIdBase) - GetCanonicalBlockVisualCount();
            const FPackedClipmapMaterialGpu Gpu = DynamicLut.IsValidIndex(DynamicSlot)
                ? DynamicLut[DynamicSlot] : GetPackedClipmapMaterial(Id);
            Albedo = Gpu.LinearAlbedoRGB8;
            Rough += W * int32(((Gpu.Properties & 255u) * 7u + 127u) / 255u);
            const uint32 Flags = Gpu.Properties >> 16u;
            bVeg |= (Flags & PackedVegetation) != 0;
            bEmissive |= (Flags & PackedEmissive) != 0;
            const uint16 VisIdx = uint16(Id - CanonicalVisualIdBase);
            const int32 CanonW = W * (Height > 0 ? 2 : 1);
            int32 Slot = INDEX_NONE;
            for (int32 I = 0; I < CanonCount; ++I)
            {
                if (CanonIds[I] == VisIdx) { Slot = I; break; }
            }
            if (Slot == INDEX_NONE && CanonCount < 8)
            {
                Slot = CanonCount++;
                CanonIds[Slot] = VisIdx;
                CanonWeights[Slot] = 0;
                CanonTint[Slot][0] = CanonTint[Slot][1] = CanonTint[Slot][2] = 0;
            }
            if (Slot != INDEX_NONE)
            {
                CanonWeights[Slot] += CanonW;
                for (int32 C = 0; C < 3; ++C)
                {
                    CanonTint[Slot][C] += CanonW * int32((Material >> (12 + 4 * C)) & 15u);
                }
            }
        }
        else
        {
            Rough += W * ((Material >> 6) & 7);
            bVeg |= (Material & (PackedVegetation << 9)) != 0;
            bEmissive |= (Material & (PackedEmissive << 9)) != 0;
        }
        for (int32 Channel = 0; Channel < 3; ++Channel) RGB[Channel] += W * PackedChannel(Material, Channel, Albedo);
        Sky += W * ((Material >> 24) & 15);
        bOpaque |= (Material & PyramidOpaque) != 0;
        if (bSurface) SurfaceTop = FMath::Max(SurfaceTop, Height);
        Weight += W;
        ++Count;
    }

    uint32 Pack(bool bWater, bool bSurface) const
    {
        if (!Weight) return 0;
        const uint8 AvgSky = uint8((Sky + Weight / 2) / Weight);
        if (!bWater && CanonCount > 0)
        {
            int32 Best = 0;
            for (int32 I = 1; I < CanonCount; ++I)
            {
                if (CanonWeights[I] > CanonWeights[Best]) Best = I;
            }
            const int32 BW = CanonWeights[Best];
            uint16 AvgTint = 0;
            for (int32 C = 0; C < 3; ++C)
            {
                const int32 V = FMath::Clamp((CanonTint[Best][C] + BW / 2) / BW, 0, 15);
                AvgTint |= uint16(V) << (4 * C);
            }
            return MakePyramidCanonicalMaterial(CanonIds[Best], AvgTint, AvgSky, bOpaque, bSurface);
        }
        uint32 Linear = 0;
        for (int32 Channel = 0; Channel < 3; ++Channel)
            Linear |= uint32((RGB[Channel] + Weight / 2) / Weight) << (8 * Channel);
        Linear |= ((Rough * 31 + Weight * 7 / 2) / (Weight * 7)) << 24;
        if (bWater) Linear |= MaterialWater;
        if (bOpaque) Linear |= MaterialOpaque;
        if (bEmissive) Linear |= MaterialEmissive;
        return MakePyramidMaterial(Linear, AvgSky, bVeg, bSurface);
    }
};

bool IsValidCell(const FPyramidCell& Cell)
{
    const bool bValidSolid = !Cell.Solid || (Cell.Solid & (PyramidPresent | PyramidWater)) == PyramidPresent
        || ((Cell.Solid & (PyramidKnownAirSky | PyramidKnownAirBlock))
            && !(Cell.Solid & ~(PyramidSkyMask | PyramidKnownAirSky | PyramidKnownAirBlock)));
    if (!bValidSolid) return false;
    if (Cell.Water & PyramidPresent)
        return (Cell.Water & 31u) < WetColorCount && ((Cell.Water >> 5) & 31u) < WetColorCount
            && ((Cell.Water >> 10) & 31u) < WetColorCount;
    return !(Cell.Water & ~PyramidDryLightMask)
        && (!(Cell.Water >> 4) || (Cell.Solid & PyramidPresent))
        && (!(Cell.Water & 15) || ((Cell.Solid & PyramidPresent) ? !(Cell.Solid & PyramidOpaque)
            : (Cell.Solid & PyramidKnownAirBlock) != 0));
}

bool IsOpaque(const FPyramidCell& Cell) { return (Cell.Solid & PyramidOpaque) && !(Cell.Water & PyramidPresent); }

void BakeBrick(FEncodedBrick& Out, TConstArrayView<FPyramidCell> Cells)
{
    Out = {};
    const FPyramidCell First = Cells[0];
    if (Algo::AllOf(Cells, [First](const FPyramidCell& Cell) { return Cell == First; }))
    {
        if (First != FPyramidCell{})
        {
            Out.Entry.Uniform = First;
            Out.Entry.Kind = EBrickKind::Uniform;
            Out.Entry.AllOpaque = IsOpaque(First);
            Out.Entry.HasGeometry = SelectPyramidMaterial(First) != 0;
        }
        return;
    }
    TMap<FPyramidCell, uint16> Index;
    TArray<FPyramidCell> Palette;
    TArray<uint16> Indices;
    Indices.SetNumUninitialized(PyramidCellCount);
    bool bAllOpaque = IsOpaque(First);
    Out.Entry.HasGeometry = SelectPyramidMaterial(First) != 0;
    FPyramidCell Previous = First;
    uint16 PreviousIndex = 0;
    Index.Add(First, 0);
    Palette.Add(First);
    for (int32 I = 0; I < PyramidCellCount; ++I)
    {
        const FPyramidCell Cell = Cells[I];
        if (Cell != Previous)
        {
            uint16& Slot = Index.FindOrAdd(Cell, MAX_uint16);
            if (Slot == MAX_uint16)
            {
                Slot = uint16(Palette.Add(Cell));
                bAllOpaque &= IsOpaque(Cell);
                Out.Entry.HasGeometry |= SelectPyramidMaterial(Cell) != 0;
            }
            PreviousIndex = Slot;
            Previous = Cell;
        }
        Indices[I] = PreviousIndex;
    }
    const uint16 PaletteCount = uint16(Palette.Num());
    const bool bShortIndex = PaletteCount > 256;
    TArray<uint8> Raw;
    Raw.SetNumUninitialized(sizeof(PaletteCount) + Palette.Num() * sizeof(FPyramidCell)
        + PyramidCellCount * (bShortIndex ? 2 : 1));
    FMemory::Memcpy(Raw.GetData(), &PaletteCount, sizeof(PaletteCount));
    FMemory::Memcpy(Raw.GetData() + sizeof(PaletteCount), Palette.GetData(), Palette.Num() * sizeof(FPyramidCell));
    uint8* IndexBytes = Raw.GetData() + sizeof(PaletteCount) + Palette.Num() * sizeof(FPyramidCell);
    if (bShortIndex) FMemory::Memcpy(IndexBytes, Indices.GetData(), PyramidCellCount * sizeof(uint16));
    else for (int32 I = 0; I < PyramidCellCount; ++I) IndexBytes[I] = uint8(Indices[I]);

    Out.Payload.SetNumUninitialized(LZ4_compressBound(Raw.Num()));
    const int32 Written = LZ4_compress_default(reinterpret_cast<const char*>(Raw.GetData()),
        reinterpret_cast<char*>(Out.Payload.GetData()), Raw.Num(), Out.Payload.Num());
    check(Written > 0);
    Out.Payload.SetNum(Written);
    Out.Entry.RawBytes = Raw.Num();
    Out.Entry.Bytes = Written;
    Out.Entry.CRC32 = FCrc::MemCrc32(Raw.GetData(), Raw.Num());
    Out.Entry.Kind = EBrickKind::Palette;
    Out.Entry.AllOpaque = bAllOpaque;
}

bool UnpackBrick(const FDirectoryEntry& Entry, TConstArrayView<uint8> Encoded, FPyramidBrick& Brick, TArray<uint8>& Raw)
{
    Brick.Cells.Reset();
    Brick.Uniform = Entry.Uniform;
    Brick.bAllOpaque = Entry.AllOpaque != 0;
    if (Entry.Kind != EBrickKind::Palette) return true;
    Raw.SetNumUninitialized(Entry.RawBytes, EAllowShrinking::No);
    if (LZ4_decompress_safe(reinterpret_cast<const char*>(Encoded.GetData()), reinterpret_cast<char*>(Raw.GetData()),
        Encoded.Num(), Raw.Num()) != Raw.Num() || FCrc::MemCrc32(Raw.GetData(), Raw.Num()) != Entry.CRC32) return false;
    uint16 PaletteCount;
    FMemory::Memcpy(&PaletteCount, Raw.GetData(), sizeof(PaletteCount));
    const bool bShortIndex = PaletteCount > 256;
    const int32 PaletteBytes = int32(PaletteCount) * sizeof(FPyramidCell);
    if (PaletteCount == 0 || PaletteCount > PyramidCellCount
        || Raw.Num() != sizeof(PaletteCount) + PaletteBytes + PyramidCellCount * (bShortIndex ? 2 : 1)) return false;
    TArray<FPyramidCell, TInlineAllocator<256>> Palette;
    Palette.SetNumUninitialized(PaletteCount);
    FMemory::Memcpy(Palette.GetData(), Raw.GetData() + sizeof(PaletteCount), PaletteBytes);
    if (!Algo::AllOf(Palette, IsValidCell)) return false;
    const uint8* IndexBytes = Raw.GetData() + sizeof(PaletteCount) + PaletteBytes;
    Brick.Cells.SetNumUninitialized(PyramidCellCount, EAllowShrinking::No);
    for (int32 I = 0; I < PyramidCellCount; ++I)
    {
        uint16 Index = IndexBytes[I];
        if (bShortIndex) FMemory::Memcpy(&Index, IndexBytes + I * 2, sizeof(Index));
        if (Index >= PaletteCount) return false;
        Brick.Cells[I] = Palette[Index];
    }
    return true;
}

void ReduceBrickOctant(TArray<FPyramidCell>& Output, FIntVector Octant, const FPyramidBrick& Child,
    int32 ChildSize, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut = {}, TArrayView<uint8> WideWaterTopDrops = {})
{
    for (int32 Y = 0; Y < TileEdge / 2; ++Y)
    {
        for (int32 Z = 0; Z < TileEdge / 2; ++Z)
        {
            for (int32 X = 0; X < TileEdge / 2; ++X)
            {
                const int32 Index = IndexInBrick(Octant.X * 16 + X, Octant.Y * 16 + Y, Octant.Z * 16 + Z);
                FPyramidCell& Dest = Output[Index];
                uint8* WideDrop = WideWaterTopDrops.IsEmpty() ? nullptr : &WideWaterTopDrops[Index];
                if (Child.Cells.IsEmpty())
                {
                    Dest = Child.Uniform;
                    if (WideDrop) *WideDrop = GetPyramidWaterTopDrop(Dest);
                    continue;
                }
                const int32 At = IndexInBrick(2 * X, 2 * Y, 2 * Z);
                constexpr int32 ZStride = TileEdge, YStride = TileEdge * TileEdge;
                const FPyramidCell C[8] = {Child.Cells[At], Child.Cells[At + 1],
                    Child.Cells[At + ZStride], Child.Cells[At + ZStride + 1],
                    Child.Cells[At + YStride], Child.Cells[At + YStride + 1],
                    Child.Cells[At + YStride + ZStride], Child.Cells[At + YStride + ZStride + 1]};
                Dest = ReducePyramidCellWithLut(C, ChildSize, DynamicLut, WideDrop);
            }
        }
    }
}

IPlatformFile& CacheFiles()
{
    return IPlatformFile::GetPlatformPhysical();
}

TUniquePtr<IFileHandle> OpenCacheFile(const FString& Name)
{
    auto Opened = CacheFiles().OpenRead(*Name, PyramidCacheReadFlags);
    return Opened.HasValue() ? MoveTemp(Opened.GetValue()) : nullptr;
}

uint32 HeaderCRC(FDiskHeader Header)
{
    Header.HeaderCRC32 = 0;
    return FCrc::MemCrc32(&Header, sizeof(Header));
}

FString CacheDirectory(const FAnvilSourceSettings& Settings, FString ResolvedRegionDirectory)
{
    FPaths::NormalizeDirectoryName(ResolvedRegionDirectory);
    FPaths::CollapseRelativeDirectories(ResolvedRegionDirectory);
    FString Namespace, DimensionPath;
    if (Settings.Dimension.Split(TEXT(":"), &Namespace, &DimensionPath))
    {
        const FString Suffix = TEXT("/dimensions/") + Namespace / DimensionPath / TEXT("region");
        if (!ResolvedRegionDirectory.RemoveFromEnd(Suffix, ESearchCase::IgnoreCase))
        {
            if (!ResolvedRegionDirectory.RemoveFromEnd(TEXT("/DIM-1/region"), ESearchCase::IgnoreCase)
                && !ResolvedRegionDirectory.RemoveFromEnd(TEXT("/DIM1/region"), ESearchCase::IgnoreCase))
                ResolvedRegionDirectory.RemoveFromEnd(TEXT("/region"), ESearchCase::IgnoreCase);
        }
    }
    ResolvedRegionDirectory.ToLowerInline();
    const FTCHARToUTF8 Save(*ResolvedRegionDirectory);
    const FTCHARToUTF8 Dimension(*Settings.Dimension);
    const FString Root = Settings.PyramidDirectory.IsEmpty() ? FPaths::ProjectSavedDir() / TEXT("ClipmapPyramid")
        : Settings.PyramidDirectory;
    return FPaths::ConvertRelativePathToFull(Root) / FXxHash64::HashBuffer(Save.Get(), Save.Length()).ToString()
        / FXxHash64::HashBuffer(Dimension.Get(), Dimension.Length()).ToString();
}

int32 HeightOf(const FAnvilSourceSettings& Settings)
{
    if (Settings.DimensionHeight > 0) return Settings.DimensionHeight;
    return Settings.Dimension == TEXT("minecraft:overworld") ? 384 : 256;
}

int32 MinimumOf(const FAnvilSourceSettings& Settings)
{
    return Settings.DimensionHeight > 0 || Settings.Dimension == TEXT("minecraft:overworld") ? Settings.DimensionMinY : 0;
}
}

uint32 MakePyramidMaterial(uint32 LinearMaterial, uint8 Sky, bool bVegetation, bool bSurface)
{
    const uint32 Material = GetPackedClipmapMaterialId(LinearMaterial, bVegetation)
        | (uint32(QuantizeTint(LinearMaterial)) << 12) | (uint32(Sky) << 24) | PyramidPresent
        | (LinearMaterial & (MaterialWater | MaterialOpaque)) | (bSurface ? PyramidSurface : 0);
    if (!(Material & PyramidWater)) return Material;
    return EncodePyramidWaterColor(Material) | (Material & (PyramidSkyMask | PyramidPresent | PyramidSurface))
        | (bVegetation ? PyramidWetVegetation : 0) | ((LinearMaterial & MaterialEmissive) ? PyramidWetEmissive : 0);
}

uint32 DecodePyramidWaterWord(uint32 Word)
{
    uint32 Material = (Word & (PyramidSkyMask | PyramidPresent | PyramidSurface)) | PyramidWater | (PackedWater << 9);
    if (Word & PyramidWetVegetation) Material |= PackedVegetation << 9;
    if (Word & PyramidWetEmissive) Material |= PackedEmissive << 9;
    for (uint32 Channel = 0; Channel < 3; ++Channel)
    {
        const uint32 Code = (Word >> (5 * Channel)) & 31u;
        const uint32 Bucket = uint32(Code >= WetColorStart[1]) + uint32(Code >= WetColorStart[2])
            + uint32(Code >= WetColorStart[3]);
        const uint32 Tint = Code - WetColorStart[Bucket] + WetTintFirst[Bucket];
        Material |= (Bucket << (2 * Channel)) | (Tint << (12 + 4 * Channel));
    }
    return Material;
}
uint32 MakePyramidCanonicalMaterial(uint16 VisualIndex, uint16 BiomeTintRGB444, uint8 Sky, bool bOpaque, bool bSurface)
{
    return uint32(MakeCanonicalVisualMaterialId(VisualIndex)) | (uint32(BiomeTintRGB444 & 4095u) << 12)
        | (uint32(Sky & 15u) << 24) | PyramidPresent | (bOpaque ? PyramidOpaque : 0u) | (bSurface ? PyramidSurface : 0u);
}

uint32 DecodePyramidMaterial(uint32 Material)
{
    const uint32 Id = Material & 4095u;
    uint32 Linear = Material & (PyramidWater | PyramidOpaque);
    uint32 Albedo = 0;
    if (!(Material & PyramidWater) && IsCanonicalVisualMaterialId(Id))
    {
        const FPackedClipmapMaterialGpu Gpu = GetPackedClipmapMaterial(Id);
        Albedo = Gpu.LinearAlbedoRGB8;
        Linear |= (((Gpu.Properties & 255u) * 31u + 127u) / 255u) << 24;
        if ((Gpu.Properties >> 16u) & PackedEmissive) Linear |= MaterialEmissive;
    }
    else
    {
        Linear |= (((((Material >> 6) & 7) * 31 + 3) / 7) << 24);
        if (Material & (PackedEmissive << 9)) Linear |= MaterialEmissive;
    }
    for (int32 Channel = 0; Channel < 3; ++Channel) Linear |= uint32(PackedChannel(Material, Channel, Albedo)) << (8 * Channel);
    return Linear;
}

FPyramidCell ReducePyramidCell(const FPyramidCell (&Children)[8], int32 ChildSize)
{
    return ReducePyramidCellWithLut(Children, ChildSize, {});
}

static FPyramidCell ReducePyramidCellWithLut(const FPyramidCell (&Children)[8],
    int32 ChildSize, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut, uint8* WideWaterTopDrop)
{
    if (Children[0] == Children[1] && Children[0] == Children[2] && Children[0] == Children[3]
        && Children[0] == Children[4] && Children[0] == Children[5] && Children[0] == Children[6] && Children[0] == Children[7])
    {
        if (WideWaterTopDrop) *WideWaterTopDrop = GetPyramidWaterTopDrop(Children[0]);
        return Children[0];
    }
    FColorAccumulator Solid, Water;
    int32 HighestWaterTop = 0;
    uint32 AirSkySum = 0, KnownAir = 0, KnownLight = 0, LightEnergy = 0;
    uint32 ChildLight[8];
    for (int32 I = 0; I < 8; ++I)
    {
        Solid.Add(Children[I].Solid, I / 4, DynamicLut);
        const bool bWet = (Children[I].Water & PyramidPresent) != 0;
        if (bWet)
        {
            Water.Add(DecodePyramidWaterWord(Children[I].Water), I / 4, DynamicLut);
            const int32 Top = (I / 4 + 1) * ChildSize - GetPyramidWaterTopDrop(Children[I]);
            HighestWaterTop = FMath::Max(HighestWaterTop, Top);
        }
        const bool bAir = !(Children[I].Solid & PyramidPresent) && !bWet;
        if (bAir && (Children[I].Solid & PyramidKnownAirSky))
        {
            AirSkySum += GetPyramidNeighborSky(Children[I]);
            ++KnownAir;
        }
        ChildLight[I] = GetPyramidLight(Children[I]);
        if (bWet || (bAir ? (Children[I].Solid & PyramidKnownAirBlock) != 0 : !IsOpaque(Children[I])))
        {
            const uint32 L = ChildLight[I] & 15;
            LightEnergy += L * L * L;
            ++KnownLight;
        }
    }
    // Round the mean of the cubic receiver curve to a saved level. Known dark cells
    // count; missing or out-of-height air does not. No transcendental in the mip loop.
    uint32 Medium = 0;
    if (LightEnergy)
    {
        const uint32 Mean = (LightEnergy + KnownLight / 2) / KnownLight;
        while (Medium < 15)
        {
            const uint32 TwiceBoundary = 2 * Medium + 1;
            if (8 * Mean < TwiceBoundary * TwiceBoundary * TwiceBoundary) break;
            ++Medium;
        }
    }
    const bool bWaterSurface = Water.SurfaceTop >= 0 && Water.SurfaceTop > Solid.SurfaceTop;
    const int32 Drop = HighestWaterTop > 0 ? 2 * ChildSize - HighestWaterTop : 0;
    if (WideWaterTopDrop) *WideWaterTopDrop = uint8(Drop);
    if (!Solid.Count && !Water.Count)
    {
        // Average over known air samples so missing/out-of-bounds chunks do not decay daylight to black,
        // while explicit dark caves (PyramidKnownAirSky with Sky=0) still pull down the average.
        const uint32 Sky = KnownAir ? PyramidKnownAirSky | (((AirSkySum + KnownAir / 2) / KnownAir) << 24) : 0;
        return {Sky | (KnownLight ? PyramidKnownAirBlock : 0), Medium};
    }
    if (Water.Count > 0 && KnownAir > 0)
    {
        const int32 AvgAirSky = int32((AirSkySum + KnownAir / 2) / KnownAir);
        Water.Sky = FMath::Max(Water.Sky, AvgAirSky * Water.Weight);
    }
    FPyramidCell Parent{Solid.Pack(false, Solid.SurfaceTop >= 0 && !bWaterSurface),
        Water.Pack(true, bWaterSurface) | ((uint32(Drop) << 15) & PyramidWetTopMask)};
    uint32 Light = IsOpaque(Parent) ? 0 : Medium;
    if (Solid.Count && !Water.Count && (ChildLight[0] | ChildLight[1] | ChildLight[2] | ChildLight[3]
        | ChildLight[4] | ChildLight[5] | ChildLight[6] | ChildLight[7]))
    {
        // A road/air layer can be swallowed by a solid mip. Keep light only where a
        // lit child touches that parent face. An opaque child can forward previously
        // retained light on that same side; it never forwards to the other five sides.
        constexpr uint8 AxisBits[] = {1, 4, 2}; // Octants indexed X + 2*Z + 4*Y.
        for (uint32 Face = 0; Face < 6; ++Face)
        {
            const uint32 Bit = AxisBits[Face / 2];
            const uint32 Side = Face & 1 ? 0 : Bit;
            const uint32 Shift = 4 + Face * 4;
            uint32 Peak = 0;
            for (uint32 I = 0; I < 8; ++I)
            {
                if ((I & Bit) != Side) continue;
                const uint32 L = ChildLight[I];
                Peak = FMath::Max3(Peak, L & 15, (L >> Shift) & 15);
            }
            Light |= Peak << Shift;
        }
    }
    SetPyramidLight(Parent, Light);
    return Parent;
}

uint64 GetPyramidMaterialLutHash()
{
    static const uint64 Value = []
    {
        TArray<FPackedClipmapMaterialGpu> Table;
        Table.Reserve(ClipmapMaterialCount);
        for (uint32 Id = 0; Id < CanonicalVisualIdBase; ++Id) Table.Add(GetPackedClipmapMaterial(Id));
        for (int32 I = 0; I < GetCanonicalBlockVisualCount(); ++I)
            Table.Add(PackVisual(GetStaticCanonicalBlockVisualProps(I)));
        for (uint32 Id = CanonicalVisualIdEnd; Id < ClipmapMaterialCount; ++Id) Table.Add(GetPackedClipmapMaterial(Id));
        return FXxHash64::HashBuffer(Table.GetData(), Table.Num() * sizeof(FPackedClipmapMaterialGpu)).Hash;
    }();
    return Value;
}

uint64 GetStaticPyramidMaterialLutHash()
{
    return GetPyramidMaterialLutHash();
}

static uint64 GetLegacyPyramidMaterialLutHash()
{
    // Version 6 originally included constant defaults for the unassigned visual IDs.
    static const uint64 Value = []
    {
        TArray<FPackedClipmapMaterialGpu> Table;
        Table.Reserve(ClipmapMaterialCount);
        for (uint32 Id = 0; Id < ClipmapMaterialCount; ++Id)
            Table.Add(IsCanonicalVisualMaterialId(Id)
                ? PackVisual(GetStaticCanonicalBlockVisualProps(int32(Id - CanonicalVisualIdBase)))
                : GetPackedClipmapMaterial(Id));
        return FXxHash64::HashBuffer(Table.GetData(), Table.Num() * sizeof(FPackedClipmapMaterialGpu)).Hash;
    }();
    return Value;
}

FString GetPyramidCacheDirectory(const FAnvilSourceSettings& Settings, const FString& RegionDirectory)
{
    return CacheDirectory(Settings, RegionDirectory);
}

struct FVoxelPyramidStore::FRegion
{
    FRegion(FIntPoint InCoordinate, FString InPath, int32 InHeight)
        : Coordinate(InCoordinate), Path(MoveTemp(InPath))
    {
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
        {
            const int32 Edge = BaseBricks >> Lod;
            Starts[Lod] = EntryCount;
            EntryCount += Edge * Edge * FMath::DivideAndRoundUp(InHeight, TileEdge << Lod);
        }
    }

    int32 Index(int32 Lod, FIntVector Local) const
    {
        const int32 Edge = BaseBricks >> Lod;
        return Starts[Lod] + (Local.Y * Edge + Local.Z) * Edge + Local.X;
    }

    bool LoadHeader(const int32 ExpectedMinY, const int32 ExpectedHeight)
    {
        MaterialFooter = {};
        File = OpenCacheFile(Path);
        if (!File) return false;
        const auto Read = [this, ExpectedMinY, ExpectedHeight]
        {
            if (!File->Read(reinterpret_cast<uint8*>(&Disk), sizeof(Disk))
                || FMemory::Memcmp(Disk.MagicBytes, Magic, sizeof(Magic)) != 0 || Disk.Version != FormatVersion
                || (Disk.MaterialLutHash != GetPyramidMaterialLutHash() && Disk.MaterialLutHash != GetLegacyPyramidMaterialLutHash())
                || Disk.MinY != ExpectedMinY || Disk.MaxY != ExpectedMinY + ExpectedHeight - 1
                || Disk.Generation == 0 || Disk.HeaderCRC32 != HeaderCRC(Disk)) return false;
            const int64 Size = File->Size();
            const int64 DirectoryEnd = int64(sizeof(Disk)) + int64(EntryCount) * int64(sizeof(FDirectoryEntry));
            if (Size < DirectoryEnd) return false;
            for (int32 Lod = 0; Lod < LevelCount; ++Lod)
                if (Disk.LevelOffsets[Lod] != sizeof(Disk) + uint64(Starts[Lod]) * sizeof(FDirectoryEntry)) return false;
            for (int32 I = 0; I < RegionColumnCount; ++I)
            {
                const uint8 State = Disk.Columns[I];
                const bool bPresent = FMemory::Memcmp(Disk.AnvilHeader + I * 4, "\0\0\0", 4) != 0;
                if (State != uint8(bPresent ? EChunkStatus::Loaded : EChunkStatus::Missing)) return false;
            }
            if (Size - DirectoryEnd >= int64(sizeof(FDiskMaterialFooter)))
            {
                FDiskMaterialFooter Footer;
                if (File->Seek(Size - int64(sizeof(Footer))) && File->Read(reinterpret_cast<uint8*>(&Footer), sizeof(Footer))
                    && Footer.MagicBytes == MaterialFooterMagic && Footer.Generation == Disk.Generation
                    && Footer.SceneStamp != 0 && Footer.CRC == Footer.ComputeCRC())
                    MaterialFooter = Footer;
            }
            return true;
        };
        if (Read()) return true;
        Disk = {};
        File.Reset();
        return false;
    }

    bool LoadEntries()
    {
        if (!Entries.IsEmpty()) return true;
        if (!File) return false;
        Entries.SetNumUninitialized(EntryCount);
        const int64 DirBytes = int64(EntryCount) * sizeof(FDirectoryEntry);
        const auto Read = [this, DirBytes]
        {
            if (!File->Seek(sizeof(Disk)) || !File->Read(reinterpret_cast<uint8*>(Entries.GetData()), DirBytes)
                || FCrc::MemCrc32(Entries.GetData(), DirBytes) != Disk.DirectoryCRC32) return false;
            uint64 Next = sizeof(Disk) + DirBytes;
            const uint64 End = File->Size() - (MaterialFooter.SceneStamp ? sizeof(MaterialFooter) : 0);
            for (const FDirectoryEntry& Entry : Entries)
            {
                if (Entry.HasGeometry > 1 || Entry.AllOpaque > 1 || Entry.Kind > EBrickKind::Palette
                    || !IsValidCell(Entry.Uniform)) return false;
                if (Entry.Kind != EBrickKind::Palette)
                {
                    if (Entry.Offset || Entry.Bytes || Entry.RawBytes || Entry.CRC32
                        || (Entry.Kind == EBrickKind::Air && Entry.Uniform != FPyramidCell{})
                        || bool(Entry.AllOpaque) != IsOpaque(Entry.Uniform)
                        || bool(Entry.HasGeometry) != (SelectPyramidMaterial(Entry.Uniform) != 0)
                        || (Entry.Kind == EBrickKind::OccludedSolid && !Entry.AllOpaque)) return false;
                    continue;
                }
                constexpr int32 MaxRawBytes = 2 + PyramidCellCount * (sizeof(FPyramidCell) + sizeof(uint16));
                if (Entry.RawBytes < 2 + sizeof(FPyramidCell) + PyramidCellCount || Entry.RawBytes > MaxRawBytes
                    || Entry.Bytes == 0 || Entry.Bytes > uint32(LZ4_compressBound(Entry.RawBytes))
                    || Entry.Offset != Next || Next > End || Entry.Bytes > End - Next) return false;
                Next += Entry.Bytes;
            }
            return Next == End;
        };
        if (Read()) return true;
        Entries.Reset();
        return false;
    }

    bool ReadPayload(int32 At, TArray<uint8>& Data) const
    {
        const FDirectoryEntry& Entry = Entries[At];
        Data.SetNumUninitialized(Entry.Bytes, EAllowShrinking::No);
        return !Entry.Bytes || (File->Seek(Entry.Offset) && File->Read(Data.GetData(), Data.Num()));
    }

    bool Read(int32 At, FPyramidBrick& Brick)
    {
        return ReadPayload(At, Compressed) && UnpackBrick(Entries[At], Compressed, Brick, Raw);
    }

    void Classify(TArray<FDirectoryEntry>& Out, int32 RegionHeight) const
    {
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
        {
            const int32 Edge = BaseBricks >> Lod;
            const int32 Tall = FMath::DivideAndRoundUp(RegionHeight, TileEdge << Lod);
            for (int32 Y = 0; Y < Tall; ++Y)
            {
                for (int32 Z = 0; Z < Edge; ++Z)
                {
                    for (int32 X = 0; X < Edge; ++X)
                    {
                        const int32 At = Index(Lod, FIntVector(X, Y, Z));
                        FDirectoryEntry& Entry = Out[At];
                        if (Entry.Kind != EBrickKind::Uniform && Entry.Kind != EBrickKind::OccludedSolid) continue;
                        const bool bInterior = Entry.AllOpaque && X > 0 && X + 1 < Edge && Z > 0 && Z + 1 < Edge
                            && Y > 0 && Y + 1 < Tall && Out[At - 1].AllOpaque && Out[At + 1].AllOpaque
                            && Out[At - Edge].AllOpaque && Out[At + Edge].AllOpaque
                            && Out[At - Edge * Edge].AllOpaque && Out[At + Edge * Edge].AllOpaque;
                        Entry.Kind = bInterior ? EBrickKind::OccludedSolid : EBrickKind::Uniform;
                    }
                }
            }
        }
    }

    FIntPoint Coordinate;
    FString Path;
    TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> DynamicMaterials;
    FDynamicMaterialRegistry::FFingerprints MaterialStamps;
    uint64 ObservedSince = 0, MaterialRevision = 0;
    void RefreshMaterialStamps(TBitArray<>* ChangedColumns = nullptr)
    {
        if (!DynamicMaterials) return;
        const auto Snapshot = DynamicMaterials->GetAnvilMaterials(Coordinate, ObservedSince, ChangedColumns);
        if (ObservedSince < Snapshot.SceneStart) ObservedSince = 0;
        MaterialStamps = Snapshot.Fingerprints;
        MaterialRevision = Snapshot.Revision;
    }
    bool NeedsMaterialRevalidation() const
    {
        return File && (ObservedSince ? MaterialRevision != ObservedSince : MaterialFooter.SceneStamp != MaterialStamps.Scene);
    }
    bool NeedsAllMaterialColumns() const
    {
        // Static color columns have no dynamic mark, but may need a new tint after a biome palette edit.
        return MaterialFooter.SceneStamp == 0 || MaterialFooter.BiomeStamp != MaterialStamps.Biomes;
    }
    FDiskHeader Disk;
    FDiskMaterialFooter MaterialFooter;
    FColumnRegionHeader Header, PreviousHeader;
    int32 Starts[LevelCount]{};
    int32 EntryCount = 0;
    TUniquePtr<IFileHandle> File;
    TArray<FDirectoryEntry> Entries;
    TArray<uint8> Compressed, Raw;
    TBitArray<> Changed, Covered;
    bool bPrepared = false, bStale = false, bRebuildStreamingCache = false;
    bool bQueuedBootstrapRevalidation = false;
    double RetryAt = 0.0, RetryDelay = 0.25;
};

FVoxelPyramidStore::FVoxelPyramidStore(const FAnvilSourceSettings& Settings, FString ResolvedRegionDirectory, bool bInStreaming)
    : AnvilDirectory(MoveTemp(ResolvedRegionDirectory)), Directory(CacheDirectory(Settings, AnvilDirectory)),
      MinY(MinimumOf(Settings)), Height(HeightOf(Settings)), bHasSky(Settings.Dimension == TEXT("minecraft:overworld")),
      bStreaming(bInStreaming)
{
}

FVoxelPyramidStore::~FVoxelPyramidStore() = default;

void FVoxelPyramidStore::Begin(TFunction<bool()> InCancelled, int32 InWorkers)
{
    Cancelled = MoveTemp(InCancelled);
    Workers = FMath::Clamp(InWorkers, 1, 16);
    Stats = {};
    Regions.Reset();
    BootstrapRevalidation.Reset();
}

FSourceStats FVoxelPyramidStore::End()
{
    for (const auto& Pair : Regions)
    {
        const FRegion& Region = *Pair.Value;
        for (TConstSetBitIterator<> Bit(Region.Covered); Bit; ++Bit)
        {
            const int32 Index = Bit.GetIndex();
            const bool bLoaded = Region.File && Region.Disk.Columns[Index] == uint8(EChunkStatus::Loaded);
            if (Region.bStale)
            {
                ++Stats.SkippedChunks;
                Stats.DeferredColumns += bLoaded;
            }
            else if (!bLoaded) ++Stats.MissingChunks;
            else if (Region.Changed[Index]) ++Stats.ParsedChunks;
            else ++Stats.CachedChunks;
        }
    }
    Regions.Reset();
    Cancelled = {};
    return Stats;
}

FVoxelPyramidStore::FRegion& FVoxelPyramidStore::Probe(FIntPoint Coordinate)
{
    if (const auto* Existing = Regions.Find(Coordinate))
    {
        (*Existing)->RefreshMaterialStamps();
        return **Existing;
    }
    const double Start = FPlatformTime::Seconds();
    FRegion& Region = *Regions.Add(Coordinate, MakeUnique<FRegion>(Coordinate,
        Directory / FString::Printf(TEXT("r.%d.%d.vgpyr"), Coordinate.X, Coordinate.Y), Height));
    Region.DynamicMaterials = FDynamicMaterialRegistry::FindActive(Directory);
    Region.RefreshMaterialStamps();
    Region.Header = ReadColumnRegionHeader(AnvilDirectory, Coordinate);
    Region.Changed.Init(false, RegionColumnCount);
    Region.Covered.Init(false, RegionColumnCount);
    if (Region.LoadHeader(MinY, Height))
    {
        Region.PreviousHeader.Status = EChunkStatus::Loaded;
        FMemory::Memcpy(Region.PreviousHeader.Bytes, Region.Disk.AnvilHeader, RegionHeaderBytes);
    }
    ++Stats.PyramidRegions;
    Stats.HeaderMs += (FPlatformTime::Seconds() - Start) * 1000.0;
    return Region;
}

void FVoxelPyramidStore::RefreshHeader(FRegion& Region)
{
    const double Start = FPlatformTime::Seconds();
    Region.Header = ReadColumnRegionHeader(AnvilDirectory, Region.Coordinate);
    Region.PreviousHeader = {};
    if (Region.File)
    {
        Region.PreviousHeader.Status = EChunkStatus::Loaded;
        FMemory::Memcpy(Region.PreviousHeader.Bytes, Region.Disk.AnvilHeader, RegionHeaderBytes);
    }
    Region.Changed.Init(false, RegionColumnCount);
    Stats.HeaderMs += (FPlatformTime::Seconds() - Start) * 1000.0;
}

bool FVoxelPyramidStore::PrepareForStream(FRegion& Region, TConstArrayView<FIntPoint> Forced, bool bRebuild)
{
    if (Cancelled()) return false;
    const double Now = FPlatformTime::Seconds();
    // All callers enter through the single source I/O owner. A busy physical region can reject
    // many dependent pages, but it starts at most one revalidation between retry deadlines.
    if (Now < Region.RetryAt)
    {
        ++Stats.StreamingRegionBackoffs;
        return false;
    }
    if (Region.bStale || !Forced.IsEmpty() || bRebuild)
    {
        Stats.StreamingRegionRetries += Region.bStale;
        RefreshHeader(Region);
        Region.bPrepared = false;
    }
    if (Prepare(Region, Forced, bRebuild))
    {
        Region.RetryAt = 0.0;
        Region.RetryDelay = 0.25;
        return true;
    }
    Region.RetryAt = FPlatformTime::Seconds() + Region.RetryDelay;
    Region.RetryDelay = FMath::Min(2.0, Region.RetryDelay * 2.0);
    return false;
}

int64 FVoxelPyramidStore::RegionScratchReservation(int32 EntryCount) const
{
    return int64(FMath::DivideAndRoundUp(Height, TileEdge)) * PyramidCellCount * sizeof(FPyramidCell)
        + int64(Height) * ChunkEdge * ChunkEdge * (sizeof(FSurfaceVoxel) * 2 + 4)
        + int64(EntryCount) * (sizeof(FEncodedBrick) + sizeof(FDirectoryEntry) * 2 + 32)
        + 1024 * 1024;
}

bool FVoxelPyramidStore::Prepare(FRegion& Region, TConstArrayView<FIntPoint> Forced, bool bRebuild, FSourceStats* Accounting)
{
    FSourceStats& BuildStats = Accounting ? *Accounting : Stats;
    TBitArray<> MaterialChanges(false, RegionColumnCount);
    Region.RefreshMaterialStamps(&MaterialChanges);
    if (Region.bPrepared && Forced.IsEmpty() && !bRebuild && !Region.NeedsMaterialRevalidation()) return !Region.bStale;
    Region.bPrepared = true;
    Region.bStale = false;
    if (Region.Header.Status != EChunkStatus::Loaded)
    {
        if (Region.Header.Status == EChunkStatus::Missing)
        {
            Region.File.Reset();
            Region.Entries.Reset();
            return Forced.IsEmpty();
        }
        Region.bStale = true;
        if (Region.File && !Region.LoadEntries()) Region.File.Reset();
        return false;
    }
    if (Region.File && Forced.IsEmpty() && !bRebuild && !Region.NeedsMaterialRevalidation()
        && Region.Header == Region.PreviousHeader) return true;
    const bool bHasPrevious = !bRebuild && Region.LoadEntries();
    const bool bRevalidateMaterials = bHasPrevious && !Region.ObservedSince && Region.NeedsMaterialRevalidation();
    TBitArray<> Dirty(false, RegionColumnCount);
    FDiskHeader NewHeader;
    FDiskMaterialFooter NewMaterialFooter;
    NewMaterialFooter.SceneStamp = Region.MaterialStamps.Scene;
    NewMaterialFooter.BiomeStamp = Region.MaterialStamps.Biomes;
    if (bHasPrevious)
        FMemory::Memcpy(NewMaterialFooter.DynamicColumns, Region.MaterialFooter.DynamicColumns, sizeof(NewMaterialFooter.DynamicColumns));
    for (int32 I = 0; I < RegionColumnCount; ++I)
    {
        Dirty[I] = bHasPrevious ? !Region.Header.SameColumn(Region.PreviousHeader, I)
            || (Region.ObservedSince && MaterialChanges[I] && Region.Header.HasColumn(I))
            || (bRevalidateMaterials && Region.MaterialFooter.DynamicColumns[I] != 0)
            || (bRevalidateMaterials && Region.NeedsAllMaterialColumns() && Region.Header.HasColumn(I))
            : Region.Header.HasColumn(I);
    }
    for (const FIntPoint At : Forced) Dirty[FColumnRegionHeader::Index(At)] = true;
    if (bHasPrevious && !Dirty.Contains(true) && !bRevalidateMaterials)
    {
        if (Region.ObservedSince) Region.ObservedSince = Region.MaterialRevision;
        return true;
    }

    // Keep compressed bricks in RAM during a region bake instead of spooling through a
    // temporary file 3 times. A typical compressed Overworld region is ~1-3 MiB.
    const double ParseStart = FPlatformTime::Seconds();
    const FIntPoint FirstChunk = Region.Coordinate * RegionEdge;
    const auto Guard = OpenColumnRegionReader(AnvilDirectory, Region.Coordinate, MinY, Height, bHasSky, Region.DynamicMaterials);
    if (Guard->GetHeader() != Region.Header) { Region.bStale = true; return false; }
    const int32 BaseHeight = FMath::DivideAndRoundUp(Height, TileEdge);
    const int64 ScratchCharge = bStreaming ? RegionScratchReservation(Region.EntryCount) : 0;
    if (ScratchCharge)
    {
        const int64 Concurrent = StreamingRegionScratch.AddExchange(ScratchCharge) + ScratchCharge;
        BuildStats.PyramidRegionScratchPeak = FMath::Max(BuildStats.PyramidRegionScratchPeak, Concurrent);
    }
    ON_SCOPE_EXIT
    {
        if (ScratchCharge) StreamingRegionScratch.AddExchange(-ScratchCharge);
    };

    struct FStackPatch
    {
        FIntPoint At;
        TArray<FEncodedBrick> Lod0;
        int32 Decompressions = 0;
        bool bComplete = false;
    };
    TArray<FStackPatch> Stacks;
    for (int32 Z = 0; Z < BaseBricks; ++Z)
    {
        for (int32 X = 0; X < BaseBricks; ++X)
        {
            const int32 Column = 2 * Z * RegionEdge + 2 * X;
            if (Dirty[Column] || Dirty[Column + 1] || Dirty[Column + RegionEdge] || Dirty[Column + RegionEdge + 1])
                Stacks.AddDefaulted_GetRef().At = FIntPoint(X, Z);
        }
    }
    if ((!bHasPrevious || bStreaming) && Stacks.Num() >= 16)
    {
        Guard->PrefetchForBulkRead();
    }
    const auto Bake = [&](IColumnRegionReader& Source, FStackPatch& Stack, TArray<FPyramidBrick>& Bricks,
        TArray<FSurfaceVoxel>& Samples, TArray<FColumnVisualInfo>& Visuals, FColumnSkyLight& Sky, FColumnBlockLight& Block)
    {
        if (Cancelled()) return;
        const FPyramidCell DefaultSkyAir = bHasSky ? FPyramidCell{PyramidKnownAirSky | (15u << 24), 0} : FPyramidCell{};
        for (int32 Y = 0; Y < BaseHeight; ++Y)
        {
            FPyramidBrick& Brick = Bricks[Y];
            Brick.Uniform = DefaultSkyAir;
            Brick.Cells.Reset();
            if (bHasPrevious && !Region.Read(Region.Index(0, FIntVector(Stack.At.X, Y, Stack.At.Y)), Brick)) return;
            if (Brick.Cells.IsEmpty()) Brick.Cells.Init(Brick.Uniform, PyramidCellCount);
        }
        int16 TopOpaqueY[ChunkEdge * ChunkEdge];
        int16 TopAnyY[ChunkEdge * ChunkEdge];
        int16 LocalSurfaceY[ChunkEdge * ChunkEdge];
        for (int32 Z : {0, 1})
        {
            for (int32 X : {0, 1})
            {
                const FIntPoint Chunk = FirstChunk + Stack.At * 2 + FIntPoint(X, Z);
                const int32 ColumnIndex = FColumnRegionHeader::Index(Chunk);
                if (!Dirty[ColumnIndex]) continue;
                const EChunkStatus Status = Source.ReadColumn(Chunk, Samples, Stack.Decompressions, &Sky,
                    bHasSky ? &Visuals : nullptr, &Block);
                if (Status != (Region.Header.HasColumn(FColumnRegionHeader::Index(Chunk)) ? EChunkStatus::Loaded
                    : EChunkStatus::Missing)) return;
                NewMaterialFooter.DynamicColumns[ColumnIndex] = Status == EChunkStatus::Loaded && Source.LastColumnUsesDynamicMaterials();
                const bool bColumnHasAnySky = bHasSky && Sky.ValidSections != 0;
                if (bHasSky)
                {
                    for (int32 I = 0; I < ChunkEdge * ChunkEdge; ++I)
                    {
                        TopOpaqueY[I] = -1;
                        TopAnyY[I] = -1;
                    }
                    for (const FSurfaceVoxel& Sample : Samples)
                    {
                        const int32 Y = int32(Sample.LocalIndex / (ChunkEdge * ChunkEdge));
                        const int32 Col = int32(Sample.LocalIndex & (ChunkEdge * ChunkEdge - 1));
                        if (Y > TopAnyY[Col]) TopAnyY[Col] = int16(Y);
                        if ((Sample.Flags & FSurfaceVoxel::Opaque) && Y > TopOpaqueY[Col]) TopOpaqueY[Col] = int16(Y);
                    }
                    if (!bColumnHasAnySky)
                    {
                        for (int32 Row = 0; Row < ChunkEdge; ++Row)
                        {
                            for (int32 Col = 0; Col < ChunkEdge; ++Col)
                            {
                                const int32 Idx = Row * ChunkEdge + Col;
                                int16 MinYLocal = TopOpaqueY[Idx];
                                if (Col > 0) MinYLocal = FMath::Min(MinYLocal, TopOpaqueY[Idx - 1]);
                                if (Col + 1 < ChunkEdge) MinYLocal = FMath::Min(MinYLocal, TopOpaqueY[Idx + 1]);
                                if (Row > 0) MinYLocal = FMath::Min(MinYLocal, TopOpaqueY[Idx - ChunkEdge]);
                                if (Row + 1 < ChunkEdge) MinYLocal = FMath::Min(MinYLocal, TopOpaqueY[Idx + ChunkEdge]);
                                LocalSurfaceY[Idx] = MinYLocal;
                            }
                        }
                    }
                }
                for (int32 Y = 0; Y < BaseHeight * TileEdge; ++Y)
                {
                    FPyramidBrick& Brick = Bricks[Y / TileEdge];
                    const bool bKnownSky = Y < Height && Sky.Has(Y * ChunkEdge * ChunkEdge);
                    const uint32 KnownBlock = Y < Height && Status == EChunkStatus::Loaded ? PyramidKnownAirBlock : 0;
                    const int32 Section = Y / ChunkEdge;
                    const TConstArrayView<uint8> BlockNibbles = KnownBlock && (Block.LitSections & (uint64(1) << Section))
                        ? Block.Sections[Section] : TConstArrayView<uint8>{};
                    for (int32 Row = 0; Row < ChunkEdge; ++Row)
                    {
                        FPyramidCell* Target = &Brick.Cells[IndexInBrick(X * ChunkEdge, Y % TileEdge, Z * ChunkEdge + Row)];
                        if (!bKnownSky)
                        {
                            if (!bHasSky)
                            {
                                for (int32 Column = 0; Column < ChunkEdge; ++Column) Target[Column] = {KnownBlock, 0};
                            }
                            else if (Y >= Height)
                            {
                                for (int32 Column = 0; Column < ChunkEdge; ++Column) Target[Column] = DefaultSkyAir;
                            }
                            else for (int32 Column = 0; Column < ChunkEdge; ++Column)
                            {
                                const int32 Col = Row * ChunkEdge + Column;
                                uint32 FallbackSky = 0u;
                                if (Y > TopAnyY[Col]) FallbackSky = 15u;
                                else if (Y > TopOpaqueY[Col]) FallbackSky = 12u;
                                else if (!bColumnHasAnySky && Y >= int32(LocalSurfaceY[Col]) - 4) FallbackSky = 10u;
                                Target[Column] = {KnownBlock | PyramidKnownAirSky | (FallbackSky << 24), 0};
                            }
                        }
                        else
                        {
                            const int32 Offset = (Y * ChunkEdge + Row) * ChunkEdge;
                            for (int32 Column = 0; Column < ChunkEdge; ++Column)
                                Target[Column] = {KnownBlock | PyramidKnownAirSky | (uint32(Sky.At(Offset + Column)) << 24), 0};
                        }
                        if (!BlockNibbles.IsEmpty())
                        {
                            const uint8* RowLight = BlockNibbles.GetData() + (((Y & 15) * ChunkEdge + Row) * ChunkEdge / 2);
                            for (int32 Pair = 0; Pair < ChunkEdge / 2; ++Pair)
                            {
                                Target[2 * Pair].Water = RowLight[Pair] & 15;
                                Target[2 * Pair + 1].Water = RowLight[Pair] >> 4;
                            }
                        }
                    }
                }
                for (int32 SampleIndex = 0; SampleIndex < Samples.Num(); ++SampleIndex)
                {
                    const FSurfaceVoxel& Sample = Samples[SampleIndex];
                    const int32 Y = int32(Sample.LocalIndex / (ChunkEdge * ChunkEdge));
                    const int32 Col = int32(Sample.LocalIndex & (ChunkEdge * ChunkEdge - 1));
                    const uint32 Channel = Sample.Flags & FSurfaceVoxel::Water ? MaterialWater
                        : Sample.Flags & FSurfaceVoxel::Opaque ? MaterialOpaque : 0;
                    uint8 SampleSky = Sample.SkyLight;
                    if (bHasSky && !Sky.Has(Y * ChunkEdge * ChunkEdge) && !(Sample.Flags & FSurfaceVoxel::Opaque))
                    {
                        if (Channel == MaterialWater && Y > TopOpaqueY[Col])
                        {
                            SampleSky = uint8(FMath::Clamp(15 - FMath::Max(0, int32(TopAnyY[Col]) - Y), 6, 15));
                        }
                        else if (Y >= TopOpaqueY[Col])
                        {
                            SampleSky = Y >= TopAnyY[Col] ? 15 : 12;
                        }
                    }
                    uint32 Value = 0;
                    if (bHasSky && Channel != MaterialWater && SampleIndex < Visuals.Num()
                        && Visuals[SampleIndex].VisualIndex < MaxCanonicalBlockVisuals)
                    {
                        Value = MakePyramidCanonicalMaterial(Visuals[SampleIndex].VisualIndex,
                            Visuals[SampleIndex].BiomeTintRGB444, SampleSky,
                            (Sample.Flags & FSurfaceVoxel::Opaque) != 0, (Sample.Flags & FSurfaceVoxel::Surface) != 0);
                    }
                    else
                    {
                        const uint32 Linear = Sample.Red | (uint32(Sample.Green) << 8) | (uint32(Sample.Blue) << 16)
                            | (((uint32(Sample.Roughness) * 31 + 127) / 255) << 24) | Channel
                            | (Sample.Emissive ? MaterialEmissive : 0);
                        Value = MakePyramidMaterial(Linear, SampleSky, (Sample.Flags & FSurfaceVoxel::Vegetation) != 0,
                            (Sample.Flags & FSurfaceVoxel::Surface) != 0);
                    }
                    FPyramidCell& Cell = Bricks[Y / TileEdge].Cells[IndexInBrick(X * 16 + (Sample.LocalIndex & 15),
                        Y % TileEdge, Z * 16 + ((Sample.LocalIndex >> 4) & 15))];
                    const uint32 Light = Channel == MaterialOpaque ? 0 : GetPyramidLight(Cell);
                    Cell = Channel == MaterialWater ? FPyramidCell{0, Value} : FPyramidCell{Value, 0};
                    SetPyramidLight(Cell, Light);
                }
            }
        }
        Stack.Lod0.SetNum(BaseHeight);
        for (int32 Y = 0; Y < BaseHeight; ++Y)
        {
            BakeBrick(Stack.Lod0[Y], Bricks[Y].Cells);
        }
        Stack.bComplete = true;
    };

    if (bHasPrevious || bStreaming)
    {
        BuildStats.PyramidColdRegionReaders += !bHasPrevious && bStreaming;
        TArray<FPyramidBrick> Bricks;
        Bricks.SetNum(BaseHeight);
        TArray<FSurfaceVoxel> Samples;
        TArray<FColumnVisualInfo> Visuals;
        FColumnSkyLight Sky;
        FColumnBlockLight Block;
        for (FStackPatch& Stack : Stacks) Bake(*Guard, Stack, Bricks, Samples, Visuals, Sky, Block);
    }
    else
    {
        const int32 Lanes = FMath::Clamp(Stacks.Num(), 1, Workers);
        ParallelFor(Lanes, [&](int32 Lane)
        {
            const auto Reader = OpenColumnRegionReader(AnvilDirectory, Region.Coordinate, MinY, Height, bHasSky, Region.DynamicMaterials);
            if (Reader->GetHeader() != Region.Header) return;
            if (Stacks.Num() >= 16) Reader->PrefetchForBulkRead();
            TArray<FPyramidBrick> Bricks;
            Bricks.SetNum(BaseHeight);
            TArray<FSurfaceVoxel> Samples;
            TArray<FColumnVisualInfo> Visuals;
            FColumnSkyLight Sky;
            FColumnBlockLight Block;
            for (int32 I = Lane; I < Stacks.Num(); I += Lanes) Bake(*Reader, Stacks[I], Bricks, Samples, Visuals, Sky, Block);
        }, EParallelForFlags::BackgroundPriority | EParallelForFlags::Unbalanced);
    }
    BuildStats.ParseMs += (FPlatformTime::Seconds() - ParseStart) * 1000.0;
    for (const FStackPatch& Stack : Stacks) BuildStats.McaDecompressions += Stack.Decompressions;
    if (!Algo::AllOf(Stacks, [](const FStackPatch& Stack) { return Stack.bComplete; }) || Cancelled())
    {
        Region.bStale = true;
        return false;
    }
    TMap<int32, FEncodedBrick> Patch;
    const auto MergeStacks = [&]() -> bool
    {
        const double MipStart = FPlatformTime::Seconds();
        TArray<FPackedClipmapMaterialGpu> DynamicLut;
        if (Region.DynamicMaterials)
            for (const auto& Props : Region.DynamicMaterials->GetVisualProps()) DynamicLut.Add(PackVisual(Props));
        int32 Built = Stacks.Num() * BaseHeight;
        TSet<FIntPoint> DirtyStacks;
        for (FStackPatch& Stack : Stacks)
        {
            DirtyStacks.Add(Stack.At);
            for (int32 Y = 0; Y < BaseHeight; ++Y)
                Patch.Add(Region.Index(0, FIntVector(Stack.At.X, Y, Stack.At.Y)), MoveTemp(Stack.Lod0[Y]));
        }
        FPyramidBrick Child;
        TArray<FPyramidCell> Parent;
        Parent.SetNumUninitialized(PyramidCellCount);
        for (int32 Lod = 1; Lod < LevelCount && !Cancelled(); ++Lod)
        {
            TSet<FIntPoint> Parents;
            for (const FIntPoint At : DirtyStacks) Parents.Add(At / 2);
            DirtyStacks = MoveTemp(Parents);
            const int32 Tall = FMath::DivideAndRoundUp(Height, TileEdge << Lod);
            const int32 ChildHeight = FMath::DivideAndRoundUp(Height, TileEdge << (Lod - 1));
            for (const FIntPoint At : DirtyStacks)
            {
                for (int32 Y = 0; Y < Tall; ++Y)
                {
                    const FIntVector Base(At.X, Y, At.Y);
                    for (int32 Z : {0, 1}) for (int32 Layer : {0, 1}) for (int32 X : {0, 1})
                    {
                        const FIntVector Octant(X, Layer, Z), Coord = Base * 2 + Octant;
                        const int32 Index = Region.Index(Lod - 1, Coord);
                        Child.Cells.Reset();
                        Child.Uniform = bHasSky ? FPyramidCell{PyramidKnownAirSky | (15u << 24), 0} : FPyramidCell{};
                        if (Coord.Y < ChildHeight)
                        {
                            bool bOk = true;
                            if (const FEncodedBrick* New = Patch.Find(Index))
                            {
                                bOk = UnpackBrick(New->Entry, New->Payload, Child, Region.Raw);
                            }
                            else if (bHasPrevious) bOk = Region.Read(Index, Child);
                            if (!bOk) { Region.bStale = true; return false; }
                        }
                        ReduceBrickOctant(Parent, Octant, Child, 1 << (Lod - 1), DynamicLut);
                    }
                    FEncodedBrick& Brick = Patch.Add(Region.Index(Lod, Base));
                    BakeBrick(Brick, Parent);
                    ++Built;
                }
            }
        }
        BuildStats.PyramidBricksBaked += Built;
        BuildStats.MipMs += (FPlatformTime::Seconds() - MipStart) * 1000.0;
        return !Cancelled();
    };
    if (!MergeStacks()) { Region.bStale = true; return false; }

    // A live save often changes a few columns while a whole region is baking.
    // Keep the verified stacks and replace just changed 2x2 stacks and their
    // ancestors. Never publish after a failed comparison or a late write.
    const auto RefreshSnapshot = [&]() -> bool
    {
        const double RefreshStart = FPlatformTime::Seconds();
        TBitArray<> Delta;
        if (!Guard->RefreshBufferedColumns(Delta)) return false;
        Region.Header = Guard->GetHeader();
        Stacks.Reset();
        TSet<FIntPoint> Rebuild;
        for (TConstSetBitIterator<> Bit(Delta); Bit; ++Bit)
        {
            const int32 Column = Bit.GetIndex();
            Dirty[Column] = true;
            Rebuild.Add(FIntPoint(Column % RegionEdge, Column / RegionEdge) / 2);
        }
        // Bound time spent on an actively replaced world; the existing backoff
        // will retry from the new snapshot if this is more than a local edit.
        if (Rebuild.Num() > BaseBricks * BaseBricks / 4) { Region.bStale = true; return false; }
        TArray<FPyramidBrick> Bricks;
        Bricks.SetNum(BaseHeight);
        TArray<FSurfaceVoxel> Samples;
        TArray<FColumnVisualInfo> Visuals;
        FColumnSkyLight Sky;
        FColumnBlockLight Block;
        for (FIntPoint At : Rebuild)
        {
            auto& Stack = Stacks.AddDefaulted_GetRef();
            Stack.At = At;
            Bake(*Guard, Stack, Bricks, Samples, Visuals, Sky, Block);
            BuildStats.McaDecompressions += Stack.Decompressions;
            if (!Stack.bComplete) { Region.bStale = true; return false; }
        }
        BuildStats.ParseMs += (FPlatformTime::Seconds() - RefreshStart) * 1000.0;
        return Stacks.IsEmpty() || MergeStacks();
    };

    TArray<FDirectoryEntry> Updated;
    uint64 Offset = 0;
    bool bChangedDuringWrite = false;
    const auto Publish = [&]() -> bool
    {
        FMemory::Memcpy(NewHeader.MagicBytes, Magic, sizeof(Magic));
        NewHeader.MaterialLutHash = GetPyramidMaterialLutHash();
        NewHeader.MinY = MinY;
        NewHeader.MaxY = MinY + Height - 1;
        NewHeader.Generation = FPlatformTime::Cycles64() | 1;
        FMemory::Memcpy(NewHeader.AnvilHeader, Region.Header.Bytes, RegionHeaderBytes);
        for (int32 Index = 0; Index < RegionColumnCount; ++Index)
            NewHeader.Columns[Index] = uint8(Region.Header.HasColumn(Index) ? EChunkStatus::Loaded : EChunkStatus::Missing);
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
            NewHeader.LevelOffsets[Lod] = sizeof(FDiskHeader) + uint64(Region.Starts[Lod]) * sizeof(FDirectoryEntry);
        Updated.Reset();
        if (bHasPrevious) Updated = Region.Entries;
        else Updated.SetNum(Region.EntryCount);
        for (const auto& Pair : Patch) Updated[Pair.Key] = Pair.Value.Entry;
        const int32 DirectoryBytes = Updated.Num() * sizeof(FDirectoryEntry);
        Offset = sizeof(FDiskHeader) + DirectoryBytes;
        for (FDirectoryEntry& Entry : Updated)
        {
            Entry.Offset = Entry.Bytes ? Offset : 0;
            Offset += Entry.Bytes;
        }
        Region.Classify(Updated, Height);
        NewHeader.DirectoryCRC32 = FCrc::MemCrc32(Updated.GetData(), DirectoryBytes);
        // A timestamp-only save still updates the mirrored MCA header, but can retain its
        // geometry generation if coverage and every brick record match.
        if (bHasPrevious && NewHeader.DirectoryCRC32 == Region.Disk.DirectoryCRC32
            && FMemory::Memcmp(Updated.GetData(), Region.Entries.GetData(), DirectoryBytes) == 0
            && FMemory::Memcmp(NewHeader.Columns, Region.Disk.Columns, sizeof(NewHeader.Columns)) == 0)
        {
            NewHeader.Generation = Region.Disk.Generation;
        }
        NewHeader.HeaderCRC32 = HeaderCRC(NewHeader);
        // Do not certify a mixed palette on disk when a material reply landed during
        // the bake. The live reader will replay its exact column delta below.
        if (Region.DynamicMaterials && Region.DynamicMaterials->GetAnvilMaterials(Region.Coordinate).Revision != Region.MaterialRevision)
            NewMaterialFooter.SceneStamp = 0;
        NewMaterialFooter.Generation = NewHeader.Generation;
        NewMaterialFooter.CRC = NewMaterialFooter.ComputeCRC();
        const double WriteStart = FPlatformTime::Seconds();
        const FString Temporary = Region.Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
        auto& Files = CacheFiles();
        const auto Write = [&]()
        {
            if (Cancelled() || !Files.CreateDirectoryTree(*Directory)) return false;
            TUniquePtr<IFileHandle> File(Files.OpenWrite(*Temporary));
            if (!File || !File->Write(reinterpret_cast<const uint8*>(&NewHeader), sizeof(NewHeader))
                || !File->Write(reinterpret_cast<const uint8*>(Updated.GetData()), DirectoryBytes)) return false;
            TArray<uint8> Copied;
            for (int32 Index = 0; Index < Updated.Num(); ++Index)
            {
                if (!Updated[Index].Bytes) continue;
                if (Cancelled()) return false;
                if (const FEncodedBrick* New = Patch.Find(Index))
                {
                    if (!File->Write(New->Payload.GetData(), New->Payload.Num())) return false;
                }
                else if (!Region.ReadPayload(Index, Copied) || !File->Write(Copied.GetData(), Copied.Num())) return false;
            }
            if (NewMaterialFooter.SceneStamp
                && !File->Write(reinterpret_cast<const uint8*>(&NewMaterialFooter), sizeof(NewMaterialFooter))) return false;
            if (!File->Flush(false)) return false;
            File.Reset();
            if (Cancelled()) return false;
            bChangedDuringWrite = !Guard->IsCurrent();
            if (bChangedDuringWrite) return false;
            Region.File.Reset();
            if (ReplaceCacheFile(Temporary, Region.Path)) return true;
            Region.File = OpenCacheFile(Region.Path);
            return false;
        };
        if (!Write())
        {
            Files.DeleteFile(*Temporary);
            return false;
        }
        BuildStats.PyramidWriteMs += (FPlatformTime::Seconds() - WriteStart) * 1000.0;
        return true;
    };

    // A save can also land during serialization. Retry only source changes,
    // never actual disk errors. Bound the number of replacement snapshots.
    int32 Refreshes = 0;
    for (;;)
    {
        if (bStreaming && (bChangedDuringWrite || !Guard->IsCurrent()))
        {
            if (++Refreshes > 2 || Cancelled() || !RefreshSnapshot())
            {
                Region.bStale = true;
                return false;
            }
            bChangedDuringWrite = false;
            continue;
        }
        if (Publish()) break;
        if (bStreaming && bChangedDuringWrite && Refreshes < 2) continue;
        Region.bStale = true;
        ++BuildStats.CacheWriteFailures;
        return false;
    }
    for (int32 Index = 0; Index < RegionColumnCount; ++Index) Region.Changed[Index] = Dirty[Index];
    Region.Disk = NewHeader;
    // An imported hot region has no per-key observation history. Only switch
    // to local invalidation after this reader has visited every source column.
    if (bStreaming && (!bHasPrevious || Region.ObservedSince || (bRevalidateMaterials && Region.NeedsAllMaterialColumns())))
        Region.ObservedSince = Region.MaterialRevision;
    Region.PreviousHeader = Region.Header;
    Region.MaterialFooter = NewMaterialFooter;
    Region.Entries = MoveTemp(Updated);
    Region.File = OpenCacheFile(Region.Path);
    BuildStats.PyramidRegionsPatched += bHasPrevious;
    BuildStats.PyramidRegionsBuilt += !bHasPrevious;
    BuildStats.CacheBytes += Offset;
    return Region.File.IsValid();
}

bool FVoxelPyramidStore::ReadRegionBrick(FRegion& Region, const FTileKey& Key, FPyramidBrick& Brick)
{
    if (!Region.File)
    {
        Brick.Cells.Reset();
        Brick.Uniform = bHasSky ? FPyramidCell{PyramidKnownAirSky | (15u << 24), 0} : FPyramidCell{};
        Brick.bAllOpaque = false;
        return true;
    }
    if (!Region.LoadEntries()) return false;
    const int32 Edge = BaseBricks >> Key.Lod;
    const FIntVector At(Key.Coordinate.X & (Edge - 1), Key.Coordinate.Y, Key.Coordinate.Z & (Edge - 1));
    const int32 Index = Region.Index(Key.Lod, At);
    ++Stats.PyramidBricksRead;
    return Region.Read(Index, Brick);
}

bool FVoxelPyramidStore::ReadBrick(const FTileKey& Key, FPyramidBrick& Brick, FString& Error)
{
    if (Cancelled()) return false;
    Brick.WideWaterTopDrops.Reset();
    if (Key.Lod >= LevelCount)
    {
        FPyramidBrick Child;
        Brick.Cells.SetNumUninitialized(PyramidCellCount, EAllowShrinking::No);
        if (Key.GetVoxelSize() > 32) Brick.WideWaterTopDrops.SetNumUninitialized(PyramidCellCount);
        for (int32 Y : {0, 1}) for (int32 Z : {0, 1}) for (int32 X : {0, 1})
        {
            const FIntVector Octant(X, Y, Z);
            const FTileKey ChildKey{Key.Coordinate * 2 + Octant, uint8(Key.Lod - 1)};
            if (ChildKey.Coordinate.Y * (TileEdge << ChildKey.Lod) >= Height)
            {
                Child = {};
            }
            else if (!ReadBrick(ChildKey, Child, Error)) return false;
            ReduceBrickOctant(Brick.Cells, Octant, Child, ChildKey.GetVoxelSize(), {}, Brick.WideWaterTopDrops);
        }
        Brick.bAllOpaque = Algo::AllOf(Brick.Cells, IsOpaque);
        return true;
    }
    check(Key.Coordinate.Y >= 0 && Key.Coordinate.Y * (TileEdge << Key.Lod) < Height);
    const int32 Edge = BaseBricks >> Key.Lod;
    FRegion& Region = Probe(FIntPoint(DivFloor(Key.Coordinate.X, Edge), DivFloor(Key.Coordinate.Z, Edge)));
    if (bStreaming)
    {
        if (!PrepareForStream(Region, {})) return false;
    }
    else Prepare(Region, {});
    const double Start = FPlatformTime::Seconds();
    const bool bRead = ReadRegionBrick(Region, Key, Brick);
    Stats.PyramidReadMs += (FPlatformTime::Seconds() - Start) * 1000.0;
    if (bRead) return true;
    const bool bRebuilt = bStreaming ? PrepareForStream(Region, {}, true) : Prepare(Region, {}, true);
    if (bRebuilt && ReadRegionBrick(Region, Key, Brick)) return true;
    Error = FString::Printf(TEXT("Voxel pyramid region %d,%d has an unreadable brick."), Region.Coordinate.X, Region.Coordinate.Y);
    return false;
}

void FVoxelPyramidStore::VisitColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint)> MarkLoaded)
{
    if (Bounds.Width() <= 0 || Bounds.Height() <= 0) return;
    for (int32 RegionZ = DivFloor(Bounds.Min.Y, RegionEdge); RegionZ <= DivFloor(Bounds.Max.Y - 1, RegionEdge); ++RegionZ)
    {
        for (int32 RegionX = DivFloor(Bounds.Min.X, RegionEdge); RegionX <= DivFloor(Bounds.Max.X - 1, RegionEdge); ++RegionX)
        {
            if (Cancelled()) return;
            FRegion& Region = Probe(FIntPoint(RegionX, RegionZ));
            Prepare(Region, {});
            const FIntPoint First = Region.Coordinate * RegionEdge;
            for (int32 Z = FMath::Max(Bounds.Min.Y, First.Y); Z < FMath::Min(Bounds.Max.Y, First.Y + RegionEdge); ++Z)
            {
                for (int32 X = FMath::Max(Bounds.Min.X, First.X); X < FMath::Min(Bounds.Max.X, First.X + RegionEdge); ++X)
                {
                    const FIntPoint Chunk(X, Z);
                    const int32 Index = FColumnRegionHeader::Index(Chunk);
                    const bool bLoaded = Region.File && Region.Disk.Columns[Index] == uint8(EChunkStatus::Loaded);
                    Region.Covered[Index] = true;
                    if (bLoaded) MarkLoaded(Chunk);
                }
            }
        }
    }
}

bool FVoxelPyramidStore::PatchRegion(FIntPoint Coordinate, TConstArrayView<FIntPoint> Forced,
    TArray<FIntPoint>& Changed, bool& bCoverageChanged)
{
    if (Cancelled()) return false;
    FRegion& Region = Probe(Coordinate);
    // The live coverage scan reads the source header even before a cache
    // exists. An initial bake alone must not invalidate that coverage.
    const FColumnRegionHeader Before = bStreaming ? Region.Header : Region.PreviousHeader;
    const bool bWasUnreadable = Region.bStale || Before.Status == EChunkStatus::Skipped;
    if (bStreaming)
    {
        if (!PrepareForStream(Region, Forced)) return false;
    }
    else
    {
        if (Region.bPrepared) RefreshHeader(Region);
        if (!Prepare(Region, Forced)) return false;
    }
    bCoverageChanged |= bWasUnreadable;
    for (TConstSetBitIterator<> Bit(Region.Changed); Bit; ++Bit)
    {
        const int32 Index = Bit.GetIndex();
        bCoverageChanged |= Before.HasColumn(Index) != Region.Header.HasColumn(Index);
        Changed.Add(Coordinate * RegionEdge + FIntPoint(Index % RegionEdge, Index / RegionEdge));
    }
    return true;
}

bool FVoxelPyramidStore::PatchColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed, bool& bCoverageChanged)
{
    TMap<FIntPoint, TArray<FIntPoint>> ByRegion;
    for (const FIntPoint Chunk : Requested)
        ByRegion.FindOrAdd(FIntPoint(DivFloor(Chunk.X, RegionEdge), DivFloor(Chunk.Y, RegionEdge))).Add(Chunk);
    for (const auto& Pair : ByRegion)
        if (!PatchRegion(Pair.Key, Pair.Value, Changed, bCoverageChanged)) return false;
    return true;
}

void FVoxelPyramidStore::PatchStreamingColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed,
    TArray<FIntPoint>& Deferred, bool& bCoverageChanged)
{
    TMap<FIntPoint, TArray<FIntPoint>> ByRegion;
    for (const FIntPoint Chunk : Requested)
        ByRegion.FindOrAdd(FIntPoint(DivFloor(Chunk.X, RegionEdge), DivFloor(Chunk.Y, RegionEdge))).Add(Chunk);
    for (const auto& Pair : ByRegion)
        if (!PatchRegion(Pair.Key, Pair.Value, Changed, bCoverageChanged)) Deferred.Append(Pair.Value);
}

bool FVoxelPyramidStore::GetBrickStamp(const FTileKey& Key, uint64& Stamp, bool& bGeometry, bool& bOpaque)
{
    return QueryStreamBrick(Key, Stamp, bGeometry, bOpaque, true) == EPyramidBrickLookup::Ready;
}

EPyramidBrickLookup FVoxelPyramidStore::QueryStreamBrick(const FTileKey& Key, uint64& Stamp, bool& bGeometry,
    bool& bOpaque, bool bAllowBake, bool bRetainBootstrapSnapshot)
{
    if (Cancelled() || Key.Lod >= LevelCount || Key.Coordinate.Y < 0
        || Key.Coordinate.Y * (TileEdge << Key.Lod) >= Height) return EPyramidBrickLookup::Unavailable;
    const int32 Edge = BaseBricks >> Key.Lod;
    FRegion& Region = Probe(FIntPoint(DivFloor(Key.Coordinate.X, Edge), DivFloor(Key.Coordinate.Z, Edge)));
    bool bStaleBootstrap = false;
    if (bAllowBake)
    {
        if (!PrepareForStream(Region, {})) return EPyramidBrickLookup::Unavailable;
    }
    else
    {
        const bool bCurrentCache = Region.File && !Region.bStale && !Region.bRebuildStreamingCache
            && !Region.NeedsMaterialRevalidation()
            && (Region.bPrepared || Region.Header == Region.PreviousHeader);
        bStaleBootstrap = bRetainBootstrapSnapshot && Region.File && !Region.bRebuildStreamingCache
            && Region.Header.Status == EChunkStatus::Loaded
            && !bCurrentCache;
        if (Region.Header.Status != EChunkStatus::Missing && !bCurrentCache && !bStaleBootstrap)
            return EPyramidBrickLookup::NeedsBake;
    }

    FDirectoryEntry Entry;
    if (Region.File && Region.Header.Status != EChunkStatus::Missing)
    {
        if (!Region.LoadEntries())
        {
            if (!bAllowBake) return EPyramidBrickLookup::NeedsBake;
            if (!PrepareForStream(Region, {}, true)) return EPyramidBrickLookup::Unavailable;
        }
        if (bStaleBootstrap && !Region.bQueuedBootstrapRevalidation)
        {
            const FIntPoint Origin = Region.Coordinate * RegionEdge;
            for (int32 Index = 0; Index < RegionColumnCount; ++Index)
                if (!Region.Header.SameColumn(Region.PreviousHeader, Index)
                    || (Region.NeedsMaterialRevalidation() && Region.Header.HasColumn(Index)
                        && (Region.NeedsAllMaterialColumns() || Region.MaterialFooter.DynamicColumns[Index])))
                    BootstrapRevalidation.Add(Origin + FIntPoint(Index % RegionEdge, Index / RegionEdge));
            Region.bQueuedBootstrapRevalidation = true;
        }
        const FIntVector At(Key.Coordinate.X & (Edge - 1), Key.Coordinate.Y, Key.Coordinate.Z & (Edge - 1));
        Entry = Region.Entries[Region.Index(Key.Lod, At)];
        Entry.Offset = 0; // A different brick can shift file offsets.
        if (Entry.Kind == EBrickKind::OccludedSolid) Entry.Kind = EBrickKind::Uniform;
    }
    Stamp = FXxHash64::HashBuffer(&Entry, sizeof(Entry)).Hash;
    bGeometry = Entry.HasGeometry != 0;
    bOpaque = Entry.AllOpaque != 0;
    return EPyramidBrickLookup::Ready;
}

EPyramidBrickLookup FVoxelPyramidStore::ReadPreparedStreamBrick(const FTileKey& Key, FPyramidBrick& Brick)
{
    if (Cancelled()) return EPyramidBrickLookup::Unavailable;
    check(Key.Lod < LevelCount && Key.Coordinate.Y >= 0 && Key.Coordinate.Y * (TileEdge << Key.Lod) < Height);
    const int32 Edge = BaseBricks >> Key.Lod;
    FRegion& Region = Probe(FIntPoint(DivFloor(Key.Coordinate.X, Edge), DivFloor(Key.Coordinate.Z, Edge)));
    if (Region.Header.Status == EChunkStatus::Missing)
    {
        Brick.Cells.Reset();
        Brick.Uniform = bHasSky ? FPyramidCell{PyramidKnownAirSky | (15u << 24), 0} : FPyramidCell{};
        Brick.bAllOpaque = false;
        return EPyramidBrickLookup::Ready;
    }
    if (!Region.File || Region.bStale || Region.bRebuildStreamingCache
        || (!Region.bPrepared && Region.Header != Region.PreviousHeader)) return EPyramidBrickLookup::NeedsBake;
    const double ReadStart = FPlatformTime::Seconds();
    const bool bRead = ReadRegionBrick(Region, Key, Brick);
    Stats.PyramidReadMs += (FPlatformTime::Seconds() - ReadStart) * 1000.0;
    if (bRead) return EPyramidBrickLookup::Ready;
    Region.bRebuildStreamingCache = true;
    return EPyramidBrickLookup::NeedsBake;
}

TArray<FIntPoint> FVoxelPyramidStore::PrepareStreamRegionBatch(TConstArrayView<FTileKey> Keys, int32 MaxColdRegions,
    int64 ScratchBudget, int64* ReservedBytes)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PrepareColdRegions);
    // Regions and their handles are exclusively owned by the I/O stage. Each lane
    // writes one disjoint file and publishes only a complete, header-verified generation.
    constexpr int32 MaxLanes = 6;
    TArray<FRegion*, TInlineAllocator<MaxLanes>> Cold;
    TArray<FIntPoint> Ready;
    TSet<FIntPoint> Seen;
    const int32 Limit = FMath::Clamp(MaxColdRegions, 0, MaxLanes);
    int64 Reserved = 0;
    const double Now = FPlatformTime::Seconds();
    for (const FTileKey& Key : Keys)
    {
        if (Cold.Num() == Limit || Cancelled()) break;
        const int32 Edge = BaseBricks >> Key.Lod;
        const FIntPoint Coordinate(DivFloor(Key.Coordinate.X, Edge), DivFloor(Key.Coordinate.Z, Edge));
        if (Seen.Contains(Coordinate)) continue;
        Seen.Add(Coordinate);
        FRegion& Region = Probe(Coordinate);
        if (Now < Region.RetryAt)
        {
            ++Stats.StreamingRegionBackoffs;
            continue;
        }
        if (Region.bStale || Region.Header.Status == EChunkStatus::Skipped)
        {
            Stats.StreamingRegionRetries += Region.bStale;
            RefreshHeader(Region);
            Region.bPrepared = false;
            if (Region.Header.Status == EChunkStatus::Missing) Region.bStale = false;
        }
        if (Region.Header.Status == EChunkStatus::Missing || (Region.File && !Region.bStale && !Region.bRebuildStreamingCache
            && !Region.NeedsMaterialRevalidation()
            && (Region.bPrepared || Region.Header == Region.PreviousHeader) && Region.LoadEntries()))
        {
            Ready.Add(Coordinate);
            continue;
        }
        const int64 Reservation = RegionScratchReservation(Region.EntryCount);
        if (Reservation > ScratchBudget - Reserved) break;
        Reserved += Reservation;
        Cold.Add(&Region);
    }
    if (ReservedBytes) *ReservedBytes = Reserved;
    FSourceStats Bakes[MaxLanes];
    bool Published[MaxLanes]{};
    ParallelFor(Cold.Num(), [&](int32 Index)
    {
        if (Cancelled()) return;
        FRegion& Region = *Cold[Index];
        const bool bRebuild = Region.bRebuildStreamingCache || (Region.File && !Region.LoadEntries());
        Published[Index] = Prepare(Region, {}, bRebuild, &Bakes[Index]);
        if (!Published[Index])
        {
            Region.RetryAt = FPlatformTime::Seconds() + Region.RetryDelay;
            Region.RetryDelay = FMath::Min(2.0, Region.RetryDelay * 2.0);
        }
        else
        {
            Region.bRebuildStreamingCache = false;
            Region.RetryAt = 0.0;
            Region.RetryDelay = 0.25;
        }
    }, EParallelForFlags::BackgroundPriority | EParallelForFlags::Unbalanced);
    for (int32 Index = 0; Index < Cold.Num(); ++Index)
        if (Published[Index]) Ready.Add(Cold[Index]->Coordinate);
    for (const FSourceStats& Bake : Bakes)
    {
        Stats.CacheWriteFailures += Bake.CacheWriteFailures;
        Stats.CacheBytes += Bake.CacheBytes;
        Stats.ParseMs += Bake.ParseMs;
        Stats.McaDecompressions += Bake.McaDecompressions;
        Stats.PyramidRegionsBuilt += Bake.PyramidRegionsBuilt;
        Stats.PyramidRegionsPatched += Bake.PyramidRegionsPatched;
        Stats.PyramidBricksBaked += Bake.PyramidBricksBaked;
        Stats.PyramidWriteMs += Bake.PyramidWriteMs;
        Stats.MipMs += Bake.MipMs;
        Stats.PyramidColdRegionReaders += Bake.PyramidColdRegionReaders;
        Stats.PyramidRegionScratchPeak = FMath::Max(Stats.PyramidRegionScratchPeak, Bake.PyramidRegionScratchPeak);
    }
    return Ready;
}

void FVoxelPyramidStore::VisitStreamingColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint, bool)> MarkColumn)
{
    int32 Cached = 0, OnDisk = 0, Skipped = 0, Missing = 0;
    for (int32 RegionZ = DivFloor(Bounds.Min.Y, RegionEdge); RegionZ <= DivFloor(Bounds.Max.Y - 1, RegionEdge); ++RegionZ)
    {
        for (int32 RegionX = DivFloor(Bounds.Min.X, RegionEdge); RegionX <= DivFloor(Bounds.Max.X - 1, RegionEdge); ++RegionX)
        {
            if (Cancelled()) return;
            FRegion& Region = Probe(FIntPoint(RegionX, RegionZ));
            const FIntPoint First = Region.Coordinate * RegionEdge;
            for (int32 Z = FMath::Max(Bounds.Min.Y, First.Y); Z < FMath::Min(Bounds.Max.Y, First.Y + RegionEdge); ++Z)
            {
                for (int32 X = FMath::Max(Bounds.Min.X, First.X); X < FMath::Min(Bounds.Max.X, First.X + RegionEdge); ++X)
                {
                    const FIntPoint Chunk(X, Z);
                    const int32 Index = FColumnRegionHeader::Index(Chunk);
                    const bool bPresent = Region.Header.Status == EChunkStatus::Loaded && Region.Header.HasColumn(Index);
                    const bool bUnreadable = Region.bStale || Region.Header.Status == EChunkStatus::Skipped;
                    MarkColumn(Chunk, bPresent && !bUnreadable);
                    if (bUnreadable) ++Skipped;
                    else if (!bPresent) ++Missing;
                    else if (Region.File && !Region.Changed[Index] && Region.Header.SameColumn(Region.PreviousHeader, Index)) ++Cached;
                    else ++OnDisk;
                }
            }
        }
    }
    Stats.CachedChunks = Cached;
    Stats.ParsedChunks = OnDisk;
    Stats.SkippedChunks = Skipped;
    Stats.MissingChunks = Missing;
}

bool FVoxelPyramidStore::GetLayoutStamp(const FIntRect& Bounds, uint64& Stamp)
{
    FXxHash64Builder Hash;
    const uint64 Lut = GetPyramidMaterialLutHash();
    Hash.Update(&Lut, sizeof(Lut));
    for (int32 Z = DivFloor(Bounds.Min.Y, RegionEdge); Z <= DivFloor(Bounds.Max.Y - 1, RegionEdge); ++Z)
    {
        for (int32 X = DivFloor(Bounds.Min.X, RegionEdge); X <= DivFloor(Bounds.Max.X - 1, RegionEdge); ++X)
        {
            if (Cancelled()) return false;
            FRegion& Region = Probe(FIntPoint(X, Z));
            const EChunkStatus Status = Region.Header.Status;
            if (Status == EChunkStatus::Loaded && Region.File
                && FMemory::Memcmp(Region.Header.Bytes, Region.Disk.AnvilHeader, RegionHeaderBytes) != 0)
            {
                if (!Prepare(Region, {})) return false;
            }
            if (Status != EChunkStatus::Missing && (Status != EChunkStatus::Loaded || !Region.File || Region.bStale
                || FMemory::Memcmp(Region.Header.Bytes, Region.Disk.AnvilHeader, RegionHeaderBytes) != 0))
                return false;
            Hash.Update(&Status, sizeof(Status));
            if (Status == EChunkStatus::Loaded)
            {
                Hash.Update(&Region.Disk.DirectoryCRC32, sizeof(Region.Disk.DirectoryCRC32));
                Hash.Update(Region.Disk.Columns, sizeof(Region.Disk.Columns));
                Hash.Update(&Region.Disk.Generation, sizeof(Region.Disk.Generation));
            }
        }
    }
    Stamp = Hash.Finalize().Hash;
    return true;
}
}
