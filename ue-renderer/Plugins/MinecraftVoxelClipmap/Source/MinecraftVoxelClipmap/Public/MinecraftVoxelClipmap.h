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

enum class ELodExecutionPolicy : uint8 { GameMode = 0, StrictCaptureMode = 1 };
enum class EClipmapBackend : uint8 { Legacy = 0, PackedArena = 1 };

enum class ELodFallbackFlags : uint32
{
    None = 0,
    ClientViewMismatch = 1 << 0,
    MemoryBudgetExceeded = 1 << 1,
    TileCapExceeded = 1 << 2,
    SourceDataMissing = 1 << 3,
    WorldEpochMismatch = 1 << 4,
    PlatformUnsupported = 1 << 5,
};
ENUM_CLASS_FLAGS(ELodFallbackFlags);

struct FBuildSettings
{
    int32 Radius = RadiusChunks;
    int32 DensityPercent = 100;
    // Zero uses the original standalone progression at radii above 128.
    int32 MaxVoxelSize = 0;
    int32 MinRing0Chunks = 0;
    int32 ParseWorkers = 1;
    bool bQueueWhenBusy = false;
    bool bLimitLayoutMemory = false;
    bool bPyramidCache = true;
    ELodExecutionPolicy Policy = ELodExecutionPolicy::GameMode;
    // CPU-only callers can keep requesting legacy mesh buffers. The actor selects its renderer.
    EClipmapBackend Backend = EClipmapBackend::Legacy;
    int64 MemoryBudgetBytes = LayoutBufferLimitBytes;
    int32 CandidateTileLimit = LayoutCandidateTileLimit;

