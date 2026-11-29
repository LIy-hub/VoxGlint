#pragma once

#include "Async/Future.h"
#include "CoreMinimal.h"
#include "Hash/xxhash.h"
#include "Modules/ModuleInterface.h"
#include "Templates/Atomic.h"

namespace MinecraftVoxelClipmap
{
inline constexpr int32 TileEdge = 32;
inline constexpr int32 LevelCount = 5;
inline constexpr int32 RadiusChunks = 128;
inline constexpr int32 MaxLevelCount = 7;
inline constexpr int32 MinRadiusChunks = 32;
inline constexpr int32 MaxRadiusChunks = 512;
inline constexpr int32 RadiusStepChunks = 16;
inline constexpr int32 ChunkEdge = 16;
inline constexpr int32 MinBlockY = -64;
inline constexpr int32 MaxBlockY = 320;

inline int32 NormalizeRadius(int32 Radius)
{
    Radius = FMath::Clamp(Radius, MinRadiusChunks, MaxRadiusChunks);
    return ((Radius + RadiusStepChunks / 2) / RadiusStepChunks) * RadiusStepChunks;
}

inline constexpr int32 LayoutCandidateTileLimit = 28000;
inline constexpr int32 LayoutBufferLimitMiB = 256;
inline constexpr int64 LayoutBufferLimitBytes = int64(LayoutBufferLimitMiB) * 1024 * 1024;

struct FBuildSettings
{
    int32 Radius = RadiusChunks;
    int32 DensityPercent = 100;
    // Zero uses the original standalone progression at radii above 128.
    int32 MaxVoxelSize = 0;
    int32 ParseWorkers = 1;
    bool bQueueWhenBusy = false;
    bool bLimitLayoutMemory = false;

    bool SameGeometry(const FBuildSettings& Other) const
    {
        return Radius == Other.Radius && DensityPercent == Other.DensityPercent && MaxVoxelSize == Other.MaxVoxelSize
            && bLimitLayoutMemory == Other.bLimitLayoutMemory;
    }

    bool ShouldThrottleLoading() const
    {
        return bLimitLayoutMemory && Radius >= 224 && (DensityPercent > 100 || MaxVoxelSize < 16);
    }

    bool ReduceDetail()
    {
        if (MaxVoxelSize > 0 && MaxVoxelSize < 16)
        {
            MaxVoxelSize *= 2;
            return true;
        }
        if (DensityPercent > 50)
        {
            DensityPercent = DensityPercent > 100 ? 100 : 50;
            return true;
        }
        if (Radius > MinRadiusChunks)
        {
            Radius = FMath::Min(Radius - RadiusStepChunks, NormalizeRadius(Radius * 3 / 4));
            return true;
        }
        return false;
    }
};

enum class EChannel : uint8 { Solid, Water };

struct FSourceVoxel
{
    FIntVector Position = FIntVector::ZeroValue;
    FLinearColor LinearRGBA = FLinearColor::White;
    float Roughness = 1.0f;
    float Emissive = 0.0f;
    uint8 SkyLight = 0;
    EChannel Channel = EChannel::Solid;
    bool bOpaque = true;
};

struct FSourceBox
{
    FIntVector Min;
    FIntVector Max; // Exclusive. Coordinates use Minecraft axes, with Y up.
};

struct FSourceStats
{
    int32 ParsedChunks = 0;
    int32 CachedChunks = 0;
    int32 MissingChunks = 0;
    int32 SkippedChunks = 0;
    int32 CacheWriteFailures = 0;
    int64 CacheBytes = 0;
    double ParseMs = 0;
};

class IVoxelSource
{
public:
    virtual ~IVoxelSource() = default;
    virtual void SetParseWorkers(int32 NumWorkers) {}
    virtual bool BeginBuild(TFunction<bool()> IsCancelled, FString& Error) { return true; }
    virtual FSourceStats EndBuild() { return {}; }
    virtual bool NeedsFullResolutionJoin() const { return false; }
    virtual bool UsesSaveWaterSurfaces() const { return false; }
    virtual bool UsesOverworldPresentation() const { return true; }

    // Called serially on the mesh worker. Emit each occupied block once, at original 1-block
    // resolution, and omit air. A false emit result stops the read. Use a consistent input snapshot.
    virtual bool Visit(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit, FString& Error) = 0;

    // A source with chunk availability can also report loaded chunks, including those with no visible voxels.
    virtual bool VisitWithCoverage(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit,
        TFunctionRef<void(FIntPoint)> MarkLoaded, FString& Error)
    {
        return Visit(Box, Emit, Error);
    }
};

struct FTileKey
{
    FIntVector Coordinate = FIntVector::ZeroValue;
    uint8 Lod = 0;
    bool operator==(const FTileKey&) const = default;

