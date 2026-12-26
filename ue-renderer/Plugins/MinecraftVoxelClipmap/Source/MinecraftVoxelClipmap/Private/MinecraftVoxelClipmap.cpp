#include "MinecraftVoxelClipmap.h"

#include "ClipmapBuild.h"
#include "ClipmapStreamScheduler.h"
#include "VoxGlintWorkScheduling.h"

#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreMisc.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/IQueuedWork.h"
#include "Misc/QueuedThreadPool.h"
#include "Modules/ModuleManager.h"
#include "ShaderCore.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

using namespace MinecraftVoxelClipmap;

DEFINE_LOG_CATEGORY_STATIC(LogVoxGlintWorkScheduling, Log, All);

namespace
{
TAutoConsoleVariable<int32> CVarOptimizeScheduling(TEXT("r.VoxGlint.Perf.OptimizeProcessScheduling"), 1,
    TEXT("Protect standalone VoxGlint scheduling and bound its background pools at process startup. ")
    TEXT("Override with -VoxGlintProcessScheduling=0|1."), ECVF_ReadOnly);

bool bProtectedScheduling = false;
TUniquePtr<FQueuedThreadPool> DecodePool;

void ApplyStandaloneScheduling()
{
#if PLATFORM_WINDOWS
    int32 Request = CVarOptimizeScheduling.GetValueOnGameThread();
    FParse::Value(FCommandLine::Get(), TEXT("VoxGlintProcessScheduling="), Request);
    bProtectedScheduling = Request != 0 && IsRunningGame() && !IsRunningCommandlet() && !IsRunningDedicatedServer();
    if (!bProtectedScheduling)
    {
        UE_LOG(LogVoxGlintWorkScheduling, Display, TEXT("VoxGlint scheduling disabled; priority=0x%x."),
            ::GetPriorityClass(::GetCurrentProcess()));
        return;
    }

    const HANDLE Process = ::GetCurrentProcess();
    PROCESS_POWER_THROTTLING_STATE Policy{};
    Policy.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    Policy.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    const BOOL bSetPolicy = ::SetProcessInformation(Process, ProcessPowerThrottling, &Policy, sizeof(Policy));
    const DWORD PolicyError = bSetPolicy ? 0 : ::GetLastError();
    const BOOL bSetPriority = ::SetPriorityClass(Process, ABOVE_NORMAL_PRIORITY_CLASS);
    const DWORD PriorityError = bSetPriority ? 0 : ::GetLastError();
    PROCESS_POWER_THROTTLING_STATE Actual{};
    Actual.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    const BOOL bReadPolicy = ::GetProcessInformation(Process, ProcessPowerThrottling, &Actual, sizeof(Actual));
    UE_LOG(LogVoxGlintWorkScheduling, Display,
        TEXT("VoxGlint scheduling enabled; powerPolicyError=%u priorityError=%u priority=0x%x powerRead=%d control=0x%x state=0x%x."),
        PolicyError, PriorityError, ::GetPriorityClass(Process), bReadPolicy, Actual.ControlMask, Actual.StateMask);
#endif
}

class FClipmapWork final : public IQueuedWork
{
public:
    FClipmapWork(FIntPoint InCenter, TSharedRef<IVoxelSource, ESPMode::ThreadSafe> InSource,
        FBuildCancellation InCancellation, TAtomic<int32>& InOutstanding, FBuildSettings InSettings,
        TArray<FIntPoint>&& InSavedColumns, bool bInPatch)
        : Center(InCenter), Source(MoveTemp(InSource)), Cancellation(MoveTemp(InCancellation)),
          Outstanding(InOutstanding), Settings(InSettings), SavedColumns(MoveTemp(InSavedColumns)), bPatch(bInPatch)
    {
    }

    TFuture<FBuildResult> GetFuture() { return Promise.GetFuture(); }

    void DoThreadedWork() override
    {
        Finish(Build(Center, *Source, Cancellation, Settings, SavedColumns, bPatch));
    }

    void Abandon() override
    {
        FBuildResult Result;
        Result.Error = TEXT("Clipmap worker shut down before the request started.");
        Finish(MoveTemp(Result));
    }

private:
    void Finish(FBuildResult Result)
    {
        Outstanding.DecrementExchange();
        Promise.EmplaceValue(MoveTemp(Result));
        delete this;
    }