    bool SameGeometry(const FBuildSettings& Other) const
    {
        return Radius == Other.Radius && DensityPercent == Other.DensityPercent && MaxVoxelSize == Other.MaxVoxelSize
            && MinRing0Chunks == Other.MinRing0Chunks
            && bLimitLayoutMemory == Other.bLimitLayoutMemory && Policy == Other.Policy && Backend == Other.Backend
            && MemoryBudgetBytes == Other.MemoryBudgetBytes && CandidateTileLimit == Other.CandidateTileLimit
            && bPyramidCache == Other.bPyramidCache;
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

enum class EChannel : uint8 { Solid, Water, VoxyMasked, VoxyTranslucent };

struct FSourceVoxel
{
    FIntVector Position = FIntVector::ZeroValue;
    FLinearColor LinearRGBA = FLinearColor::White;
    float Roughness = 1.0f;
    float Emissive = 0.0f;
    uint8 SkyLight = 0;
    EChannel Channel = EChannel::Solid;
    bool bOpaque = true;
    bool bVegetation = false;
    uint8 BlockLight = 0; // Receiver light when the source only emits surface voxels.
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
    int32 McaDecompressions = 0;
    int32 PyramidRegions = 0;
    int32 PyramidRegionsBuilt = 0;
    int32 PyramidRegionsPatched = 0;
    int32 PyramidBricksRead = 0;
    int32 PyramidBricksBaked = 0;
    int32 DeferredColumns = 0;
    double HeaderMs = 0;
    double PyramidReadMs = 0;
    double PyramidWriteMs = 0;
    double MipMs = 0;
    int32 StreamingRegionBackoffs = 0, StreamingRegionRetries = 0;
    int32 PyramidColdRegionReaders = 0;
    int64 PyramidRegionScratchPeak = 0;
    bool operator==(const FSourceStats&) const = default;
};

class IPyramidVoxelSource;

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
    virtual IPyramidVoxelSource* GetPyramidSource() { return nullptr; }
    virtual bool SupportsPyramidCache() const { return false; }
    virtual TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> CreatePyramidStreamReader() const { return nullptr; }
    virtual void SetPyramidCacheEnabled(bool bEnabled) {}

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

// The solid and wet cell encodings are defined in VoxelPyramidStore.h.
struct FPyramidCell
{
    uint32 Solid = 0;
    uint32 Water = 0;
    bool operator==(const FPyramidCell&) const = default;
    friend uint32 GetTypeHash(const FPyramidCell& Cell) { return HashCombine(Cell.Solid, Cell.Water); }
};
static_assert(sizeof(FPyramidCell) == 8);

struct FPyramidBrick
{
    TArray<FPyramidCell> Cells;
    FPyramidCell Uniform;
    bool bAllOpaque = false;
    // Only the transient 64-block mip can exceed the drop range of a saved cell.
    TArray<uint8> WideWaterTopDrops;
    const FPyramidCell& At(int32 Index) const { return Cells.IsEmpty() ? Uniform : Cells[Index]; }
};

enum class EPyramidBrickLookup : uint8 { Ready, NeedsBake, Unavailable };

class IPyramidVoxelSource
{
public:
    virtual ~IPyramidVoxelSource() = default;
    virtual int32 GetMinY() const = 0;
    virtual int32 GetHeight() const = 0;
    virtual bool ReadBrick(const FTileKey& Key, FPyramidBrick& Brick, FString& Error) = 0;
    virtual void VisitColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint)> MarkLoaded) = 0;
    virtual bool PatchColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed, bool& bCoverageChanged) = 0;
    virtual bool GetLayoutStamp(const FIntRect& Bounds, uint64& Stamp) = 0;
    virtual void PatchStreamingColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed,
        TArray<FIntPoint>& Deferred, bool& bCoverageChanged)
    {
        if (!PatchColumns(Requested, Changed, bCoverageChanged)) Deferred.Append(Requested);
    }
    virtual bool GetBrickStamp(const FTileKey& Key, uint64& Stamp, bool& bGeometry, bool& bOpaque) { return false; }
    virtual EPyramidBrickLookup QueryStreamBrick(const FTileKey& Key, uint64& Stamp, bool& bGeometry, bool& bOpaque,
        bool bAllowBake, bool bRetainBootstrapSnapshot = false)
    {
        if (!bAllowBake) return EPyramidBrickLookup::NeedsBake;
        return GetBrickStamp(Key, Stamp, bGeometry, bOpaque) ? EPyramidBrickLookup::Ready : EPyramidBrickLookup::Unavailable;
    }
    virtual void VisitStreamingColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint, bool)> MarkColumn) {}
    // Only a positive identification of an empty, pre-terrain protochunk may
    // remove a present column from the save-edge field. Unknown columns stay.
    virtual bool HasKnownEmptyColumn(FIntPoint Chunk) const { return false; }
    virtual bool SupportsDeferredRegionBake() const { return false; }
    virtual EPyramidBrickLookup ReadPreparedStreamBrick(const FTileKey& Key, FPyramidBrick& Brick, FString& Error)
    {
        return ReadBrick(Key, Brick, Error) ? EPyramidBrickLookup::Ready : EPyramidBrickLookup::Unavailable;
    }
    virtual TArray<FIntPoint> PrepareStreamRegionBatch(TConstArrayView<FTileKey> Keys, int32 MaxColdRegions,
        int64 ScratchBudget = MAX_int64, int64* ReservedBytes = nullptr) { return {}; }
    virtual TArray<FIntPoint> TakeBootstrapRevalidation() { return {}; }
    // After each streaming operation, return all previously queried bricks whose
    // content changed, including dependencies and background region repairs.
    // Sources without this capability use the conservative changed-column path.
    virtual bool TakeStreamBrickChanges(TArray<FTileKey>& Out) { return false; }
    // Game thread only, after BeginBuild. A source retaining region snapshots
    // may expose their save bits (32x32 chunks, X first). The storage is stable
    // until the reader closes. Do not probe or open an unseen region here.
    virtual TBitArray<>* FindDeferredStreamSaves(FIntPoint Region) { return nullptr; }
    virtual int64 GetStreamingRegionScratchBytes() const { return 0; }
    virtual FSourceStats GetStreamingStats() const { return {}; }
    virtual const FString& GetPyramidDirectory() const = 0;
};

enum class EFace : uint8 { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ };

// GPU ABI. XYZ is the low corner in the tangent plane and the owning cell on the face
// axis. A positive face adds one on that axis, so both 0 and 32 planes are representable.
// AO is in cyclic order (low/low, high/low, high/high, low/high), two bits per corner.
struct FPackedClipmapQuad
{
    uint32 Word0;
    uint32 Word1;

