#include "AnvilSurface.h"

#include "HAL/PlatformProcess.h"

namespace MinecraftAnvil
{
namespace
{
constexpr int32 Slice = ChunkWidth * ChunkWidth;

uint16 QuantizeBiomeTint(const FLinearColor& Tint)
{
    const auto Channel = [](float V) -> uint16
    {
        return uint16(FMath::Clamp(FMath::RoundToInt(15.0f * FMath::Sqrt(FMath::Clamp(V, 0.0f, 1.0f))), 0, 15));
    };
    return Channel(Tint.R) | (Channel(Tint.G) << 4) | (Channel(Tint.B) << 8);
}

FSurfaceVoxel MakeSample(const FDecodedSection& Section, int32 LocalIndex, int32 SectionIndex,
    uint16 Block, const FBiomeColors& DefaultColors, int32 Light = -1, FColumnVisualInfo* OutVisual = nullptr,
    uint8 BlockLight = 0)
{
    const FBlockMaterial& Material = Section.BlockPalette[Block & PaletteIndexMask];
    FLinearColor Color = Material.LinearRGBA;
    uint16 PackedTint = OutVisual && Material.TextureTint != FLinearColor::White
        ? QuantizeBiomeTint(Material.TextureTint) : 0x0FFF;
    if (Material.Tint != ETint::None)
    {
        const int32 X = LocalIndex % ChunkWidth;
        const int32 Z = (LocalIndex / ChunkWidth) % ChunkWidth;
        const int32 Y = LocalIndex / Slice;
        const int32 BiomeIndex = (Y / 4) * 16 + (Z / 4) * 4 + X / 4;
        const FBiomeColors& Colors = Section.BiomePalette.IsEmpty() ? DefaultColors
            : Section.BiomePalette[Section.BiomeIndices[BiomeIndex]];
        const FLinearColor Tint = [&]() -> FLinearColor
        {
            switch (Material.Tint)
            {
                case ETint::Grass: return Colors.Grass;
                case ETint::Foliage: return Colors.Foliage;
                case ETint::Spruce: return FLinearColor::FromSRGBColor(FColor(0x61, 0x99, 0x61, 255));
                case ETint::Birch: return FLinearColor::FromSRGBColor(FColor(0x80, 0xa7, 0x55, 255));
                case ETint::LilyPad: return FLinearColor::FromSRGBColor(FColor(0x20, 0x80, 0x30, 255));
                default: return Colors.Water;
            }
        }();
        Color.R *= Tint.R;
        Color.G *= Tint.G;
        Color.B *= Tint.B;
        if (OutVisual) PackedTint = QuantizeBiomeTint(Tint);
    }
    if (OutVisual)
    {
        OutVisual->VisualIndex = Material.VisualIndex;
        OutVisual->BiomeTintRGB444 = PackedTint;
    }

    const FColor Packed = Color.ToFColor(false);
    const bool bVegetation = Material.bVegetation || Material.Tint == ETint::Grass || Material.Tint == ETint::Foliage
        || Material.Tint == ETint::Spruce || Material.Tint == ETint::Birch || Material.Tint == ETint::LilyPad;
    // v3 pages have spare flag bits. Existing pages remain readable.
    const uint8 Flags = FSurfaceVoxel::TintClassificationPresent | (bVegetation ? FSurfaceVoxel::Vegetation : 0)
        | (Material.bIsWater ? FSurfaceVoxel::Water : 0) | (Material.bIsOpaque ? FSurfaceVoxel::Opaque : 0);
    return {uint32(SectionIndex * SectionVoxels + LocalIndex), Packed.R, Packed.G, Packed.B, Packed.A,
        uint8(FMath::RoundToInt(Material.Roughness * 255)), uint8(FMath::RoundToInt(Material.Emissive * 255)),
        Light < 0 ? Section.SkyLight(LocalIndex) : uint8(Light), BlockLight, Flags};
}
}

void FindClipmapHeights(const FDecodedChunk& Chunk, FClipmapHeights& Heights)
{
    Heights.TopY = -1;
    for (int32 Section = SectionsPerChunk - 1; Section >= 0; --Section)
    {
        if (Chunk.Sections[Section].bHasBlocks)
        {
            Heights.TopY = (Section + 1) * ChunkWidth - 1;
            break;
        }
    }
    for (int32 Column = 0; Column < Slice; ++Column)
    {
        int32 Y = Heights.TopY;
        while (Y >= 0 && !(Chunk.Blocks[Y * Slice + Column] & BlockOccludes)) { --Y; }
        Heights.Opaque[Column] = int16(Y);
    }
}

void ExtractClipmapSurface(const FDecodedChunk& Chunk, const FClipmapHeights& Heights,
    const FClipmapHeights* West, const FClipmapHeights* East, const FClipmapHeights* North,
    const FClipmapHeights* South, bool bHasSky, FChunkTile& Tile, TArray<FSurfaceVoxel>& Samples)
{
    Tile.Status = Chunk.Status;
    Tile.SampleOffset = Samples.Num();
    if (Chunk.Status != EChunkStatus::Loaded) { return; }

    const FBiomeColors DefaultColors = FMaterialTable::DefaultBiome();
    for (int32 Z = 0; Z < ChunkWidth; ++Z)
    {
        for (int32 X = 0; X < ChunkWidth; ++X)
        {
            const int32 Column = Z * ChunkWidth + X;
            const int32 Top = Heights.Opaque[Column];
            const int32 NeighborMin = FMath::Min(
                FMath::Min(X ? Heights.Opaque[Column - 1] : West ? West->Opaque[Column + ChunkWidth - 1] : Top,
                    X + 1 < ChunkWidth ? Heights.Opaque[Column + 1] : East ? East->Opaque[Column - ChunkWidth + 1] : Top),
                FMath::Min(Z ? Heights.Opaque[Column - ChunkWidth] : North ? North->Opaque[Column + Slice - ChunkWidth] : Top,
                    Z + 1 < ChunkWidth ? Heights.Opaque[Column + ChunkWidth] : South ? South->Opaque[Column - Slice + ChunkWidth] : Top));
            // Include exposed cliffs and a thin backing under the surface. Deep enclosed caves
            // cannot contribute to the exterior mesh and would otherwise dominate the cache.
            const int32 Bottom = FMath::Max(0, FMath::Min(Top, NeighborMin) - 2);
            for (int32 Y = Heights.TopY; Y >= Bottom; --Y)
            {
                const uint16 Block = Chunk.Blocks[Y * Slice + Column];
                if (!(Block & BlockPresent)) { continue; }
                const int32 SectionIndex = Y / ChunkWidth;
                const FDecodedSection& Section = Chunk.Sections[SectionIndex];
                if (Section.BlockPalette[Block & PaletteIndexMask].bIsFineDetail) { continue; }
                const int32 LocalIndex = (Y % ChunkWidth) * Slice + Column;
                const int32 AboveY = Y + 1;
                const int32 AboveLight = AboveY < WorldHeight
                    ? Chunk.Sections[AboveY / ChunkWidth].SkyLight((AboveY % ChunkWidth) * Slice + Column) : 15;
                // Opaque blocks store sky light in the adjacent air. A missing light field still
                // gets daylight at the top of a column and along exposed cliffs.
                const int32 Baseline = !bHasSky ? 12 : Y >= Top ? 14 : Y >= NeighborMin ? 12 : 9;
                // The surface-only reader has no air records. Sample exposed neighbors inside
                // the column, including adjacent vertical sections. The pyramid uses all six faces.
                uint8 BlockLight = Block & BlockOccludes ? 0 : Section.BlockLight(LocalIndex);
                const auto SampleLight = [&](int32 At)
                {
                    if (uint32(At) < uint32(Chunk.Blocks.Num()) && !(Chunk.Blocks[At] & BlockOccludes))
                        BlockLight = FMath::Max(BlockLight, Chunk.Sections[At / SectionVoxels].BlockLight(At % SectionVoxels));
                };
                const int32 At = Y * Slice + Column;
                SampleLight(At + Slice);
                SampleLight(At - Slice);
                if (X > 0) SampleLight(At - 1);
                if (X + 1 < ChunkWidth) SampleLight(At + 1);
                if (Z > 0) SampleLight(At - ChunkWidth);
                if (Z + 1 < ChunkWidth) SampleLight(At + ChunkWidth);
                Samples.Add(MakeSample(Section, LocalIndex, SectionIndex, Block, DefaultColors,
                    FMath::Max3(Baseline, AboveLight, int32(Section.SkyLight(LocalIndex))), nullptr, BlockLight));
            }
        }
    }
    Tile.SampleCount = Samples.Num() - Tile.SampleOffset;
    Tile.NonAirVoxels = Tile.SurfaceVoxels = Tile.SampleCount;
}

void ExtractSurface(const FDecodedChunk& Chunk, const FDecodedChunk& West, const FDecodedChunk& East,
    const FDecodedChunk& North, const FDecodedChunk& South, FChunkTile& Tile, TArray<FSurfaceVoxel>& Samples, int32 Stride)
{
    Tile.Status = Chunk.Status;
    Tile.SampleOffset = Samples.Num();
    if (Chunk.Status != EChunkStatus::Loaded) { return; }

    // A missing or unreadable horizontal neighbor is unknown and cannot prove exposure.
    const uint16* WestBlocks = West.Status == EChunkStatus::Loaded ? West.Blocks.GetData() : nullptr;
    const uint16* EastBlocks = East.Status == EChunkStatus::Loaded ? East.Blocks.GetData() : nullptr;
    const uint16* NorthBlocks = North.Status == EChunkStatus::Loaded ? North.Blocks.GetData() : nullptr;
    const uint16* SouthBlocks = South.Status == EChunkStatus::Loaded ? South.Blocks.GetData() : nullptr;
    const uint16* Blocks = Chunk.Blocks.GetData();
    const FBiomeColors DefaultColors = FMaterialTable::DefaultBiome();

    for (int32 SectionIndex = 0; SectionIndex < SectionsPerChunk; ++SectionIndex)
    {
        const FDecodedSection& Section = Chunk.Sections[SectionIndex];
        if (!Section.bHasBlocks) { continue; }
        const int32 SectionStart = SectionIndex * SectionVoxels;
        for (int32 BaseY = 0; BaseY < ChunkWidth; BaseY += Stride)
        {
            for (int32 BaseZ = 0; BaseZ < ChunkWidth; BaseZ += Stride)
            {
                for (int32 BaseX = 0; BaseX < ChunkWidth; BaseX += Stride)
                {
                    int32 Representative = INDEX_NONE;
                    for (int32 Y = BaseY + Stride - 1; Y >= BaseY; --Y)
                    {
                        for (int32 Z = BaseZ; Z < BaseZ + Stride; ++Z)
                        {
                            for (int32 X = BaseX; X < BaseX + Stride; ++X)
                            {
                                const int32 LocalIndex = Y * Slice + Z * ChunkWidth + X;
                                const int32 Index = SectionStart + LocalIndex;
                                if (!(Blocks[Index] & BlockPresent)) { continue; }
                                ++Tile.NonAirVoxels;

                                if (Section.SkyLight(LocalIndex) || Index >= ChunkVoxels - Slice ||
                                    !(Blocks[Index + Slice] & BlockOccludes) ||
                                    (Index >= Slice && !(Blocks[Index - Slice] & BlockOccludes)) ||
                                    (X ? !(Blocks[Index - 1] & BlockOccludes)
                                       : WestBlocks && !(WestBlocks[Index + ChunkWidth - 1] & BlockOccludes)) ||
                                    (X < ChunkWidth - 1 ? !(Blocks[Index + 1] & BlockOccludes)
                                                       : EastBlocks && !(EastBlocks[Index - ChunkWidth + 1] & BlockOccludes)) ||
                                    (Z ? !(Blocks[Index - ChunkWidth] & BlockOccludes)
                                       : NorthBlocks && !(NorthBlocks[Index + Slice - ChunkWidth] & BlockOccludes)) ||
                                    (Z < ChunkWidth - 1 ? !(Blocks[Index + ChunkWidth] & BlockOccludes)
                                                       : SouthBlocks && !(SouthBlocks[Index - Slice + ChunkWidth] & BlockOccludes)))
                                {
                                    ++Tile.SurfaceVoxels;
                                    if (Representative == INDEX_NONE) { Representative = LocalIndex; }
                                }
                            }
                        }
                    }
                    if (Representative != INDEX_NONE)
                    {
                        Samples.Add(MakeSample(Section, Representative, SectionIndex,
                            Blocks[SectionStart + Representative], DefaultColors));
                    }
                }
            }
        }
    }
    Tile.SampleCount = Samples.Num() - Tile.SampleOffset;
}

namespace
{
void ExtractPyramidColumn(const FDecodedChunk& Chunk, TArray<FSurfaceVoxel>& Voxels,
    TArray<FColumnVisualInfo>* Visuals)
{
    const int32 WorldVoxels = Chunk.Blocks.Num();
    const FBiomeColors Colors = FMaterialTable::DefaultBiome();
    // The material, its visual ID and the quantized tint only depend on the two
    // palette entries. Keep one recent biome per block, not a 4096 x 64 table.
    struct FPaletteSample
    {
        FSurfaceVoxel Voxel;
        FColumnVisualInfo Visual;
        int32 Biome = INDEX_NONE;
    };
    TArray<FPaletteSample, TInlineAllocator<32>> Palette;
    for (int32 SectionIndex = Chunk.Sections.Num() - 1; SectionIndex >= 0; --SectionIndex)
    {
        const FDecodedSection& Section = Chunk.Sections[SectionIndex];
        if (!Section.bHasBlocks) continue;
        Palette.Reset();
        Palette.SetNum(Section.BlockPalette.Num());
        const int32 Start = SectionIndex * SectionVoxels;
        for (int32 Local = SectionVoxels - 1; Local >= 0; --Local)
        {
            const int32 Index = Start + Local;
            const uint16 Block = Chunk.Blocks[Index];
            if (!(Block & BlockPresent) || Section.BlockPalette[Block & PaletteIndexMask].bIsFineDetail) continue;
            const int32 X = Local & 15, Z = (Local >> 4) & 15;
            const auto Occludes = [&Chunk, WorldVoxels](int32 At)
            {
                return At >= 0 && At < WorldVoxels && (Chunk.Blocks[At] & BlockOccludes);
            };
            const bool bAboveOpen = !Occludes(Index + Slice);
            const bool bSolidSurface = !(Block & BlockOccludes) || bAboveOpen || !Occludes(Index - Slice)
                || (X > 0 && !Occludes(Index - 1)) || (X < 15 && !Occludes(Index + 1))
                || (Z > 0 && !Occludes(Index - ChunkWidth)) || (Z < 15 && !Occludes(Index + ChunkWidth));
            const bool bSurface = Block & BlockWater ? Index + Slice >= WorldVoxels
                || !(Chunk.Blocks[Index + Slice] & (BlockWater | BlockOccludes)) : bSolidSurface;
            const int32 Slot = Block & PaletteIndexMask;
            FPaletteSample& Entry = Palette[Slot];
            const int32 Biome = Section.BlockPalette[Slot].Tint != ETint::None && !Section.BiomePalette.IsEmpty()
                ? Section.BiomeIndices[(Local >> 10) * 16 + (Z >> 2) * 4 + (X >> 2)] : 0;
            if (Entry.Biome != Biome)
            {
                Entry.Biome = Biome;
                Entry.Voxel = MakeSample(Section, Local, SectionIndex, Block, Colors, -1, Visuals ? &Entry.Visual : nullptr);
            }
            FSurfaceVoxel& Sample = Voxels.Add_GetRef(Entry.Voxel);
            Sample.LocalIndex = uint32(Index);
            Sample.SkyLight = Section.SkyLight(Local);
            if (bSurface) Sample.Flags |= FSurfaceVoxel::Surface;
            if (Block & BlockLeaves) Sample.Flags |= FSurfaceVoxel::Leaves;
            if (Visuals) Visuals->Add(Entry.Visual);
        }
    }
}

class FColumnRegionReader final : public IColumnRegionReader
{
public:
    FColumnRegionReader(const FString& InDirectory, FIntPoint InCoordinate, int32 InMinY, int32 InHeight, bool bInHasSky,
        TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> DynamicMaterials)
        : Directory(InDirectory), Coordinate(InCoordinate), Decoder(Materials), MinY(InMinY), Height(InHeight), bHasSky(bInHasSky)
    {
        Materials.Dynamic = MoveTemp(DynamicMaterials);
        for (int32 Attempt = 0; Attempt < 3; ++Attempt)
        {
            Region = MakeUnique<FRegionFile>();
            Region->Open(Directory, Coordinate);
            Header = Region->GetHeader();
            if (Header.Status != EChunkStatus::Skipped) break;
            if (Attempt < 2) FPlatformProcess::SleepNoStats(0.004f * (Attempt + 1));
        }
    }

