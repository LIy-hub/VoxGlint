#include "AnvilSurface.h"

namespace MinecraftAnvil
{
namespace
{
constexpr int32 Slice = ChunkWidth * ChunkWidth;

FSurfaceVoxel MakeSample(const FDecodedSection& Section, int32 LocalIndex, int32 SectionIndex,
    uint16 Block, const FBiomeColors& DefaultColors, int32 Light = -1)
{
    const FBlockMaterial& Material = Section.BlockPalette[Block & PaletteIndexMask];
    FLinearColor Color = Material.LinearRGBA;
    if (Material.Tint != ETint::None)
    {
        const int32 X = LocalIndex % ChunkWidth;
        const int32 Z = (LocalIndex / ChunkWidth) % ChunkWidth;
        const int32 Y = LocalIndex / Slice;
        const int32 BiomeIndex = (Y / 4) * 16 + (Z / 4) * 4 + X / 4;
        const FBiomeColors& Colors = Section.BiomePalette.IsEmpty() ? DefaultColors
            : Section.BiomePalette[Section.BiomeIndices[BiomeIndex]];
        const FLinearColor& Tint = Material.Tint == ETint::Grass ? Colors.Grass
            : Material.Tint == ETint::Foliage ? Colors.Foliage : Colors.Water;
        Color.R *= Tint.R;
        Color.G *= Tint.G;
        Color.B *= Tint.B;
    }

    const FColor Packed = Color.ToFColor(false);
    const uint8 Flags = (Material.bIsWater ? FSurfaceVoxel::Water : 0) | (Material.bIsOpaque ? FSurfaceVoxel::Opaque : 0);
    return {uint32(SectionIndex * SectionVoxels + LocalIndex), Packed.R, Packed.G, Packed.B, Packed.A,
        uint8(FMath::RoundToInt(Material.Roughness * 255)), uint8(FMath::RoundToInt(Material.Emissive * 255)),
        Light < 0 ? Section.SkyLight(LocalIndex) : uint8(Light), Flags};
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
                Samples.Add(MakeSample(Section, LocalIndex, SectionIndex, Block, DefaultColors,
                    FMath::Max3(Baseline, AboveLight, int32(Section.SkyLight(LocalIndex)))));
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
    const uint16* WestBlocks = West.Status == EChunkStatus::Loaded ? West.Blocks : nullptr;
    const uint16* EastBlocks = East.Status == EChunkStatus::Loaded ? East.Blocks : nullptr;
    const uint16* NorthBlocks = North.Status == EChunkStatus::Loaded ? North.Blocks : nullptr;
    const uint16* SouthBlocks = South.Status == EChunkStatus::Loaded ? South.Blocks : nullptr;
    const uint16* Blocks = Chunk.Blocks;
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
}