    static FPackedClipmapQuad Pack(FIntVector Position, int32 SpanU, int32 SpanV, EFace Face,
        uint8 SkyLight, uint16 MaterialId, uint16 BiomeTintRGB444, uint8 CornerAo)
    {
        check(Position.GetMin() >= 0 && Position.GetMax() < 32 && SpanU >= 1 && SpanU <= 32
            && SpanV >= 1 && SpanV <= 32 && uint8(Face) < 6 && SkyLight < 16
            && MaterialId < 4096 && BiomeTintRGB444 < 4096);
        return {
            uint32(Position.X) | (uint32(Position.Y) << 5) | (uint32(Position.Z) << 10)
                | (uint32(SpanU - 1) << 15) | (uint32(SpanV - 1) << 20)
                | (uint32(Face) << 25) | (uint32(SkyLight) << 28),
            uint32(MaterialId) | (uint32(BiomeTintRGB444) << 12) | (uint32(CornerAo) << 24)
        };
    }

    FIntVector GetPosition() const { return FIntVector(Word0 & 31, (Word0 >> 5) & 31, (Word0 >> 10) & 31); }
    int32 GetSpanU() const { return 1 + ((Word0 >> 15) & 31); }
    int32 GetSpanV() const { return 1 + ((Word0 >> 20) & 31); }
    EFace GetFace() const { return EFace((Word0 >> 25) & 7); }
    uint8 GetSkyLight() const { return Word0 >> 28; }
    uint16 GetMaterialId() const { return Word1 & 4095; }
    uint16 GetBiomeTint() const { return (Word1 >> 12) & 4095; }
    uint8 GetCornerAo() const { return Word1 >> 24; }
};
static_assert(sizeof(FPackedClipmapQuad) == 8);

struct FPackedClipmapBrickGpu
{
    FIntVector BrickWorldOrigin;
    int32 SignedVoxelSize; // Negative means saved water at 14/16. Zero selects the native page face encoding.
};
static_assert(sizeof(FPackedClipmapBrickGpu) == 16);

struct FPackedClipmapBrick
{
    FPackedClipmapBrickGpu Gpu;
    FBox3f LocalBounds{ForceInit}; // Tile-relative UE voxel units.
    int32 FirstQuad;
    int32 QuadCount;
    EChannel Channel;
    bool bWaterReceiver = false; // Uniform for this fine solid brick.
    int32 LightWordOffset = INDEX_NONE; // Tile-relative side channel, absent on water and dark bricks.
};

struct FPackedTileMesh
{
    TArray<FPackedClipmapQuad> Quads;
    TArray<FPackedClipmapBrick> Bricks;
    TArray<uint32> BlockLightWords;

    int64 GetQuadBytes() const { return int64(Quads.Num()) * sizeof(FPackedClipmapQuad); }
    int64 GetBrickGpuBytes() const { return int64(Bricks.Num()) * sizeof(FPackedClipmapBrickGpu); }
    int64 GetBlockLightBytes() const { return int64(BlockLightWords.Num()) * sizeof(uint32); }
    int64 GetGeometryBytes() const { return GetQuadBytes() + GetBlockLightBytes(); }
    int64 GetGpuBytes() const { return GetGeometryBytes() + GetBrickGpuBytes(); }
    int64 GetAllocatedSize() const
    {
        return int64(Quads.GetAllocatedSize()) + Bricks.GetAllocatedSize() + BlockLightWords.GetAllocatedSize();
    }
};

// Vertex word 0: XYZ 0..32 (6 bits each), EFace (3), AO brightness (2), SkyLight (4),
// then half-cell bits for X/Y/Z (3), a skirt flag (1), and a saved water elevation flag (1).
// Vertex word 1: Linear RGB8 (24), roughness UNORM5 (5), then water, water receiver, emissive (1 each).
// The saved water elevation flag changes the high byte of word 1 to an encoded vertex offset.
inline constexpr uint32 VertexSkirt = 1u << 30;
inline constexpr uint32 VertexSaveWater = 1u << 31;
inline constexpr uint32 VertexWaterReceiver = 1u << 30; // Vertex word 1.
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
    TUniquePtr<FPackedTileMesh> Packed;
};

