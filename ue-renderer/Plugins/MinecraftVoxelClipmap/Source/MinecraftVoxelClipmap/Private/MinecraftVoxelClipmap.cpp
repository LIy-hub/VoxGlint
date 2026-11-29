#include "MinecraftVoxelClipmap.h"

#include "ClipmapBuild.h"

#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Misc/IQueuedWork.h"
#include "Misc/QueuedThreadPool.h"
#include "Modules/ModuleManager.h"
#include "ShaderCore.h"

using namespace MinecraftVoxelClipmap;

namespace
{
class FClipmapWork final : public IQueuedWork
{
public:
    FClipmapWork(FIntPoint InCenter, TSharedRef<IVoxelSource, ESPMode::ThreadSafe> InSource,
        FBuildCancellation InCancellation, TAtomic<int32>& InOutstanding, FBuildSettings InSettings)
        : Center(InCenter), Source(MoveTemp(InSource)), Cancellation(MoveTemp(InCancellation)),
          Outstanding(InOutstanding), Settings(InSettings)
    {
    }

    TFuture<FBuildResult> GetFuture() { return Promise.GetFuture(); }

    void DoThreadedWork() override
    {
        Finish(Build(Center, *Source, Cancellation, Settings));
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
    TPromise<FBuildResult> Promise;
};

class FMinecraftVoxelClipmapModule final : public IMinecraftVoxelClipmapModule
{
public:
    void StartupModule() override
    {
        const FString PluginDirectory = IPluginManager::Get().FindPlugin(TEXT("MinecraftVoxelClipmap"))->GetBaseDir();
        AddShaderSourceDirectoryMapping(TEXT("/Plugin/MinecraftVoxelClipmap"), PluginDirectory / TEXT("Shaders"));
        Pool.Reset(FQueuedThreadPool::Allocate());
        if (!Pool->Create(1, 256 * 1024, TPri_BelowNormal, TEXT("MinecraftVoxelClipmap")))
        {
            Pool.Reset();
        }
    }

    void ShutdownModule() override
    {
        Stopping.Store(true);
        if (Pool)
        {
            Pool->Destroy();
            Pool.Reset();
        }
    }

    bool SupportsDynamicReloading() override { return false; }

    TFuture<FBuildResult> BuildAsync(FIntPoint CenterChunk,
        TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source,
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation, FBuildSettings Settings) override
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

        FClipmapWork* Work = new FClipmapWork(CenterChunk, MoveTemp(Source), {Stopping, MoveTemp(Cancellation)}, Outstanding, Settings);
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

IMinecraftVoxelClipmapModule& IMinecraftVoxelClipmapModule::Get()
{
    return FModuleManager::LoadModuleChecked<IMinecraftVoxelClipmapModule>(TEXT("MinecraftVoxelClipmap"));
}

IMPLEMENT_MODULE(FMinecraftVoxelClipmapModule, MinecraftVoxelClipmap)