    friend uint32 GetTypeHash(const FTileKey& Key)
    {
        return HashCombine(GetTypeHash(Key.Coordinate), Key.Lod);
    }

    int32 GetVoxelSize() const { return 1 << Lod; }
};

enum class EFace : uint8 { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ };

// Vertex word 0: XYZ 0..32 (6 bits each), EFace (3), AO brightness (2), SkyLight (4),
// then half-cell bits for X/Y/Z (3), a skirt flag (1), and a saved water elevation flag (1).
// Vertex word 1: Linear RGB8 (24), roughness UNORM5 (5), then water, opaque, emissive (1 each).
inline constexpr uint32 VertexSkirt = 1u << 30;
inline constexpr uint32 VertexSaveWater = 1u << 31;
inline constexpr uint32 MaterialWater = 1u << 29;
inline constexpr uint32 MaterialOpaque = 1u << 30;
inline constexpr uint32 MaterialEmissive = 1u << 31;

inline FIntVector DecodePositionInHalfVoxels(uint32 Word)
{
    return FIntVector(((Word & 63) << 1) | ((Word >> 27) & 1),
        (((Word >> 6) & 63) << 1) | ((Word >> 28) & 1),
        (((Word >> 12) & 63) << 1) | ((Word >> 29) & 1));
}

struct FMeshBuffers
{
    TArray<uint32> VertexWords; // Two words per vertex.
    TArray<uint32> Indices; // Indices count vertices, with outward triangle winding in Minecraft XYZ.
    int32 SurfaceIndexCount = 0; // The optional skirt draw range follows the surface indices.

    int64 GetBufferBytes() const { return sizeof(uint32) * (int64(VertexWords.Num()) + Indices.Num()); }
    uint32 GetGpuIndexStride() const
    {
        return VertexWords.Num() / 2 <= int32(MAX_uint16) + 1 ? sizeof(uint16) : sizeof(uint32);
    }
    int64 GetUploadBytes() const
    {
        return sizeof(uint32) * int64(VertexWords.Num()) + GetGpuIndexStride() * int64(Indices.Num());
    }
};

struct FTileMesh
{
    FTileKey Key;
    FIntVector Origin;
    FMeshBuffers Solid;
    FMeshBuffers Water;
    FBox3f LocalBounds{ForceInit}; // Voxel units in UE axes. The component supplies scale and world translation.
    FXxHash128 MeshHash; // Includes both channels and the stitched boundaries.
};

struct FBuildStats
{
    int32 TileCount = 0;
    int32 NonEmptyTiles = 0;
    int64 SourceVoxels = 0;
    int64 MixedCells = 0;
    int64 Vertices = 0;
    int64 Triangles = 0;
    int64 UnmergedSurfaceTriangles = 0;
    int64 SkirtTriangles = 0;
    int64 BufferBytes = 0;
    int64 AllocatedMeshBytes = 0;
    double WorkerMs = 0.0;
    FSourceStats Source;
};

struct FBuildResult
{
    TArray<FTileMesh> Tiles;
    TArray<uint8> SaveEdgeDistance; // Optional normalized distance, in Z-major order from the requested minimum chunk.
    int32 SaveEdgeInnerChunks = 0; // Bilinear samples inside this distance are guaranteed to be fully covered.
    FBuildStats Stats;
    FBuildSettings Settings;
    int32 OuterLod = LevelCount - 1;
    bool bMemoryBudgetExceeded = false;
    FString Error;
};
}

class MINECRAFTVOXELCLIPMAP_API IMinecraftVoxelClipmapModule : public IModuleInterface
{
public:
    static IMinecraftVoxelClipmapModule& Get();

    // Submit from the GameThread. By default a concurrent request returns a ready error.
    // Live streaming can queue after an obsolete request has been cancelled.
    // A caller can set Cancellation to stop an obsolete build at its next cancellation check.
    virtual TFuture<MinecraftVoxelClipmap::FBuildResult> BuildAsync(FIntPoint CenterChunk,
        TSharedRef<MinecraftVoxelClipmap::IVoxelSource, ESPMode::ThreadSafe> Source,
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation = nullptr,
        MinecraftVoxelClipmap::FBuildSettings Settings = {}) = 0;

    TFuture<MinecraftVoxelClipmap::FBuildResult> BuildAsync(FIntPoint CenterChunk,
        TSharedRef<MinecraftVoxelClipmap::IVoxelSource, ESPMode::ThreadSafe> Source,
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation, int32 Radius)
    {
        MinecraftVoxelClipmap::FBuildSettings Settings;
        Settings.Radius = Radius;
        return BuildAsync(CenterChunk, MoveTemp(Source), MoveTemp(Cancellation), Settings);
    }
};
