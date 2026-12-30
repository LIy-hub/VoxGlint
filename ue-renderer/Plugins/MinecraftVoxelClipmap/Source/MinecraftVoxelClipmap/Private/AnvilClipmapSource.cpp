#include "AnvilClipmapSource.h"

#include "MinecraftAnvil.h"
#include "VoxelPyramidStore.h"

namespace MinecraftVoxelClipmap
{
namespace
{
class FAnvilClipmapSource final : public IVoxelSource, public IPyramidVoxelSource
{
public:
    FAnvilClipmapSource(FAnvilSourceSettings InSettings, bool bInLiveJoin, bool bInStreaming = false)
        : Settings(MoveTemp(InSettings)), bLiveJoin(bInLiveJoin), bStreaming(bInStreaming)
    {
        if (Settings.DimensionHeight == 0)
        {
            Settings.DimensionMinY = UsesOverworldPresentation() ? MinBlockY : 0;
            Settings.DimensionHeight = UsesOverworldPresentation() ? MaxBlockY - MinBlockY : 256;
        }
    }

    void SetParseWorkers(int32 NumWorkers) override { ParseWorkers = NumWorkers; }
    bool SupportsPyramidCache() const override { return true; }
    TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> CreatePyramidStreamReader() const override
    {
        return MakeShared<FAnvilClipmapSource, ESPMode::ThreadSafe>(Settings, bLiveJoin, true);
    }
    void SetPyramidCacheEnabled(bool bEnabled) override { bPyramid = bEnabled; }
    IPyramidVoxelSource* GetPyramidSource() override { return bPyramid ? this : nullptr; }
    int32 GetMinY() const override { return Settings.DimensionMinY; }
    int32 GetHeight() const override { return Settings.DimensionHeight; }
    const FString& GetPyramidDirectory() const override { return Store->GetDirectory(); }

    bool ReadBrick(const FTileKey& Key, FPyramidBrick& Brick, FString& Error) override
    {
        return Store->ReadBrick(Key, Brick, Error);
    }

    void VisitColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint)> MarkLoaded) override
    {
        Store->VisitColumns(Bounds, MarkLoaded);
    }

