#include "MinecraftAnvil.h"

#include "AnvilTiles.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/IQueuedWork.h"
#include "Misc/QueuedThreadPool.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftAnvil, Log, All);

namespace MinecraftAnvil
{
namespace
{
class FWindowWork final : public IQueuedWork
{
public:
    FWindowWork(FLoadRequest InRequest, const TAtomic<bool>& InStopping, TAtomic<int32>& InPending)
        : Request(MoveTemp(InRequest)), Stopping(InStopping), Pending(InPending)
    {
    }

    TFuture<FLoadResult> GetFuture() { return Promise.GetFuture(); }

    void DoThreadedWork() override { Complete(LoadWindow(Request, Stopping)); }

    void Abandon() override
    {
        FLoadResult Result;
        Result.Error = TEXT("Anvil worker is shutting down");
        Complete(MoveTemp(Result));
    }

private:
    void Complete(FLoadResult Result)
    {
        --Pending;
        Promise.SetValue(MoveTemp(Result));
        delete this;
    }

    FLoadRequest Request;
    const TAtomic<bool>& Stopping;
    TAtomic<int32>& Pending;
    TPromise<FLoadResult> Promise;
};

class FBenchmark
{
public:
    void Start(const TArray<FString>& Args)
    {
        if (BeginHandle.IsValid())
        {
            UE_LOG(LogMinecraftAnvil, Warning, TEXT("A benchmark is already running"));
            return;
        }
        FIntPoint Center;
        if (Args.Num() < 3 || Args.Num() > 5 || !LexTryParseString(Center.X, *Args[1]) || !LexTryParseString(Center.Y, *Args[2]))
        {
            UE_LOG(LogMinecraftAnvil, Warning, TEXT("Usage: mcue.Anvil.Benchmark [save directory] [chunk X] [chunk Z] [cache directory] [material JSON]"));
            return;
        }

        Request.SaveDirectory = Args[0];
        Request.CenterChunk = Center;
        Request.CacheDirectory = Args.IsValidIndex(3) && Args[3] != TEXT("-") ? Args[3] : FString();
        Request.MaterialOverrides = Args.IsValidIndex(4) ? Args[4] : FString();
        Baseline.Reset();
        Busy.Reset();
        FrameStart = 0;
        BeginHandle = FCoreDelegates::OnBeginFrame.AddRaw(this, &FBenchmark::BeginFrame);
        EndHandle = FCoreDelegates::OnEndFrame.AddRaw(this, &FBenchmark::EndFrame);
    }

    void Stop()
    {
        FCoreDelegates::OnBeginFrame.Remove(BeginHandle);
        FCoreDelegates::OnEndFrame.Remove(EndHandle);
        BeginHandle.Reset();
        EndHandle.Reset();
        Future = {};
    }

private:
    struct FFrameTimes
    {
        void Reset() { Count = 0; MaxMs = 0; }
        void Add(float Ms)
        {
            Samples[Count++ % UE_ARRAY_COUNT(Samples)] = Ms;
            MaxMs = FMath::Max(MaxMs, Ms);
        }
        float Percentile95()
        {
            const int32 Kept = FMath::Min(Count, int32(UE_ARRAY_COUNT(Samples)));
            if (!Kept) { return 0; }
            MakeArrayView(Samples, Kept).Sort();
            return Samples[FMath::CeilToInt(Kept * 0.95f) - 1];
        }

        float Samples[2048];
        float MaxMs = 0;
        int32 Count = 0;
    };

    void BeginFrame() { FrameStart = FPlatformTime::Seconds(); }

