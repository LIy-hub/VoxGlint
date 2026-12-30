#pragma once

#include "Async/Future.h"
#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

namespace MinecraftAnvil
{
class FDynamicMaterialRegistry;
inline constexpr int32 ChunkWidth = 16;
inline constexpr int32 MinY = -64;
inline constexpr int32 WorldHeight = 384;
inline constexpr int32 WindowWidth = 32;
inline constexpr int32 SampleStride = 2;

enum class EChunkStatus : uint8
{
    Missing,
    Loaded,
    Skipped
};

struct FSurfaceVoxel
{
    enum : uint8 { Water = 1, Opaque = 2, Vegetation = 4, TintClassificationPresent = 8, Surface = 16, Leaves = 32 };

    // (Y - MinY) * 256 + Z * 16 + X, in Minecraft axes.
    uint32 LocalIndex = 0;
    uint8 Red = 0;
    uint8 Green = 0;
    uint8 Blue = 0;
    uint8 Alpha = 0;
    uint8 Roughness = 0;
    uint8 Emissive = 0;
    uint8 SkyLight : 4 = 0;
    uint8 BlockLight : 4 = 0;
    uint8 Flags = 0;

    FIntVector GetPosition() const
    {
        return FIntVector(LocalIndex % ChunkWidth, MinY + int32(LocalIndex / (ChunkWidth * ChunkWidth)),
            (LocalIndex / ChunkWidth) % ChunkWidth);
    }

    FLinearColor GetLinearRGBA() const
    {
        constexpr float ByteToUnit = 1.0f / 255.0f;
        return FLinearColor(Red * ByteToUnit, Green * ByteToUnit, Blue * ByteToUnit, Alpha * ByteToUnit);
    }
};
static_assert(sizeof(FSurfaceVoxel) == 12);

struct FChunkTile
{
    FIntPoint Chunk = FIntPoint::ZeroValue;
    EChunkStatus Status = EChunkStatus::Missing;
    int32 NonAirVoxels = 0;
    int32 SurfaceVoxels = 0;
    int32 SampleOffset = 0;
    int32 SampleCount = 0;
};

struct FLoadStats
{
    int32 ParsedChunks = 0;
    int32 CachedChunks = 0;
    int32 MissingChunks = 0;
    int32 SkippedChunks = 0;
    int32 CacheWriteFailures = 0;
    int64 NonAirVoxels = 0;
    int64 SurfaceVoxels = 0;
    int64 CacheBytes = 0;
    double WorkerMs = 0;
    double ParseMs = 0;
    int32 McaDecompressions = 0;

    double GetCulledPercent() const
    {
        return NonAirVoxels ? 100.0 * (NonAirVoxels - SurfaceVoxels) / NonAirVoxels : 0.0;
    }
};

struct FLoadRequest
{
    FString SaveDirectory;
    FIntPoint CenterChunk = FIntPoint::ZeroValue;
    FString CacheDirectory;       // Defaults to ProjectSavedDir()/MinecraftAnvil.
    FString MaterialOverrides;    // Optional path to a JSON override file.
};

struct FLoadResult
{
    // Z-major. Covers [CenterChunk - 16, CenterChunk + 15] on each axis.
    TArray<FChunkTile> Chunks;
    TArray<FSurfaceVoxel> Samples;
    FLoadStats Stats;
    FString Error;

    TConstArrayView<FSurfaceVoxel> GetSamples(const FChunkTile& Tile) const
    {
        return Tile.SampleCount ? MakeArrayView(Samples.GetData() + Tile.SampleOffset, Tile.SampleCount)
                                : TConstArrayView<FSurfaceVoxel>();
    }
};

struct FTileReaderRequest
{
    FString SaveDirectory;
    FString Dimension = TEXT("minecraft:overworld");
    FString CacheDirectory;
    int32 ParseWorkers = 1;
};

// The reader and its sample views belong to the calling worker thread.
class ITileReader
{
public:
    virtual ~ITileReader() = default;
    virtual void BeginRead(TFunction<bool()> IsCancelled, int32 ParseWorkers) = 0;
    virtual void EndRead() = 0;
    virtual TConstArrayView<FSurfaceVoxel> Read(FIntPoint Chunk) = 0;
    virtual const FLoadStats& GetStats() const = 0;
};

inline constexpr int32 RegionEdge = 32;
inline constexpr int32 RegionColumnCount = RegionEdge * RegionEdge;
inline constexpr int32 RegionHeaderBytes = 8192;

struct MINECRAFTANVIL_API FColumnRegionHeader
{
    EChunkStatus Status = EChunkStatus::Missing;
    uint8 Bytes[RegionHeaderBytes]{};

