#pragma once

#include "Async/Future.h"
#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

namespace MinecraftAnvil
{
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
    enum : uint8 { Water = 1, Opaque = 2 };

    // (Y - MinY) * 256 + Z * 16 + X, in Minecraft axes.
    uint32 LocalIndex = 0;
    uint8 Red = 0;
    uint8 Green = 0;
    uint8 Blue = 0;
    uint8 Alpha = 0;
    uint8 Roughness = 0;
    uint8 Emissive = 0;
    uint8 SkyLight = 0;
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
