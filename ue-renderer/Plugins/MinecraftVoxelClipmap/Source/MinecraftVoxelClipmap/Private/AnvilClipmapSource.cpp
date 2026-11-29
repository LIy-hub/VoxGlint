#include "AnvilClipmapSource.h"

#include "MinecraftAnvil.h"

namespace MinecraftVoxelClipmap
{
namespace
{
class FAnvilClipmapSource final : public IVoxelSource
{
public:
    FAnvilClipmapSource(FAnvilSourceSettings InSettings, bool bInLiveJoin)
        : Settings(MoveTemp(InSettings)), bLiveJoin(bInLiveJoin) {}

    void SetParseWorkers(int32 NumWorkers) override { ParseWorkers = NumWorkers; }

    bool BeginBuild(TFunction<bool()> IsCancelled, FString& Error) override
    {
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
                    if (!Emit({Position, Sample.GetLinearRGBA(), Sample.Roughness / 255.0f,
                        Sample.Emissive / 255.0f, Sample.SkyLight, bWater ? EChannel::Water : EChannel::Solid,
                        (Sample.Flags & MinecraftAnvil::FSurfaceVoxel::Opaque) != 0}))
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
        const MinecraftAnvil::FLoadStats& Load = Reader->GetStats();
        const FSourceStats Stats{Load.ParsedChunks, Load.CachedChunks, Load.MissingChunks, Load.SkippedChunks,
            Load.CacheWriteFailures, Load.CacheBytes, Load.ParseMs};
        Reader->EndRead();
        return Stats;
    }

    bool NeedsFullResolutionJoin() const override { return bLiveJoin; }
    bool UsesSaveWaterSurfaces() const override { return true; }
    bool UsesOverworldPresentation() const override { return Settings.Dimension == TEXT("minecraft:overworld"); }

private:
    FAnvilSourceSettings Settings;
    bool bLiveJoin;
    int32 ParseWorkers = 1;
    TUniquePtr<MinecraftAnvil::ITileReader> Reader;
};
}

TSharedRef<IVoxelSource, ESPMode::ThreadSafe> MakeAnvilClipmapSource(FAnvilSourceSettings Settings, bool bLiveJoin)
{
    return MakeShared<FAnvilClipmapSource, ESPMode::ThreadSafe>(MoveTemp(Settings), bLiveJoin);
}
}