    const FColumnRegionHeader& GetHeader() const override { return Header; }
    bool LastColumnUsesDynamicMaterials() const override { return Materials.bUsedDynamic; }
    bool LastColumnIsEmptyProtochunk() const override
    {
        if (!Chunk || !Chunk->bBeforeTerrain) return false;
        for (const FDecodedSection& Section : Chunk->Sections)
            if (Section.bHasBlocks) return false;
        return true;
    }

    void PrefetchForBulkRead() override
    {
        if (Region) Region->BufferFullFile();
    }

    bool RefreshBufferedColumns(TBitArray<>& Changed) override
    {
        auto Next = MakeUnique<FRegionFile>();
        Next->Open(Directory, Coordinate);
        if (!Region->CompareBufferedColumns(*Next, Changed)) return false;
        Region = MoveTemp(Next);
        Header = Region->GetHeader();
        return true;
    }

    EChunkStatus ReadColumn(FIntPoint At, TArray<FSurfaceVoxel>& Voxels, int32& Decompressions,
        FColumnSkyLight* Sky, TArray<FColumnVisualInfo>* Visuals, FColumnBlockLight* Block) override
    {
        check(FRegionFile::RegionOf(At) == Coordinate);
        Voxels.Reset();
        if (Visuals) Visuals->Reset();
        if (Sky) Sky->ValidSections = 0;
        if (Block) Block->LitSections = 0;
        if (!Chunk) Chunk = MakeUnique<FDecodedChunk>(MinY, Height);
        for (int32 Attempt = 0; Attempt < 3; ++Attempt)
        {
            FBytes Nbt;
            External.Reset();
            const EChunkStatus Status = Region->ReadChunk(Directory, At, Compressed, Inflater, Nbt, External, &Decompressions);
            if (Status == EChunkStatus::Missing) return Status;
            if (Status == EChunkStatus::Loaded && Decoder.Decode(Nbt, At, *Chunk))
            {
                ExtractPyramidColumn(*Chunk, Voxels, Visuals);
                if (Block)
                {
                    for (int32 Index = 0; Index < Chunk->Sections.Num(); ++Index)
                    {
                        const auto& Nibbles = Chunk->Sections[Index].BlockLightNibbles;
                        Block->Sections[Index] = Nibbles;
                        if (!Nibbles.IsEmpty()) Block->LitSections |= uint64(1) << Index;
                    }
                }
                if (Sky && bHasSky)
                {
                    Sky->Nibbles.SetNumUninitialized(Chunk->Blocks.Num() / 2, EAllowShrinking::No);
                    for (int32 Index = 0; Index < Chunk->Sections.Num(); ++Index)
                    {
                        const FDecodedSection& Section = Chunk->Sections[Index];
                        if (!Section.bHasSkyLight) continue;
                        Sky->ValidSections |= uint64(1) << Index;
                        FMemory::Memcpy(Sky->Nibbles.GetData() + Index * SectionVoxels / 2,
                            Section.Light, SectionVoxels / 2);
                    }
                }
                return EChunkStatus::Loaded;
            }
            if (Attempt < 2) FPlatformProcess::SleepNoStats(0.004f * (Attempt + 1));
        }
        return EChunkStatus::Skipped;
    }