    bool PatchColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed, bool& bCoverageChanged) override
    {
        return Store->PatchColumns(Requested, Changed, bCoverageChanged);
    }

    void PatchStreamingColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed,
        TArray<FIntPoint>& Deferred, bool& bCoverageChanged) override
    {
        Store->PatchStreamingColumns(Requested, Changed, Deferred, bCoverageChanged);
    }

    bool GetBrickStamp(const FTileKey& Key, uint64& Stamp, bool& bGeometry, bool& bOpaque) override
    {
        return Store->GetBrickStamp(Key, Stamp, bGeometry, bOpaque);
    }

    EPyramidBrickLookup QueryStreamBrick(const FTileKey& Key, uint64& Stamp, bool& bGeometry, bool& bOpaque,
        bool bAllowBake, bool bRetainBootstrapSnapshot) override
    {
        return Store->QueryStreamBrick(Key, Stamp, bGeometry, bOpaque, bAllowBake, bRetainBootstrapSnapshot);
    }

    void VisitStreamingColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint, bool)> MarkColumn) override
    {
        Store->VisitStreamingColumns(Bounds, MarkColumn);
    }

    bool HasKnownEmptyColumn(FIntPoint Chunk) const override
    {
        return Store->HasKnownEmptyColumn(Chunk);
    }

    bool SupportsDeferredRegionBake() const override { return true; }

    EPyramidBrickLookup ReadPreparedStreamBrick(const FTileKey& Key, FPyramidBrick& Brick, FString&) override
    {
        return Store->ReadPreparedStreamBrick(Key, Brick);
    }

    TArray<FIntPoint> PrepareStreamRegionBatch(TConstArrayView<FTileKey> Keys, int32 MaxColdRegions,
        int64 ScratchBudget, int64* ReservedBytes) override
    {
        return Store->PrepareStreamRegionBatch(Keys, MaxColdRegions, ScratchBudget, ReservedBytes);
    }

    TArray<FIntPoint> TakeBootstrapRevalidation() override { return Store->TakeBootstrapRevalidation(); }

    TBitArray<>* FindDeferredStreamSaves(FIntPoint Region) override
    {
        return Store->FindDeferredStreamSaves(Region);
    }

    bool TakeStreamBrickChanges(TArray<FTileKey>& Out) override
    {
        if (!bStreaming) return false;
        Store->TakeStreamBrickChanges(Out);
        return true;
    }

    int64 GetStreamingRegionScratchBytes() const override
    {
        return Store ? Store->GetStreamingRegionScratchBytes() : 0;
    }

    FSourceStats GetStreamingStats() const override { return Store->GetStats(); }

    bool GetLayoutStamp(const FIntRect& Bounds, uint64& Stamp) override
    {
        return Store->GetLayoutStamp(Bounds, Stamp);
    }

    bool BeginBuild(TFunction<bool()> IsCancelled, FString& Error) override
    {
        if (bPyramid)
        {
            if (!Store)
            {
                const FString Directory = MinecraftAnvil::FindRegionDirectory(Settings.SaveDirectory, Settings.Dimension);
                if (Directory.IsEmpty())
                {
                    Error = TEXT("Voxel pyramid could not locate the Anvil region directory.");
                    return false;
                }
                Store = MakeUnique<FVoxelPyramidStore>(Settings, Directory, bStreaming);
            }
            Store->Begin(MoveTemp(IsCancelled), ParseWorkers);
            return true;
        }
        if (Reader)
        {
            Reader->BeginRead(MoveTemp(IsCancelled), ParseWorkers);
            return true;
        }
        Reader = MinecraftAnvil::OpenTileReader(
            {Settings.SaveDirectory, Settings.Dimension, Settings.CacheDirectory, ParseWorkers}, MoveTemp(IsCancelled), Error);
        return Reader.IsValid();
    }

    bool Visit(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit, FString& Error) override
    {
        return VisitWithCoverage(Box, Emit, [](FIntPoint) {}, Error);
    }

    bool VisitWithCoverage(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit,
        TFunctionRef<void(FIntPoint)> MarkLoaded, FString&) override
    {
        static_assert(ChunkEdge == MinecraftAnvil::ChunkWidth);
        check(Box.Min.X % ChunkEdge == 0 && Box.Min.Z % ChunkEdge == 0
            && Box.Max.X % ChunkEdge == 0 && Box.Max.Z % ChunkEdge == 0);
        const bool bTrackCoverage = UsesOverworldPresentation();
        for (int32 Z = Box.Min.Z; Z < Box.Max.Z; Z += ChunkEdge)
        {
            for (int32 X = Box.Min.X; X < Box.Max.X; X += ChunkEdge)
            {
                const FIntPoint Chunk(X / ChunkEdge, Z / ChunkEdge);
                const MinecraftAnvil::FLoadStats& Stats = Reader->GetStats();
                const int32 LoadedBefore = Stats.ParsedChunks + Stats.CachedChunks;
                const auto Samples = Reader->Read(Chunk);
                // A valid empty chunk has no samples, but still advances the reader's loaded count.
                if (bTrackCoverage && Stats.ParsedChunks + Stats.CachedChunks != LoadedBefore)
                {
                    MarkLoaded(Chunk);
                }
                for (const MinecraftAnvil::FSurfaceVoxel& Sample : Samples)
                {
                    const FIntVector Position = Sample.GetPosition() + FIntVector(X, 0, Z);
                    if (Position.Y < Box.Min.Y || Position.Y >= Box.Max.Y) { continue; }
                    const bool bWater = (Sample.Flags & MinecraftAnvil::FSurfaceVoxel::Water) != 0;
                    // Historical ANVL pages have baked RGB but no classification bit.
                    const bool bVegetation = Sample.Flags & MinecraftAnvil::FSurfaceVoxel::TintClassificationPresent
                        ? (Sample.Flags & MinecraftAnvil::FSurfaceVoxel::Vegetation) != 0
                        : !bWater && (Sample.Roughness == 235 || Sample.Roughness == 222)
                            && Sample.Green > FMath::Max(Sample.Red, Sample.Blue);
                    if (!Emit({Position, Sample.GetLinearRGBA(), Sample.Roughness / 255.0f,
                        Sample.Emissive / 255.0f, Sample.SkyLight, bWater ? EChannel::Water : EChannel::Solid,
                        (Sample.Flags & MinecraftAnvil::FSurfaceVoxel::Opaque) != 0, bVegetation, Sample.BlockLight}))
                    {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    FSourceStats EndBuild() override
    {
        if (bPyramid) return Store->End();
        const MinecraftAnvil::FLoadStats& Load = Reader->GetStats();
        const FSourceStats Stats{Load.ParsedChunks, Load.CachedChunks, Load.MissingChunks, Load.SkippedChunks,
            Load.CacheWriteFailures, Load.CacheBytes, Load.ParseMs, Load.McaDecompressions};
        Reader->EndRead();
        return Stats;
    }

    bool NeedsFullResolutionJoin() const override { return bLiveJoin; }
    bool UsesSaveWaterSurfaces() const override { return true; }
    bool UsesOverworldPresentation() const override { return Settings.Dimension == TEXT("minecraft:overworld"); }

private:
    FAnvilSourceSettings Settings;
    bool bLiveJoin, bStreaming;
    int32 ParseWorkers = 1;
    bool bPyramid = true;
    TUniquePtr<MinecraftAnvil::ITileReader> Reader;
    TUniquePtr<FVoxelPyramidStore> Store;
};
}

TSharedRef<IVoxelSource, ESPMode::ThreadSafe> MakeAnvilClipmapSource(FAnvilSourceSettings Settings, bool bLiveJoin)
{
    return MakeShared<FAnvilClipmapSource, ESPMode::ThreadSafe>(MoveTemp(Settings), bLiveJoin);
}
}