    void EndFrame()
    {
        if (!FrameStart) { return; }
        const double Now = FPlatformTime::Seconds();
        const double Idle = FApp::IsBenchmarking() || FApp::UseFixedTimeStep() ? 0 : FApp::GetIdleTime();
        const float Ms = float(FMath::Max(0.0, Now - FrameStart - Idle) * 1000.0);
        if (!Future.IsValid())
        {
            Baseline.Add(Ms);
            if (Baseline.Count == 60)
            {
                Future = IMinecraftAnvilModule::Get().LoadAsync(MoveTemp(Request));
                SubmitMs = (FPlatformTime::Seconds() - Now) * 1000.0;
            }
            return;
        }

        Busy.Add(Ms);
        if (!Future.IsReady()) { return; }
        const FLoadResult Result = Future.Consume();
        Stop();
        if (!Result.Error.IsEmpty())
        {
            UE_LOG(LogMinecraftAnvil, Error, TEXT("Anvil benchmark failed: %s"), *Result.Error);
            return;
        }

        const FLoadStats& Stats = Result.Stats;
        UE_LOG(LogMinecraftAnvil, Display,
            TEXT("Anvil benchmark result: chunks=%d parsed=%d cached=%d missing=%d skipped=%d worker_ms=%.2f parse_ms=%.2f non_air=%lld surface=%lld culled_pct=%.2f samples=%d cache_bytes=%lld cache_write_failures=%d"),
            Result.Chunks.Num(), Stats.ParsedChunks, Stats.CachedChunks, Stats.MissingChunks, Stats.SkippedChunks,
            Stats.WorkerMs, Stats.ParseMs, Stats.NonAirVoxels, Stats.SurfaceVoxels, Stats.GetCulledPercent(),
            Result.Samples.Num(), Stats.CacheBytes, Stats.CacheWriteFailures);
        UE_LOG(LogMinecraftAnvil, Display,
            TEXT("Anvil benchmark GameThread: baseline_frames=%d baseline_p95_ms=%.3f baseline_max_ms=%.3f busy_frames=%d busy_p95_ms=%.3f busy_max_ms=%.3f submit_ms=%.3f"),
            Baseline.Count, Baseline.Percentile95(), Baseline.MaxMs, Busy.Count, Busy.Percentile95(), Busy.MaxMs, SubmitMs);
    }

    FLoadRequest Request;
    TFuture<FLoadResult> Future;
    FDelegateHandle BeginHandle;
    FDelegateHandle EndHandle;
    FFrameTimes Baseline;
    FFrameTimes Busy;
    double FrameStart = 0;
    double SubmitMs = 0;
};

class FMinecraftAnvilModule final : public IMinecraftAnvilModule
{
public:
    void StartupModule() override
    {
        Pool.Reset(FQueuedThreadPool::Allocate());
        if (!Pool->Create(1, 512 * 1024, TPri_BelowNormal, TEXT("MinecraftAnvil")))
        {
            Pool.Reset();
        }
        Command = IConsoleManager::Get().RegisterConsoleCommand(TEXT("mcue.Anvil.Benchmark"),
            TEXT("Measure an asynchronous 32x32 chunk request. Arguments: save directory, chunk X, chunk Z, optional cache directory and material JSON."),
            FConsoleCommandWithArgsDelegate::CreateRaw(&Benchmark, &FBenchmark::Start));
    }

    void ShutdownModule() override
    {
        Stopping.Store(true);
        Benchmark.Stop();
        if (Command)
        {
            IConsoleManager::Get().UnregisterConsoleObject(Command);
        }
        if (Pool)
        {
            Pool->Destroy();
            Pool.Reset();
        }
    }

    bool SupportsDynamicReloading() override { return false; }

    TFuture<FLoadResult> LoadAsync(FLoadRequest Request) override
    {
        check(IsInGameThread());
        constexpr int32 MaxRequests = 4;
        if (!Pool || Stopping.Load() || Pending.Load() >= MaxRequests)
        {
            FLoadResult Result;
            Result.Error = TEXT("Anvil worker is unavailable or its request queue is full");
            return MakeFulfilledPromise<FLoadResult>(MoveTemp(Result)).GetFuture();
        }

        ++Pending;
        FWindowWork* Work = new FWindowWork(MoveTemp(Request), Stopping, Pending);
        TFuture<FLoadResult> Future = Work->GetFuture();
        Pool->AddQueuedWork(Work);
        return Future;
    }

private:
    TAtomic<bool> Stopping{false};
    TAtomic<int32> Pending{0};
    TUniquePtr<FQueuedThreadPool> Pool;
    FBenchmark Benchmark;
    IConsoleObject* Command = nullptr;
};
}
}

IMinecraftAnvilModule& IMinecraftAnvilModule::Get()
{
    return FModuleManager::LoadModuleChecked<IMinecraftAnvilModule>(TEXT("MinecraftAnvil"));
}

IMPLEMENT_MODULE(MinecraftAnvil::FMinecraftAnvilModule, MinecraftAnvil)
