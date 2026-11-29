#pragma once

#include "AnvilMaterials.h"
#include "AnvilRead.h"

namespace MinecraftAnvil
{
inline constexpr int32 SectionVoxels = ChunkWidth * ChunkWidth * ChunkWidth;
inline constexpr int32 ChunkVoxels = ChunkWidth * ChunkWidth * WorldHeight;
inline constexpr int32 SectionsPerChunk = WorldHeight / ChunkWidth;
inline constexpr uint16 PaletteIndexMask = SectionVoxels - 1;
inline constexpr uint16 BlockPresent = 1 << 14;
inline constexpr uint16 BlockOccludes = 1 << 15;

struct FDecodedSection
{
    TArray<FBlockMaterial, TInlineAllocator<16>> BlockPalette;
    TArray<FBiomeColors, TInlineAllocator<4>> BiomePalette;
    uint8 BiomeIndices[64];
    uint8 Light[SectionVoxels / 2];
    bool bHasBlocks = false;
    bool bHasSkyLight = false;

    uint8 SkyLight(int32 Index) const
    {
        return bHasSkyLight ? (Light[Index / 2] >> ((Index & 1) * 4)) & 15 : 0;
    }
};

struct FDecodedChunk
{
    EChunkStatus Status = EChunkStatus::Missing;
    int32 DataVersion = 0;
    TStaticArray<FDecodedSection, SectionsPerChunk> Sections;
    uint16 Blocks[ChunkVoxels];
};

class FChunkDecoder
{
public:
    explicit FChunkDecoder(FMaterialTable& InMaterials) : Materials(InMaterials) {}
    bool Decode(FBytes Nbt, FIntPoint ExpectedChunk, FDecodedChunk& Chunk);

private:
    class FReader;
    bool ReadChunkTags(FReader& Reader, FIntPoint ExpectedChunk, FDecodedChunk& Chunk, bool bLegacy);
    bool ReadSection(FReader& Reader, FDecodedChunk& Chunk, TBitArray<TInlineAllocator<8>>& Seen, bool bLegacy);
    void ApplyLegacyBiomes(FBytes Data, FDecodedChunk& Chunk);
    bool ReadBlock(FReader& Reader);

    FMaterialTable& Materials;
    TArray<FBlockMaterial, TInlineAllocator<16>> BlockPalette;
    TArray<FBiomeColors, TInlineAllocator<4>> BiomePalette;
    TArray<FStateProperty, TInlineAllocator<16>> Properties;
};
}