    FIntPoint Center;
    TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source;
    FBuildCancellation Cancellation;
    TAtomic<int32>& Outstanding;
    FBuildSettings Settings;
    TArray<FIntPoint> SavedColumns;
    bool bPatch;
    TPromise<FBuildResult> Promise;
};

class FMinecraftVoxelClipmapModule final : public IMinecraftVoxelClipmapModule
{
public:
    void StartupModule() override
    {
        ApplyStandaloneScheduling();
        const FString PluginDirectory = IPluginManager::Get().FindPlugin(TEXT("MinecraftVoxelClipmap"))->GetBaseDir();
        AddShaderSourceDirectoryMapping(TEXT("/Plugin/MinecraftVoxelClipmap"), PluginDirectory / TEXT("Shaders"));
        const int32 LogicalCores = FPlatformMisc::NumberOfCoresIncludingHyperthreads();
        // Keep background clipmap work below Game/Render/RHI priority while scaling across spare cores.
        const int32 ConfiguredMeshWorkers = FMath::Clamp(LogicalCores / 2, 2, 6);
        const int32 DecodeWorkers = LogicalCores >= 13 ? 2 : 1;
        FClipmapStreamScheduler::StartWorkers(bProtectedScheduling, ConfiguredMeshWorkers);
        Pool.Reset(FQueuedThreadPool::Allocate());
        if (!Pool->Create(1, 256 * 1024, bProtectedScheduling ? TPri_Lowest : TPri_BelowNormal, TEXT("MinecraftVoxelClipmap")))
        {
            Pool.Reset();
        }
        if (bProtectedScheduling)
        {
            DecodePool.Reset(FQueuedThreadPool::Allocate());
            if (!DecodePool->Create(DecodeWorkers, 512 * 1024, TPri_BelowNormal, TEXT("VoxGlintNearDecode")))
            {
                DecodePool.Reset();
                UE_LOG(LogVoxGlintWorkScheduling, Warning, TEXT("Near decode pool unavailable; using the engine thread pool."));
            }
            UE_LOG(LogVoxGlintWorkScheduling, Display,
                TEXT("VoxGlint worker budget logical=%d plan=1 io=1 legacy=1 mesh=%d decode=%d."),
                LogicalCores, ConfiguredMeshWorkers, DecodePool ? DecodeWorkers : 0);
        }
    }

    void ShutdownModule() override
    {
        Stopping.Store(true);
        FClipmapStreamScheduler::StopWorkers();
        if (DecodePool)
        {
            DecodePool->Destroy();
            DecodePool.Reset();
        }
        if (Pool)
        {
            Pool->Destroy();
            Pool.Reset();
        }
    }

    bool SupportsDynamicReloading() override { return false; }

    TFuture<FBuildResult> BuildAsync(FIntPoint CenterChunk,
        TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source,
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation, FBuildSettings Settings,
        TArray<FIntPoint> SavedColumns, bool bPatchCommittedLayout) override
    {
        check(IsInGameThread());
        bool bSubmit = Pool && !Stopping.Load();
        if (bSubmit && Outstanding.IncrementExchange() != 0 && !Settings.bQueueWhenBusy)
        {
            Outstanding.DecrementExchange();
            bSubmit = false;
        }
        if (!bSubmit)
        {
            FBuildResult Result;
            Result.Error = TEXT("Clipmap worker is unavailable or already building.");
            TPromise<FBuildResult> Promise;
            TFuture<FBuildResult> Future = Promise.GetFuture();
            Promise.EmplaceValue(MoveTemp(Result));
            return Future;
        }

        FClipmapWork* Work = new FClipmapWork(CenterChunk, MoveTemp(Source), {Stopping, MoveTemp(Cancellation)}, Outstanding,
            Settings, MoveTemp(SavedColumns), bPatchCommittedLayout);
        TFuture<FBuildResult> Future = Work->GetFuture();
        Pool->AddQueuedWork(Work);
        return Future;
    }

private:
    TUniquePtr<FQueuedThreadPool> Pool;
    TAtomic<bool> Stopping{false};
    TAtomic<int32> Outstanding{0};
};
}

bool MinecraftVoxelClipmap::UsesProtectedWorkScheduling()
{
    return bProtectedScheduling;
}

FQueuedThreadPool* MinecraftVoxelClipmap::TerrainDecodePool()
{
    return DecodePool.Get();
}

IMinecraftVoxelClipmapModule& IMinecraftVoxelClipmapModule::Get()
{
    return FModuleManager::LoadModuleChecked<IMinecraftVoxelClipmapModule>(TEXT("MinecraftVoxelClipmap"));
}

IMPLEMENT_MODULE(FMinecraftVoxelClipmapModule, MinecraftVoxelClipmap)