    bool IsCurrent() const override
    {
        FRegionFile Current;
        Current.Open(Directory, Coordinate);
        return Current.Stamp == Region->Stamp;
    }

private:
    FString Directory;
    FIntPoint Coordinate;
    FColumnRegionHeader Header;
    TUniquePtr<FRegionFile> Region;
    FMaterialTable Materials;
    TUniquePtr<FDecodedChunk> Chunk;
    FChunkDecoder Decoder;
    FChunkInflater Inflater;
    TArray<uint8> Compressed;
    TArray<FExternalStamp> External;
    int32 MinY, Height;
    bool bHasSky;
};
}

FColumnRegionHeader ReadColumnRegionHeader(const FString& RegionDirectory, FIntPoint Coordinate)
{
    FColumnRegionHeader Header;
    for (int32 Attempt = 0; Attempt < 3; ++Attempt)
    {
        FRegionFile Region;
        Region.Open(RegionDirectory, Coordinate);
        Header = Region.GetHeader();
        if (Header.Status != EChunkStatus::Skipped) break;
        if (Attempt < 2) FPlatformProcess::SleepNoStats(0.004f * (Attempt + 1));
    }
    return Header;
}

TUniquePtr<IColumnRegionReader> OpenColumnRegionReader(const FString& RegionDirectory,
    FIntPoint Region, int32 DimensionMinY, int32 DimensionHeight, bool bHasSky,
    TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> DynamicMaterials)
{
    check(DimensionHeight > 0 && DimensionHeight <= 1024 && DimensionHeight % ChunkWidth == 0 && DimensionMinY % ChunkWidth == 0);
    return MakeUnique<FColumnRegionReader>(RegionDirectory, Region, DimensionMinY, DimensionHeight, bHasSky,
        MoveTemp(DynamicMaterials));
}
}