struct FStagingMemoryUsage
{
    int64 CandidateBytes = 0;
    int64 SamplingScratchBytes = 0;
    int64 TileMaterialBytes = 0;
    int64 TileOccupancyBytes = 0;
    int64 CoverageBytes = 0;
    int64 MeshingScratchBytes = 0;
    int64 QuadBytes = 0;
    int64 SeamBytes = 0;
    int64 ResultMetadataBytes = 0;
    int64 ResultBufferBytes = 0;

    int64 GetResultBytes() const { return ResultMetadataBytes + ResultBufferBytes; }
    int64 GetWorkingBytes() const
    {
        return CandidateBytes + SamplingScratchBytes + TileMaterialBytes + TileOccupancyBytes + CoverageBytes
            + MeshingScratchBytes + QuadBytes + SeamBytes;
    }
    int64 GetTotalBytes() const { return GetWorkingBytes() + GetResultBytes(); }
};

struct FBuildStats
{
    int32 TileCount = 0;
    int32 NonEmptyTiles = 0;
    int32 PackedSubBricks = 0;
    int64 PackedQuads = 0;
    int64 SourceVoxels = 0;
    int64 MixedCells = 0;
    int64 Vertices = 0;
    int64 Triangles = 0;
    int64 UnmergedSurfaceTriangles = 0;
    int64 SkirtTriangles = 0;
    int64 BufferBytes = 0;
    int64 AllocatedMeshBytes = 0;
    int64 StagingMemoryBytes = 0;
    double WorkerMs = 0.0;
    double MeshingMs = 0.0, SnapshotReadMs = 0.0, SnapshotWriteMs = 0.0;
    FSourceStats Source;
    FStagingMemoryUsage StagingAtPeak;
    int64 PeakWorkingBytes = 0;
    int64 PeakResultBytes = 0;
};

struct FBuildResult
{
    TArray<FTileMesh> Tiles;
    TArray<FTileKey> RefreshedTiles; // Includes bricks that became empty.
    TArray<uint8> SaveEdgeDistance; // Optional normalized distance, in Z-major order from the requested minimum chunk.
    int32 SaveEdgeInnerChunks = 0; // Bilinear samples inside this distance are guaranteed to be fully covered.
    FBuildStats Stats;
    FBuildSettings Settings;
    int32 OuterLod = LevelCount - 1;
    int32 DimensionMinY = MinBlockY, DimensionHeight = MaxBlockY - MinBlockY;
    bool bLocalRefresh = false;
    bool bNeedsFullBuild = false;
    bool bDeferredSavedColumns = false;
    bool bLayoutCacheHit = false;
    ELodFallbackFlags FallbackFlags = ELodFallbackFlags::None;
    FString Error;
};

struct FPackedClipmapStatus
{
    int64 ArenaUsedBytes = 0; // Includes aligned allocations in flight and the shared LUT and indices.
    int64 ArenaReservedBytes = 0; // Device-local buffers. The upload heap is counted separately.
    int64 StagingReservedBytes = 0;
    int64 StagingPeakInFlightBytes = 0;
    int64 ViewVisibleQuads = 0; // Latest main game view after full-column masking, frustum and HZB tests.
    int32 ViewVisibleSubBricks = 0;
    int32 HzbCulledTiles = 0;
    int64 ResidentQuads = 0;
    int32 ResidentSubBricks = 0;
    int32 RingProxies = 0;
    int32 RingBatches = 0, RingProxyCreated = 0, RingProxyDestroyed = 0;
    double ArenaFragmentation = 0;

    bool operator==(const FPackedClipmapStatus&) const = default;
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
        MinecraftVoxelClipmap::FBuildSettings Settings = {},
        TArray<FIntPoint> SavedColumns = {}, bool bPatchCommittedLayout = false) = 0;

    TFuture<MinecraftVoxelClipmap::FBuildResult> BuildAsync(FIntPoint CenterChunk,
        TSharedRef<MinecraftVoxelClipmap::IVoxelSource, ESPMode::ThreadSafe> Source,
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation, int32 Radius)
    {
        MinecraftVoxelClipmap::FBuildSettings Settings;
        Settings.Radius = Radius;
        return BuildAsync(CenterChunk, MoveTemp(Source), MoveTemp(Cancellation), Settings);
    }
};