    static int32 Index(FIntPoint Chunk) { return (Chunk.X & 31) | ((Chunk.Y & 31) << 5); }
    bool HasColumn(int32 Index) const;
    bool SameColumn(const FColumnRegionHeader& Other, int32 Index) const;
    bool operator==(const FColumnRegionHeader& Other) const;
};

struct FColumnSkyLight
{
    TArray<uint8> Nibbles;
    uint64 ValidSections = 0;

    static constexpr int32 SectionVoxels = ChunkWidth * ChunkWidth * ChunkWidth;
    bool Has(int32 At) const { return (ValidSections & (uint64(1) << (At / SectionVoxels))) != 0; }
    uint8 At(int32 Index) const { return (Nibbles[Index / 2] >> (4 * (Index & 1))) & 15; }
};

// Borrowed from the decoded column until the next ReadColumn on this reader.
struct FColumnBlockLight
{
    TConstArrayView<uint8> Sections[64]{};
    uint64 LitSections = 0;
};

struct FColumnVisualInfo
{
    static constexpr uint16 InvalidIndex = 0xFFFF;
    uint16 VisualIndex = InvalidIndex; // 0..MaxCanonicalBlockVisuals-1 for Ring 0 textured blocks.
    uint16 BiomeTintRGB444 = 0x0FFF;   // Unpremultiplied perceptual biome tint (sqrt(linear) * 15).
};

inline constexpr int32 MaxCanonicalBlockVisuals = 512;

struct FCanonicalBlockVisualProps
{
    uint32 LinearAlbedoRGB8 = 0x808080; // R | (G<<8) | (B<<16) in linear space
    uint8 Roughness = 230;
    bool bVegetation = false;
    bool bEmissive = false;
};

MINECRAFTANVIL_API int32 FindCanonicalBlockVisualIndex(FAnsiStringView Key);
MINECRAFTANVIL_API int32 GetCanonicalBlockVisualCount();
MINECRAFTANVIL_API FAnsiStringView GetCanonicalBlockVisualKey(int32 VisualIndex);
MINECRAFTANVIL_API FCanonicalBlockVisualProps GetCanonicalBlockVisualProps(int32 VisualIndex);
MINECRAFTANVIL_API FCanonicalBlockVisualProps GetStaticCanonicalBlockVisualProps(int32 VisualIndex);

// One Anvil region snapshot per worker. Successful reads emit every represented cell, including buried solids.
class IColumnRegionReader
{
public:
    virtual ~IColumnRegionReader() = default;
    virtual const FColumnRegionHeader& GetHeader() const = 0;
    virtual void PrefetchForBulkRead() {}
    // On success the reader advances to the new snapshot. All other columns
    // were byte-identical to the immutable snapshot used for the bulk read.
    virtual bool RefreshBufferedColumns(TBitArray<>& Changed) = 0;
    virtual bool LastColumnUsesDynamicMaterials() const { return false; }
    virtual bool LastColumnIsEmptyProtochunk() const = 0;
    virtual EChunkStatus ReadColumn(FIntPoint Chunk, TArray<FSurfaceVoxel>& Voxels, int32& Decompressions,
        FColumnSkyLight* Sky = nullptr, TArray<FColumnVisualInfo>* Visuals = nullptr,
        FColumnBlockLight* Block = nullptr) = 0;
    virtual bool IsCurrent() const = 0;
};

MINECRAFTANVIL_API FColumnRegionHeader ReadColumnRegionHeader(const FString& RegionDirectory, FIntPoint Region);
MINECRAFTANVIL_API FString FindRegionDirectory(const FString& SaveDirectory, const FString& Dimension);
MINECRAFTANVIL_API TUniquePtr<IColumnRegionReader> OpenColumnRegionReader(const FString& RegionDirectory,
    FIntPoint Region, int32 DimensionMinY, int32 DimensionHeight, bool bHasSky,
    TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> DynamicMaterials = nullptr);
MINECRAFTANVIL_API bool ReplaceCacheFile(const FString& Temporary, const FString& Final);

struct FSaveView
{
    FString RegionDirectory;
    FIntPoint CenterChunk = FIntPoint::ZeroValue;
    // Minecraft block coordinates with Y up. The center column is present in the save.
    FVector Surface = FVector::ZeroVector;
    int32 ExploredChunks = 0;
    FString Error;
};

MINECRAFTANVIL_API TUniquePtr<ITileReader> OpenTileReader(const FTileReaderRequest& Request,
    TFunction<bool()> IsCancelled, FString& Error);
MINECRAFTANVIL_API FSaveView FindSaveView(const FTileReaderRequest& Request, int32 RadiusChunks);
}

class MINECRAFTANVIL_API IMinecraftAnvilModule : public IModuleInterface
{
public:
    static IMinecraftAnvilModule& Get();

    // Submit from the GameThread. Poll IsReady() before Consume(); continuations can run on the worker.
    virtual TFuture<MinecraftAnvil::FLoadResult> LoadAsync(MinecraftAnvil::FLoadRequest Request) = 0;
};
