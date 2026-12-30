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
#include "HAL/PlatformMisc.h"
#include "Misc/Crc.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"

namespace MinecraftVoxelClipmap
{
static FPyramidCell ReducePyramidCellWithLut(const FPyramidCell (&Children)[8],
    int32 ChildSize, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut, uint8* WideWaterTopDrop = nullptr);

namespace
{
using namespace MinecraftAnvil;
DEFINE_LOG_CATEGORY_STATIC(LogVoxelPyramid, Log, All);
constexpr uint32 LeafOnlyVersion = 10;
constexpr uint32 FormatVersion = 11; // Adds dry, unlit vertical log occupancy at L1.
constexpr uint8 EmptyProtochunk = 1u << 7; // Extra flag on a successfully decoded, present column.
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

    bool HasColumn(int32 Index) const { return (Columns[Index] & ~EmptyProtochunk) == uint8(EChunkStatus::Loaded); }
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

FDirectoryEntry StreamEntry(FDirectoryEntry Entry)
{
    Entry.Offset = 0; // A different brick can shift file offsets.
    if (Entry.Kind == EBrickKind::OccludedSolid) Entry.Kind = EBrickKind::Uniform;
    return Entry;
}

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

    void Add(uint32 Material, int32 Height, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut, int32 Coverage = 1)
    {
        if (!(Material & PyramidPresent)) return;
        const bool bSurface = (Material & PyramidSurface) != 0;
        const int32 W = (bSurface ? 4 : 1) * Coverage;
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

struct FCanopyCoverage
{
    int32 Lower = 0, Upper = 0, Peak = 0;
    uint32 Footprint = 0;

    void Add(int32 Octant, int32 Coverage)
    {
        (Octant < 4 ? Lower : Upper) += Coverage;
        Peak = FMath::Max(Peak, Coverage);
        Footprint |= 1u << (Octant & 3);
    }

    bool Keep(const FPyramidCell (&Children)[8], int32 ChildSize, int32 SolidCount) const
    {
        // Only the first reduction sees individual blocks. Cull isolated leaves
        // and vertical strands here. At later levels a single dense child is a
        // real cluster, and a crown's volume fraction falls as cells get taller.
        const bool bBroad = (Footprint & (Footprint - 1)) != 0;
        const int32 HeightScore = Lower + 2 * Upper;
        if (ChildSize == 1)
        {
            if (!bBroad || HeightScore < 21 || Lower + Upper < 5 * SolidCount) return false;
        }
        else
        {
            const int32 Minimum = ChildSize == 2 ? 5 : ChildSize == 4 ? 4 : 3;
            // A trunk cell is itself a conservative union, not a full cube of
            // wood. Allow an attached leaf cluster to represent the crown.
            const bool bAttached = SolidCount > 0 && SolidCount <= 3 && Lower + Upper >= 2;
            if (!bAttached && ((!bBroad && Peak < 3) || HeightScore < Minimum)) return false;
        }
        if (!SolidCount) return true;
        if (SolidCount > 4) return false;

        // Only unstripped log states (including horizontal branches) qualify.
        // Roofs, terrain, emissives and non-canonical solids still win intact.
        for (const FPyramidCell& Child : Children)
        {
            if (!(Child.Solid & PyramidPresent) || GetPyramidLeafCoverage(Child)) continue;
            const int32 Visual = CanonicalVisualIndexFromMaterialId(Child.Solid & 4095u);
            if (Visual == INDEX_NONE) return false;
            FAnsiStringView Name = GetCanonicalBlockVisualKey(Visual);
            int32 State;
            if (Name.FindChar('[', State)) Name = Name.Left(State);
            if (!Name.EndsWith("_log") || Name.StartsWith("minecraft:stripped_")) return false;
        }
        return true;
    }
};

const bool* PyramidLogIds()
{
    // No dynamic IDs, horizontal axis states, stripped logs, wood or planks.
    struct FLogTable
    {
        bool IsLog[ClipmapMaterialCount]{};
        FLogTable()
        {
            for (int32 I = 0; I < GetCanonicalBlockVisualCount(); ++I)
            {
                const FAnsiStringView Name = GetCanonicalBlockVisualKey(I);
                IsLog[CanonicalVisualIdBase + I] = Name.StartsWith("minecraft:") && Name.EndsWith("_log")
                    && !Name.StartsWith("minecraft:stripped_");
            }
        }
    };
    static const FLogTable Logs;
    return Logs.IsLog;
}

bool IsPyramidVerticalLog(uint32 Solid)
{
    return (Solid & (PyramidPresent | PyramidOpaque)) == (PyramidPresent | PyramidOpaque)
        && PyramidLogIds()[Solid & 4095u];
}

bool IsValidCell(const FPyramidCell& Cell, int32 Lod, uint32 DiskVersion)
{
    if ((Cell.Solid & (PyramidLeafShape | PyramidOpaque)) == (PyramidLeafShape | PyramidOpaque))
        return Lod == 1 && DiskVersion == 11 && IsPyramidVerticalLog(Cell.Solid)
            && uint8(Cell.Water) != 0 && Cell.Water < (PyramidMixedLog | 255u);
    if (Cell.Solid & PyramidLeafShape)
        return (Cell.Solid & (PyramidPresent | PyramidOpaque)) == PyramidPresent && GetPyramidLeafCoverage(Cell)
            && (Cell.Water & PyramidDryLightMask) > 0 && (Cell.Water & PyramidDryLightMask) < 255;
    const bool bValidSolid = !Cell.Solid || (Cell.Solid & (PyramidPresent | PyramidWater)) == PyramidPresent
        || ((Cell.Solid & (PyramidKnownAirSky | PyramidKnownAirBlock))
            && !(Cell.Solid & ~(PyramidSkyMask | PyramidKnownAirSky | PyramidKnownAirBlock)));
    if (!bValidSolid) return false;
    if (Cell.Water & PyramidPresent)
        return (Cell.Water & 31u) < WetColorCount && ((Cell.Water >> 5) & 31u) < WetColorCount
            && ((Cell.Water >> 10) & 31u) < WetColorCount;
    return (!GetPyramidLeafCoverage(Cell) || (Cell.Solid & (PyramidPresent | PyramidOpaque)) == PyramidPresent)
        && (!(GetPyramidLight(Cell) >> 4) || (Cell.Solid & PyramidPresent))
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

bool UnpackBrick(const FDirectoryEntry& Entry, TConstArrayView<uint8> Encoded, FPyramidBrick& Brick, TArray<uint8>& Raw,
    int32 Lod, uint32 DiskVersion, bool* HasLogs = nullptr)
{
    Brick.Cells.Reset();
    Brick.Uniform = Entry.Uniform;
    Brick.bAllOpaque = Entry.AllOpaque != 0;
    if (HasLogs) *HasLogs = !Entry.Uniform.Water && IsPyramidVerticalLog(Entry.Uniform.Solid);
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
    for (const FPyramidCell& Cell : Palette)
    {
        if (!IsValidCell(Cell, Lod, DiskVersion)) return false;
        if (HasLogs && !Cell.Water && IsPyramidVerticalLog(Cell.Solid)) *HasLogs = true;
    }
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

// All eight children exist. A pattern *inside* each child must not be
// mistaken for a pattern of missing children one level higher.
FPyramidCell UniformParent(FPyramidCell Cell)
{
    if (Cell.Solid & PyramidLeafShape)
    {
        Cell.Solid &= ~PyramidLeafShape;
        Cell.Water &= PyramidDryLeafMask;
    }
    return Cell;
}

// Only a dry L1 log can spend its absent light on shape. Do not
// infer a column from the winning material alone. Other solid children
// still establish a mixed contact, never a candidate for shrinking.
void RecordLogShape(FPyramidCell& Parent, const FPyramidCell (&Children)[8])
{
    if (Parent.Water || !(Parent.Solid & PyramidOpaque)) return;
    uint32 Detail = 0;
    for (int32 I = 0; I < 8; ++I)
    {
        const FPyramidCell& Child = Children[I];
        if ((Child.Water & PyramidPresent) || GetPyramidLight(Child)) return;
        if (!(Child.Solid & PyramidPresent)) continue;
        const bool bMatching = (Child.Solid & (PyramidOpaque | 4095u)) == (Parent.Solid & (PyramidOpaque | 4095u));
        Detail |= bMatching ? (1u << I) : PyramidMixedLog;
    }
    if (uint8(Detail))
    {
        Parent.Solid |= PyramidLeafShape;
        Parent.Water = Detail;
    }
}

// At L2 restore exactly the v10 inputs before equality or material
// testing. A retained bit 29 would read as water to the accumulator.
void ClearLogShapes(FPyramidCell (&Children)[8])
{
    for (FPyramidCell& Cell : Children)
        if (GetPyramidLogShape(Cell)) Cell = {Cell.Solid & ~PyramidLeafShape, 0};
}

void ReduceBrickOctant(TArray<FPyramidCell>& Output, FIntVector Octant, const FPyramidBrick& Child,
    int32 ChildSize, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut = {}, TArrayView<uint8> WideWaterTopDrops = {})
{
    // Resolve the table once per octant, outside the 4096-cell loop.
    const bool* Logs = ChildSize == 1 ? PyramidLogIds() : nullptr;
    FPyramidCell Uniform = Child.Cells.IsEmpty() ? UniformParent(Child.Uniform) : FPyramidCell{};
    if (Child.Cells.IsEmpty() && Logs && !Uniform.Water && IsPyramidVerticalLog(Uniform.Solid))
        Uniform = {Uniform.Solid | PyramidLeafShape, 255u};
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
                    Dest = Uniform;
                    if (WideDrop) *WideDrop = GetPyramidWaterTopDrop(Dest);
                    continue;
                }
                const int32 At = IndexInBrick(2 * X, 2 * Y, 2 * Z);
                constexpr int32 ZStride = TileEdge, YStride = TileEdge * TileEdge;
                FPyramidCell C[8] = {Child.Cells[At], Child.Cells[At + 1],
                    Child.Cells[At + ZStride], Child.Cells[At + ZStride + 1],
                    Child.Cells[At + YStride], Child.Cells[At + YStride + 1],
                    Child.Cells[At + YStride + ZStride], Child.Cells[At + YStride + ZStride + 1]};
                if (ChildSize == 2) ClearLogShapes(C);
                Dest = ReducePyramidCellWithLut(C, ChildSize, DynamicLut, WideDrop);
                if (Logs && Logs[Dest.Solid & 4095u]) RecordLogShape(Dest, C);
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
    if (ChildSize == 2)
    {
        FPyramidCell Plain[8];
        FMemory::Memcpy(Plain, Children, sizeof(Plain));
        ClearLogShapes(Plain);
        return ReducePyramidCellWithLut(Plain, ChildSize, {});
    }
    FPyramidCell Parent = ReducePyramidCellWithLut(Children, ChildSize, {});
    if (ChildSize == 1 && IsPyramidVerticalLog(Parent.Solid)) RecordLogShape(Parent, Children);
    return Parent;
}

static FPyramidCell ReducePyramidCellWithLut(const FPyramidCell (&Children)[8],
    int32 ChildSize, TConstArrayView<FPackedClipmapMaterialGpu> DynamicLut, uint8* WideWaterTopDrop)
{
    if (Children[0] == Children[1] && Children[0] == Children[2] && Children[0] == Children[3]
        && Children[0] == Children[4] && Children[0] == Children[5] && Children[0] == Children[6] && Children[0] == Children[7])
    {
        if (WideWaterTopDrop) *WideWaterTopDrop = GetPyramidWaterTopDrop(Children[0]);
        return UniformParent(Children[0]);
    }
    FColorAccumulator Solid, Water;
    FCanopyCoverage Canopy;
    int32 HighestWaterTop = 0;
    uint32 AirSkySum = 0, KnownAir = 0, KnownLight = 0, LightEnergy = 0;
    uint32 ChildLight[8];
    for (int32 I = 0; I < 8; ++I)
    {
        if (const uint32 Coverage = GetPyramidLeafCoverage(Children[I]))
            Canopy.Add(I, int32(Coverage));
        else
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
    uint32 LeafWord = 0, OccupiedOctants = 0;
    if (Canopy.Footprint && !Water.Count && Canopy.Keep(Children, ChildSize, Solid.Count))
    {
        // Reuse the accumulator only for the winning class. A trunk's opacity
        // and sky level must not cross over to the selected leaf material.
        if (Solid.Count) Solid = {};
        for (int32 I = 0; I < 8; ++I)
        {
            // Include enclosed logs in the silhouette even when the canopy
            // won the material vote. Never trim a sampled branch.
            if (Children[I].Solid & PyramidPresent) OccupiedOctants |= 1u << I;
            if (const uint32 Coverage = GetPyramidLeafCoverage(Children[I]))
                Solid.Add(SelectPyramidMaterial(Children[I]), I / 4, DynamicLut, int32(Coverage));
        }
        // A selected thin crown still needs a nonzero leaf tag. Otherwise the
        // next reduction would promote it to an ordinary, uncullable solid.
        LeafWord = uint32(FMath::Max(1, (Canopy.Lower + Canopy.Upper + 4) / 8)) << 29;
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
        if (!KnownAir && Canopy.Footprint)
        {
            // If only foliage and unknown samples were present, keep its
            // measured light when the coarse geometry becomes air.
            for (const FPyramidCell& Child : Children)
                if (GetPyramidLeafCoverage(Child))
                {
                    AirSkySum += GetPyramidNeighborSky(Child);
                    ++KnownAir;
                }
        }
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
        Water.Pack(true, bWaterSurface) | ((uint32(Drop) << 15) & PyramidWetTopMask) | LeafWord};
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
    if (LeafWord && !Light && OccupiedOctants != 0xff)
    {
        Parent.Solid |= PyramidLeafShape;
        Parent.Water |= OccupiedOctants;
    }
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

    bool NeedsUpgrade() const { return File && Disk.Version == LeafOnlyVersion; }

    int32 LevelOf(int32 At) const
    {
        int32 Lod = 0;
        while (Lod + 1 < LevelCount && At >= Starts[Lod + 1]) ++Lod;
        return Lod;
    }

    // The I/O owner only needs a bit per sampled brick. The old directory is
    // still available at publication, including for a deferred region repair.
    void ObserveBrick(int32 At, bool bMissing)
    {
        if (ObservedBricks.IsEmpty()) ObservedBricks.Init(false, EntryCount);
        if (bObservedMissing != bMissing)
        {
            InvalidateObserved();
            bObservedMissing = bMissing;
        }
        ObservedBricks[At] = true;
    }

    void InvalidateObserved(TConstArrayView<FDirectoryEntry> Updated = {})
    {
        for (TConstSetBitIterator<> Bit(ObservedBricks); Bit; ++Bit)
        {
            const int32 At = Bit.GetIndex();
            if (!Updated.IsEmpty() && !bObservedMissing && Entries.IsValidIndex(At))
            {
                const auto Before = StreamEntry(Entries[At]);
                const auto After = StreamEntry(Updated[At]);
                if (FMemory::Memcmp(&Before, &After, sizeof(Before)) == 0) continue;
            }
            if (ChangedBricks.IsEmpty()) ChangedBricks.Init(false, EntryCount);
            ChangedBricks[At] = true;
            ObservedBricks[At] = false;
        }
    }

    void TakeBrickChanges(TArray<FTileKey>& Out)
    {
        int32 Lod = 0;
        for (TConstSetBitIterator<> Bit(ChangedBricks); Bit; ++Bit)
        {
            const int32 At = Bit.GetIndex();
            while (Lod + 1 < LevelCount && At >= Starts[Lod + 1]) ++Lod;
            const int32 Edge = BaseBricks >> Lod;
            const int32 Local = At - Starts[Lod];
            Out.Add({FIntVector(Coordinate.X * Edge + Local % Edge, Local / (Edge * Edge),
                Coordinate.Y * Edge + (Local / Edge) % Edge), uint8(Lod)});
        }
        ChangedBricks.Reset();
    }

    bool LoadHeader(const int32 ExpectedMinY, const int32 ExpectedHeight)
    {
        MaterialFooter = {};
        File = OpenCacheFile(Path);
        if (!File) return false;
        const auto Read = [this, ExpectedMinY, ExpectedHeight]
        {
            if (!File->Read(reinterpret_cast<uint8*>(&Disk), sizeof(Disk))
                || FMemory::Memcmp(Disk.MagicBytes, Magic, sizeof(Magic)) != 0
                || (Disk.Version != FormatVersion && Disk.Version != LeafOnlyVersion)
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
                if (bPresent ? !Disk.HasColumn(I) : State != uint8(EChunkStatus::Missing)) return false;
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
            for (int32 At = 0; At < Entries.Num(); ++At)
            {
                const FDirectoryEntry& Entry = Entries[At];
                if (Entry.HasGeometry > 1 || Entry.AllOpaque > 1 || Entry.Kind > EBrickKind::Palette
                    || !IsValidCell(Entry.Uniform, LevelOf(At), Disk.Version)) return false;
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
        return ReadPayload(At, Compressed) && UnpackBrick(Entries[At], Compressed, Brick, Raw, LevelOf(At), Disk.Version);
    }

    // A cold bake fills an absent child with default sky, but the unused
    // directory slot itself stays all zero. Recreate that input only for an
    // empty slot whose entire *old* footprint had no columns. The current
    // header may already include a newly generated quarter of a base brick.
    bool OldStackHasColumns(int32 At) const
    {
        const int32 Lod = LevelOf(At);
        const int32 Edge = BaseBricks >> Lod;
        const int32 Span = RegionEdge / Edge;
        const int32 Local = At - Starts[Lod];
        const int32 First = (Local / Edge % Edge) * Span * RegionEdge + (Local % Edge) * Span;
        for (int32 Z = 0; Z < Span; ++Z)
            for (int32 X = 0; X < Span; ++X)
                if (Disk.HasColumn(First + Z * RegionEdge + X)) return true;
        return false;
    }

    bool IsAbsentChild(int32 At) const
    {
        return Entries[At].Kind == EBrickKind::Air && !OldStackHasColumns(At);
    }

    bool ReadBakeInput(int32 At, bool bSky, FPyramidBrick& Brick)
    {
        if (!Read(At, Brick)) return false;
        if (bSky && IsAbsentChild(At)) Brick.Uniform = {PyramidKnownAirSky | (15u << 24), 0};
        return true;
    }

    // Older incremental bakes could read an unallocated child slot as
    // black air. Only a completely zero octant over an absent child proves
    // that artifact. Rebuild that parent stack and its ancestors from the
    // checked children. Never edit an actual light field in place.
    bool NeedsSparseRepair(const FPyramidBrick& Parent, int32 Lod, FIntVector Base) const
    {
        const int32 Edge = BaseBricks >> (Lod - 1);
        const int32 ChildHeight = (Starts[Lod] - Starts[Lod - 1]) / (Edge * Edge);
        constexpr int32 Half = TileEdge / 2;
        for (int32 Z : {0, 1}) for (int32 Y : {0, 1}) for (int32 X : {0, 1})
        {
            const FIntVector Child = Base * 2 + FIntVector(X, Y, Z);
            if (Child.Y >= ChildHeight || !IsAbsentChild(Index(Lod - 1, Child))) continue;
            const int32 Start = IndexInBrick(X * Half, Y * Half, Z * Half);
            if (Parent.At(Start) != FPyramidCell{}) continue;
            if (Parent.Cells.IsEmpty()) return true;
            bool bEmpty = true;
            for (int32 Row = 0; bEmpty && Row < Half; ++Row)
                for (int32 Depth = 0; bEmpty && Depth < Half; ++Depth)
                    for (int32 Col = 0; Col < Half; ++Col)
                        if (Parent.At(Start + IndexInBrick(Col, Row, Depth)) != FPyramidCell{}) { bEmpty = false; break; }
            if (bEmpty) return true;
        }
        return false;
    }

    // An upgrade republishes older payloads, including ones outside the requested
    // page. Check all of them on the same read-only handle before trusting any.
    // Only dry opaque logs in an old L1 brick can gain detail. Uniform bricks
    // have no payload; their cells were validated by LoadEntries.
    enum class EInspection { Valid, Corrupt, Cancelled };
    EInspection InspectLegacy(TArray<FIntVector>& LogBricks, TArray<TSet<FIntPoint>>& SparseParents,
        bool bSky, TFunctionRef<bool()> Stop)
    {
        FPyramidBrick Brick;
        if (bSky) SparseParents.SetNum(LevelCount);
        for (int32 At = 0; At < EntryCount; ++At)
        {
            if (Stop()) return EInspection::Cancelled;
            const int32 Lod = LevelOf(At);
            // Include uniform and Air parents. Even when a region is
            // sparse, an entirely absent parent stays unallocated.
            const bool bBoundaryCandidate = bSky && Lod > 0 && OldStackHasColumns(At);
            if (Lod != 1 && !Entries[At].Bytes && !bBoundaryCandidate) continue;
            bool bLogs = false;
            if (!ReadPayload(At, Compressed) || !UnpackBrick(Entries[At], Compressed, Brick, Raw, Lod,
                Disk.Version, Lod == 1 ? &bLogs : nullptr)) return EInspection::Corrupt;
            if (bLogs || bBoundaryCandidate)
            {
                const int32 Edge = BaseBricks >> Lod;
                const int32 Local = At - Starts[Lod];
                const FIntVector Base(Local % Edge, Local / (Edge * Edge), (Local / Edge) % Edge);
                if (bLogs) LogBricks.Add(Base);
                if (bBoundaryCandidate && NeedsSparseRepair(Brick, Lod, Base))
                    SparseParents[Lod].Add(FIntPoint(Base.X, Base.Z));
            }
        }
        return EInspection::Valid;
    }

    bool MatchesGeneration(IFileHandle& Current) const
    {
        FDiskHeader HeaderOnDisk;
        return Current.Read(reinterpret_cast<uint8*>(&HeaderOnDisk), sizeof(HeaderOnDisk))
            && FMemory::Memcmp(&HeaderOnDisk, &Disk, sizeof(Disk)) == 0;
    }

    bool SameCacheGeneration() const
    {
        auto Current = OpenCacheFile(Path);
        return Current && MatchesGeneration(*Current);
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
    TBitArray<> ObservedBricks, ChangedBricks;
    TBitArray<> DeferredSaves; // GT only. Never read by a bake or the I/O worker.
    TBitArray<> UpgradeSaves; // I/O owner only. Preserve forced same-slot edits through failed upgrades.
    bool bObservedMissing = false;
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
            const bool bLoaded = Region.File && Region.Disk.HasColumn(Index);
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

TBitArray<>* FVoxelPyramidStore::FindDeferredStreamSaves(FIntPoint Coordinate)
{
    // Only the map can relocate. Each region is separately owned until
    // the session closes, after the scheduler has stopped using the reader.
    FScopeLock Lock(&RegionIndexLock);
    const auto* Found = Regions.Find(Coordinate);
    return Found ? &(*Found)->DeferredSaves : nullptr;
}

FVoxelPyramidStore::FRegion& FVoxelPyramidStore::Probe(FIntPoint Coordinate)
{
    if (const auto* Existing = Regions.Find(Coordinate))
    {
        (*Existing)->RefreshMaterialStamps();
        return **Existing;
    }
    const double Start = FPlatformTime::Seconds();
    auto NewRegion = MakeUnique<FRegion>(Coordinate,
        Directory / FString::Printf(TEXT("r.%d.%d.vgpyr"), Coordinate.X, Coordinate.Y), Height);
    FRegion& Region = *NewRegion;
    {
        // Publish before reading the first header, without holding a GT
        // lock through any file operation. There is only one map writer.
        FScopeLock Lock(&RegionIndexLock);
        Regions.Add(Coordinate, MoveTemp(NewRegion));
    }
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
    if (Region.Header.Status == EChunkStatus::Missing && !Region.bObservedMissing) Region.InvalidateObserved();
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
    if (Region.NeedsUpgrade() && !Forced.IsEmpty())
    {
        if (Region.UpgradeSaves.IsEmpty()) Region.UpgradeSaves.Init(false, RegionColumnCount);
        for (FIntPoint Chunk : Forced) Region.UpgradeSaves[FColumnRegionHeader::Index(Chunk)] = true;
    }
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
    const bool bUpgrade = Region.NeedsUpgrade();
    if (bUpgrade)
    {
        Region.DynamicMaterials = FDynamicMaterialRegistry::FindActive(Directory);
        Region.MaterialStamps = {};
        Region.MaterialRevision = Region.ObservedSince = 0;
    }
    Region.RefreshMaterialStamps(&MaterialChanges);
    bRebuild |= Region.bRebuildStreamingCache;
    if (!bUpgrade && Region.bPrepared && Forced.IsEmpty() && !bRebuild && !Region.NeedsMaterialRevalidation()) return !Region.bStale;
    Region.bPrepared = true;
    Region.bStale = false;
    if (Region.Header.Status != EChunkStatus::Loaded)
    {
        if (Region.Header.Status == EChunkStatus::Missing)
        {
            if (!Region.bObservedMissing) Region.InvalidateObserved();
            Region.File.Reset();
            Region.Entries.Reset();
            return Forced.IsEmpty();
        }
        Region.bStale = true;
        if (Region.File && !Region.LoadEntries()) Region.File.Reset();
        return false;
    }
    if (!bUpgrade && Region.File && Forced.IsEmpty() && !bRebuild && !Region.NeedsMaterialRevalidation()
        && Region.Header == Region.PreviousHeader) return true;
    bool bHasPrevious = !bRebuild && Region.LoadEntries();
    TArray<FIntVector> LogBricks;
    TArray<TSet<FIntPoint>> SparseParents;
    const bool bRevalidateMaterials = bHasPrevious && !Region.ObservedSince && Region.NeedsMaterialRevalidation();
    TBitArray<> Dirty(false, RegionColumnCount);
    FDiskHeader NewHeader;
    FDiskMaterialFooter NewMaterialFooter;
    NewMaterialFooter.SceneStamp = Region.MaterialStamps.Scene;
    NewMaterialFooter.BiomeStamp = Region.MaterialStamps.Biomes;
    if (bHasPrevious)
    {
        FMemory::Memcpy(NewHeader.Columns, Region.Disk.Columns, sizeof(NewHeader.Columns));
        FMemory::Memcpy(NewMaterialFooter.DynamicColumns, Region.MaterialFooter.DynamicColumns, sizeof(NewMaterialFooter.DynamicColumns));
    }
    for (int32 I = 0; I < RegionColumnCount; ++I)
    {
        Dirty[I] = bHasPrevious ? !Region.Header.SameColumn(Region.PreviousHeader, I)
            || (Region.ObservedSince && MaterialChanges[I] && Region.Header.HasColumn(I))
            || (bRevalidateMaterials && Region.MaterialFooter.DynamicColumns[I] != 0)
            || (bRevalidateMaterials && Region.NeedsAllMaterialColumns() && Region.Header.HasColumn(I))
            : Region.Header.HasColumn(I);
    }
    for (const FIntPoint At : Forced) Dirty[FColumnRegionHeader::Index(At)] = true;
    for (TConstSetBitIterator<> Bit(Region.UpgradeSaves); Bit; ++Bit) Dirty[Bit.GetIndex()] = true;
    if (!bUpgrade && bHasPrevious && !Dirty.Contains(true) && !bRevalidateMaterials)
    {
        if (Region.ObservedSince) Region.ObservedSince = Region.MaterialRevision;
        return true;
    }

    const double ParseStart = FPlatformTime::Seconds();
    const auto Guard = OpenColumnRegionReader(AnvilDirectory, Region.Coordinate, MinY, Height, bHasSky, Region.DynamicMaterials);
    if (Guard->GetHeader() != Region.Header) { Region.bStale = true; return false; }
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
    if (bUpgrade && bHasPrevious)
    {
        const auto Inspection = Region.InspectLegacy(LogBricks, SparseParents, bHasSky, Cancelled);
        if (Inspection == FRegion::EInspection::Cancelled) { Region.bStale = true; return false; }
        if (Inspection == FRegion::EInspection::Corrupt)
        {
            UE_LOG(LogVoxelPyramid, Display, TEXT("Rejected corrupt v10 payload region=(%d,%d); rebuilding from Anvil"),
                Region.Coordinate.X, Region.Coordinate.Y);
            LogBricks.Reset();
            SparseParents.Reset();
            bHasPrevious = false;
            NewHeader = {};
            FMemory::Memzero(NewMaterialFooter.DynamicColumns, sizeof(NewMaterialFooter.DynamicColumns));
            // With no trusted base materialize every present column. Deleted
            // columns still in Dirty are explicitly cleared to empty space.
            for (int32 I = 0; I < RegionColumnCount; ++I)
                if (Region.Header.HasColumn(I)) Dirty[I] = true;
        }
    }
    // Keep compressed bricks in RAM during a region bake instead of spooling through a
    // temporary file 3 times. A typical compressed Overworld region is ~1-3 MiB.
    const FIntPoint FirstChunk = Region.Coordinate * RegionEdge;
    const int32 BaseHeight = FMath::DivideAndRoundUp(Height, TileEdge);

    struct FStackPatch
    {
        FIntPoint At;
        TArray<FEncodedBrick> Lod0;
        int32 Decompressions = 0;
        bool bComplete = false;
        bool bSameLod0 = false;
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
    // Only the initial streaming pass may reuse a parent. A live refresh
    // can supersede an earlier patch even when its final bytes match disk.
    bool bCompareLod0 = bStreaming && bHasPrevious && !bUpgrade && !Region.NeedsMaterialRevalidation()
        && Region.MaterialFooter.SceneStamp == Region.MaterialStamps.Scene
        && Region.MaterialFooter.BiomeStamp == Region.MaterialStamps.Biomes;
    const auto Bake = [&](IColumnRegionReader& Source, FStackPatch& Stack, TArray<FPyramidBrick>& Bricks,
        TArray<FSurfaceVoxel>& Samples, TArray<FColumnVisualInfo>& Visuals, FColumnSkyLight& Sky, FColumnBlockLight& Block)
    {
        if (Cancelled()) return;
        const FPyramidCell DefaultSkyAir = bHasSky ? FPyramidCell{PyramidKnownAirSky | (15u << 24), 0} : FPyramidCell{};
        // Inspection has already checked the v10 payload. When all four
        // columns will replace every row, avoid decoding that same input
        // again. Partial top bricks still inherit their exact padding.
        const int32 First = 2 * (Stack.At.X + Stack.At.Y * RegionEdge);
        Stack.bSameLod0 = bCompareLod0;
        if (Stack.bSameLod0)
        {
            for (int32 I : {First, First + 1, First + RegionEdge, First + RegionEdge + 1})
                if (Dirty[I] && (!Region.Disk.HasColumn(I) || !Region.Header.HasColumn(I))) Stack.bSameLod0 = false;
        }
        if (Stack.bSameLod0) Stack.Lod0.SetNum(BaseHeight);
        const bool bFullRewrite = bUpgrade && bHasPrevious && Dirty[First] && Dirty[First + 1]
            && Dirty[First + RegionEdge] && Dirty[First + RegionEdge + 1];
        for (int32 Y = 0; Y < BaseHeight; ++Y)
        {
            FPyramidBrick& Brick = Bricks[Y];
            Brick.Uniform = DefaultSkyAir;
            Brick.Cells.Reset();
            if (bHasPrevious && (!bFullRewrite || (Y + 1) * TileEdge > Height)
                && !Region.ReadBakeInput(Region.Index(0, FIntVector(Stack.At.X, Y, Stack.At.Y)), bHasSky, Brick))
            {
                if (bStreaming) Region.bRebuildStreamingCache = true;
                return;
            }
            // Take ownership immediately, before the next read overwrites
            // the decoder scratch. Reuse the output slots one stack at a time.
            if (Stack.bSameLod0) Stack.Lod0[Y].Payload = MoveTemp(Region.Compressed);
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
                NewHeader.Columns[ColumnIndex] = uint8(Status) | (Status == EChunkStatus::Loaded
                    && Samples.IsEmpty() && Source.LastColumnIsEmptyProtochunk() ? EmptyProtochunk : 0);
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
                    if (Sample.Flags & FSurfaceVoxel::Leaves) Cell.Water |= PyramidDryLeafMask;
                    SetPyramidLight(Cell, Light);
                }
            }
        }
        if (Stack.bSameLod0)
        {
            for (int32 I : {First, First + 1, First + RegionEdge, First + RegionEdge + 1})
                if (NewHeader.Columns[I] != Region.Disk.Columns[I]
                    || NewMaterialFooter.DynamicColumns[I] != Region.MaterialFooter.DynamicColumns[I]) Stack.bSameLod0 = false;
        }
        Stack.Lod0.SetNum(BaseHeight);
        for (int32 Y = 0; Y < BaseHeight; ++Y)
        {
            FEncodedBrick& Output = Stack.Lod0[Y];
            if (!Stack.bSameLod0)
            {
                BakeBrick(Output, Bricks[Y].Cells);
                continue;
            }
            TArray<uint8> Previous = MoveTemp(Output.Payload);
            BakeBrick(Output, Bricks[Y].Cells);
            const int32 Index = Region.Index(0, FIntVector(Stack.At.X, Y, Stack.At.Y));
            const FDirectoryEntry Before = StreamEntry(Region.Entries[Index]);
            // Ignore only physical location and neighbour-derived occlusion.
            // A CRC alone cannot prove equality. Require every encoded byte.
            Stack.bSameLod0 = FMemory::Memcmp(&Before, &Output.Entry, sizeof(Before)) == 0
                && Previous == Output.Payload;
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
    bCompareLod0 = false;
    bool bReusedParents = false;
    TMap<int32, FEncodedBrick> Patch;
    const auto MergeStacks = [&]() -> bool
    {
        const double MipStart = FPlatformTime::Seconds();
        TArray<FPackedClipmapMaterialGpu> DynamicLut;
        if (Region.DynamicMaterials)
            for (const auto& Props : Region.DynamicMaterials->GetVisualProps()) DynamicLut.Add(PackVisual(Props));
        int32 Built = Stacks.Num() * BaseHeight;
        TSet<FIntPoint> DirtyStacks, Unchanged;
        for (FStackPatch& Stack : Stacks)
        {
            if (Stack.bSameLod0) Unchanged.Add(Stack.At);
            else DirtyStacks.Add(Stack.At);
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
            if (SparseParents.IsValidIndex(Lod))
            {
                for (const FIntPoint At : SparseParents[Lod]) DirtyStacks.Add(At);
                SparseParents[Lod].Reset(); // only the first merge corrects historical data
            }
            const int32 Tall = FMath::DivideAndRoundUp(Height, TileEdge << Lod);
            const int32 ChildHeight = FMath::DivideAndRoundUp(Height, TileEdge << (Lod - 1));
            if (!Unchanged.IsEmpty())
            {
                TSet<FIntPoint> Reuse;
                for (FIntPoint At : Unchanged)
                {
                    const FIntPoint ParentAt = At / 2;
                    if (DirtyStacks.Contains(ParentAt) || Reuse.Contains(ParentAt)) continue;
                    // A retained ancestor must also pass the normal read
                    // checks. Rebuild a failed ancestor and propagate it.
                    bool bReadable = true;
                    for (int32 Y = 0; Y < Tall && bReadable; ++Y)
                    {
                        if (Cancelled()) return false;
                        bReadable = Region.Read(Region.Index(Lod, FIntVector(ParentAt.X, Y, ParentAt.Y)), Child);
                    }
                    if (bReadable) Reuse.Add(ParentAt);
                    else DirtyStacks.Add(ParentAt);
                }
                Unchanged = MoveTemp(Reuse);
                bReusedParents |= !Unchanged.IsEmpty();
            }
            const auto MergeParent = [&](FIntVector Base, bool bCleanUpgrade) -> bool
            {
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
                            bOk = UnpackBrick(New->Entry, New->Payload, Child, Region.Raw, Lod - 1, FormatVersion);
                        }
                        else if (bHasPrevious) bOk = Region.ReadBakeInput(Index, bHasSky, Child);
                        if (!bOk) { Region.bStale = true; return false; }
                    }
                    ReduceBrickOctant(Parent, Octant, Child, 1 << (Lod - 1), DynamicLut);
                }
                const int32 ParentAt = Region.Index(Lod, Base);
                if (bCleanUpgrade)
                {
                    // Reusing higher levels is valid only if the whole L1 brick
                    // (including tint, water and light) differs by shape alone.
                    bool bSame = Region.Read(ParentAt, Child);
                    for (int32 I = 0; bSame && I < PyramidCellCount; ++I)
                    {
                        const FPyramidCell Cell = Parent[I];
                        const FPyramidCell Plain = GetPyramidLogShape(Cell)
                            ? FPyramidCell{Cell.Solid & ~PyramidLeafShape, 0} : Cell;
                        bSame = Child.At(I) == Plain;
                    }
                    if (!bSame)
                    {
                        Region.bRebuildStreamingCache = true;
                        UE_LOG(LogVoxelPyramid, Display, TEXT("Inconsistent v10 L1 region=(%d,%d) brick=%d; source rebuild required"),
                            Region.Coordinate.X, Region.Coordinate.Y, ParentAt);
                        return false;
                    }
                }
                FEncodedBrick& Brick = Patch.Add(ParentAt);
                BakeBrick(Brick, Parent);
                ++Built;
                return true;
            };
            for (const FIntPoint At : DirtyStacks)
            {
                for (int32 Y = 0; Y < Tall; ++Y)
                    if (!MergeParent(FIntVector(At.X, Y, At.Y), false)) return false;
            }
            if (Lod == 1 && !LogBricks.IsEmpty())
            {
                // Clean v10 parents gain detail only. Log masks are stripped
                // before the next reduction, so only real edits propagate up.
                for (FIntVector Base : LogBricks)
                {
                    if (Cancelled()) return false;
                    if (!DirtyStacks.Contains(FIntPoint(Base.X, Base.Z)) && !MergeParent(Base, true)) return false;
                }
                LogBricks.Reset(); // Follow-up live snapshot deltas use only dirty stacks.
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
    enum class EPublish { Published, Cancelled, SnapshotChanged, InputsChanged, IoFailure };
    const auto MaterialsCurrent = [&]
    {
        if (FDynamicMaterialRegistry::FindActive(Directory) != Region.DynamicMaterials) return false;
        if (!Region.DynamicMaterials) return true;
        const auto Live = Region.DynamicMaterials->GetAnvilMaterials(Region.Coordinate);
        return Live.Revision == Region.MaterialRevision && Live.Fingerprints.Scene == Region.MaterialStamps.Scene
            && Live.Fingerprints.Biomes == Region.MaterialStamps.Biomes;
    };
    const auto IoFailure = [&](const TCHAR* Stage, int32 BrickIndex = INDEX_NONE)
    {
        const uint32 LastError = FPlatformMisc::GetLastError();
        UE_LOG(LogVoxelPyramid, Warning,
            TEXT("Pyramid cache I/O failure stage=%s region=(%d,%d) brick=%d last_system_error=%u path=%s"),
            Stage, Region.Coordinate.X, Region.Coordinate.Y, BrickIndex, LastError, *Region.Path);
        return EPublish::IoFailure;
    };
    const auto Publish = [&]() -> EPublish
    {
        FMemory::Memcpy(NewHeader.MagicBytes, Magic, sizeof(Magic));
        NewHeader.MaterialLutHash = GetPyramidMaterialLutHash();
        NewHeader.MinY = MinY;
        NewHeader.MaxY = MinY + Height - 1;
        NewHeader.Generation = FPlatformTime::Cycles64() | 1;
        if (bUpgrade && NewHeader.Generation == Region.Disk.Generation) NewHeader.Generation ^= 2;
        FMemory::Memcpy(NewHeader.AnvilHeader, Region.Header.Bytes, RegionHeaderBytes);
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
        if (!bUpgrade && bHasPrevious && NewHeader.DirectoryCRC32 == Region.Disk.DirectoryCRC32
            && FMemory::Memcmp(Updated.GetData(), Region.Entries.GetData(), DirectoryBytes) == 0
            && FMemory::Memcmp(NewHeader.Columns, Region.Disk.Columns, sizeof(NewHeader.Columns)) == 0)
        {
            NewHeader.Generation = Region.Disk.Generation;
        }
        NewHeader.HeaderCRC32 = HeaderCRC(NewHeader);
        // Do not certify a mixed palette on disk when a material reply landed during
        // the bake. The live reader will replay its exact column delta below.
        if ((bUpgrade || bReusedParents) && !MaterialsCurrent()) return EPublish::InputsChanged;
        if (!bUpgrade && Region.DynamicMaterials && Region.DynamicMaterials->GetAnvilMaterials(Region.Coordinate).Revision != Region.MaterialRevision)
            NewMaterialFooter.SceneStamp = 0;
        NewMaterialFooter.Generation = NewHeader.Generation;
        NewMaterialFooter.CRC = NewMaterialFooter.ComputeCRC();
        const double WriteStart = FPlatformTime::Seconds();
        const FString Temporary = Region.Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
        auto& Files = CacheFiles();
        bool bTemporaryCreated = false;
        const auto Write = [&]() -> EPublish
        {
            if (Cancelled()) return EPublish::Cancelled;
            if (!Files.CreateDirectoryTree(*Directory)) return IoFailure(TEXT("create_directory"));
            TUniquePtr<IFileHandle> File(Files.OpenWrite(*Temporary));
            if (!File) return IoFailure(TEXT("open_temporary"));
            bTemporaryCreated = true;
            if (!File->Write(reinterpret_cast<const uint8*>(&NewHeader), sizeof(NewHeader))) return IoFailure(TEXT("write_header"));
            if (!File->Write(reinterpret_cast<const uint8*>(Updated.GetData()), DirectoryBytes)) return IoFailure(TEXT("write_directory"));
            TArray<uint8> Copied;
            for (int32 Index = 0; Index < Updated.Num(); ++Index)
            {
                if (!Updated[Index].Bytes) continue;
                if (Cancelled()) return EPublish::Cancelled;
                if (const FEncodedBrick* New = Patch.Find(Index))
                {
                    if (!File->Write(New->Payload.GetData(), New->Payload.Num())) return IoFailure(TEXT("write_brick"), Index);
                }
                else
                {
                    if (!Region.ReadPayload(Index, Copied)) return IoFailure(TEXT("read_previous_brick"), Index);
                    if (!File->Write(Copied.GetData(), Copied.Num())) return IoFailure(TEXT("copy_brick"), Index);
                }
            }
            if (NewMaterialFooter.SceneStamp
                && !File->Write(reinterpret_cast<const uint8*>(&NewMaterialFooter), sizeof(NewMaterialFooter)))
                return IoFailure(TEXT("write_footer"));
            if (!File->Flush(false)) return IoFailure(TEXT("flush"));
            File.Reset();
            if (Cancelled()) return EPublish::Cancelled;
            if ((bUpgrade || bReusedParents) && (!Region.SameCacheGeneration() || !MaterialsCurrent())) return EPublish::InputsChanged;
            if (!Guard->IsCurrent()) return EPublish::SnapshotChanged;
            if (!bUpgrade) Region.File.Reset();
            if (ReplaceCacheFile(Temporary, Region.Path)) return EPublish::Published;
            const EPublish Failure = IoFailure(TEXT("replace"));
            if (!bUpgrade) Region.File = OpenCacheFile(Region.Path);
            return Failure;
        };
        const EPublish Result = Write();
        if (Result != EPublish::Published)
        {
            if (bTemporaryCreated && !Files.DeleteFile(*Temporary)) return IoFailure(TEXT("delete_temporary"));
            return Result;
        }
        BuildStats.PyramidWriteMs += (FPlatformTime::Seconds() - WriteStart) * 1000.0;
        return EPublish::Published;
    };

    // A save can also land during serialization. Retry only source changes,
    // never actual disk errors. Bound the number of replacement snapshots.
    int32 Refreshes = 0;
    for (;;)
    {
        const bool bChangedBeforeWrite = bStreaming && !Guard->IsCurrent();
        const EPublish Result = bChangedBeforeWrite ? EPublish::SnapshotChanged : Publish();
        if (Result == EPublish::Published) break;
        if (Result == EPublish::SnapshotChanged)
        {
            const bool bRetry = bStreaming && Refreshes < 2 && !Cancelled();
            if (bRetry && RefreshSnapshot()) { ++Refreshes; continue; }
            if (bUpgrade) Region.bRebuildStreamingCache = true; // A same-slot save may leave the header unchanged.
            UE_LOG(LogVoxelPyramid, Display,
                TEXT("Pyramid snapshot changed region=(%d,%d) stage=%s refreshes=%d refresh_failed=%d publication deferred"),
                Region.Coordinate.X, Region.Coordinate.Y, bChangedBeforeWrite ? TEXT("before_write") : TEXT("during_write"),
                Refreshes, int32(bRetry));
        }
        else if (Result == EPublish::InputsChanged)
        {
            UE_LOG(LogVoxelPyramid, Display, TEXT("Pyramid inputs changed region=(%d,%d); publication deferred"),
                Region.Coordinate.X, Region.Coordinate.Y);
            if (!Region.SameCacheGeneration())
            {
                Region.Entries.Reset();
                Region.LoadHeader(MinY, Height);
                Region.bRebuildStreamingCache = true;
            }
        }
        else if (Result == EPublish::Cancelled)
        {
            UE_LOG(LogVoxelPyramid, Display, TEXT("Pyramid publication cancelled region=(%d,%d) refreshes=%d"),
                Region.Coordinate.X, Region.Coordinate.Y, Refreshes);
        }
        else ++BuildStats.CacheWriteFailures;
        Region.bStale = true;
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
    Region.InvalidateObserved(Updated);
    Region.Entries = MoveTemp(Updated);
    Region.File = OpenCacheFile(Region.Path);
    if (bUpgrade && Region.File && !Region.MatchesGeneration(*Region.File))
    {
        // A concurrent publisher won the pathname after our rename.
        // Do not pair its payload with the directory we just built.
        UE_LOG(LogVoxelPyramid, Display, TEXT("Pyramid upgrade superseded on reopen region=(%d,%d)"),
            Region.Coordinate.X, Region.Coordinate.Y);
        Region.Entries.Reset();
        Region.File.Reset();
        Region.bStale = Region.bRebuildStreamingCache = true;
        return false;
    }
    if (!Region.File)
    {
        IoFailure(TEXT("reopen_published"));
        Region.Entries.Reset();
        Region.bRebuildStreamingCache = true;
        Region.bStale = true;
        ++BuildStats.CacheWriteFailures;
        return false;
    }
    Region.UpgradeSaves.Reset();
    if (bUpgrade || bRebuild) Region.bRebuildStreamingCache = false;
    BuildStats.PyramidRegionsPatched += bHasPrevious;
    BuildStats.PyramidRegionsBuilt += !bHasPrevious;
    BuildStats.CacheBytes += Offset;
    return true;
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
    else
    {
        const bool bUpgrade = Region.NeedsUpgrade();
        if (!Prepare(Region, {}) && bUpgrade)
        {
            Error = FString::Printf(TEXT("Voxel pyramid upgrade deferred in region %d,%d."), Region.Coordinate.X, Region.Coordinate.Y);
            return false;
        }
    }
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
                    const bool bLoaded = Region.File && !Region.NeedsUpgrade() && Region.Disk.HasColumn(Index);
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
    uint8 PreviousColumns[RegionColumnCount]{};
    if (bStreaming && Region.File) FMemory::Memcpy(PreviousColumns, Region.Disk.Columns, sizeof(PreviousColumns));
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
        if (bStreaming) bCoverageChanged |= ((PreviousColumns[Index] ^ Region.Disk.Columns[Index]) & EmptyProtochunk) != 0;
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
        const bool bCurrentCache = Region.File && !Region.NeedsUpgrade() && !Region.bStale && !Region.bRebuildStreamingCache
            && !Region.NeedsMaterialRevalidation()
            && (Region.bPrepared || Region.Header == Region.PreviousHeader);
        bStaleBootstrap = bRetainBootstrapSnapshot && Region.File && !Region.NeedsUpgrade() && !Region.bRebuildStreamingCache
            && Region.Header.Status == EChunkStatus::Loaded
            && !bCurrentCache;
        if (Region.Header.Status != EChunkStatus::Missing && !bCurrentCache && !bStaleBootstrap)
            return EPyramidBrickLookup::NeedsBake;
    }

    const FIntVector At(Key.Coordinate.X & (Edge - 1), Key.Coordinate.Y, Key.Coordinate.Z & (Edge - 1));
    const int32 EntryIndex = Region.Index(Key.Lod, At);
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
        Entry = StreamEntry(Region.Entries[EntryIndex]);
    }
    if (bStreaming) Region.ObserveBrick(EntryIndex, Region.Header.Status == EChunkStatus::Missing);
    Stamp = FXxHash64::HashBuffer(&Entry, sizeof(Entry)).Hash;
    bGeometry = Entry.HasGeometry != 0;
    bOpaque = Entry.AllOpaque != 0;
    return EPyramidBrickLookup::Ready;
}

void FVoxelPyramidStore::TakeStreamBrickChanges(TArray<FTileKey>& Out)
{
    for (const auto& Pair : Regions)
        if (!Pair.Value->ChangedBricks.IsEmpty()) Pair.Value->TakeBrickChanges(Out);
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
    if (!Region.File || Region.NeedsUpgrade() || Region.bStale || Region.bRebuildStreamingCache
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
        if (Region.Header.Status == EChunkStatus::Missing || (Region.File && !Region.NeedsUpgrade()
            && !Region.bStale && !Region.bRebuildStreamingCache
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

bool FVoxelPyramidStore::HasKnownEmptyColumn(FIntPoint Chunk) const
{
    // A header-only cold scan cannot infer this from a missing brick, and must
    // never use stale cache data to erase a column saved since the last bake.
    const auto* Found = Regions.Find(FIntPoint(DivFloor(Chunk.X, RegionEdge), DivFloor(Chunk.Y, RegionEdge)));
    if (!Found) return false;
    const FRegion& Region = **Found;
    const int32 Index = FColumnRegionHeader::Index(Chunk);
    return Region.File && !Region.NeedsUpgrade() && !Region.bStale && !Region.bRebuildStreamingCache
        && (Region.Disk.Columns[Index] & EmptyProtochunk) && Region.Header.Status == EChunkStatus::Loaded
        && Region.Header.SameColumn(Region.PreviousHeader, Index);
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
                    else if (Region.File && !Region.NeedsUpgrade() && !Region.Changed[Index]
                        && Region.Header.SameColumn(Region.PreviousHeader, Index)) ++Cached;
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
                && (Region.NeedsUpgrade() || Region.NeedsMaterialRevalidation()
                    || FMemory::Memcmp(Region.Header.Bytes, Region.Disk.AnvilHeader, RegionHeaderBytes) != 0))
            {
                if (!Prepare(Region, {})) return false;
            }
            if (Status != EChunkStatus::Missing && (Status != EChunkStatus::Loaded || !Region.File || Region.NeedsUpgrade()
                || Region.bStale || Region.NeedsMaterialRevalidation()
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
