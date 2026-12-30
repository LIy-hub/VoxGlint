#include "BridgeSessionPerf.h"
#include "BridgeQuality.h"
#include "Async/Async.h"
#include "Misc/EngineVersion.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HAL/PlatformMemory.h"
#include "Misc/CoreDelegates.h"
#include "UObject/UObjectGlobals.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RHICommandList.h"
#include "RHIStats.h"
#include "DynamicRHI.h"
#include "RenderTimer.h"
#include "Containers/Queue.h"
#include "UnrealClient.h"

namespace BridgeSessionPerf
{
namespace
{
    FString Root, Buffer, Context;
    FDelegateHandle BeginHandle, EndHandle, PreGcHandle, PostGcHandle;
    TFuture<bool> Writer;
    TQueue<FString, EQueueMode::Mpsc> Pending;
    TAtomic<int32> Queued{0}, Lost{0};
    TAtomic<bool> Running{false};
    uint64 Frame = 0;
    double StartTime = 0, LastWrite = 0, LastMark = 0, LastSysPoll = 0, GcStart = 0, Cost = 0;
    float CachedCpuPct = 0;
    uint64 CachedRamBytes = 0, CachedVramBytes = 0, CachedVramBudgetBytes = 0;
    const TCHAR* Scope = nullptr;
    int32 Revision = 0;
    float Clouds = 0, Storm = 0;
    int64 Bytes = 0;
    bool bWorldSeen = false, bPlaySeen = false;

    void Push(FString&& Text)
    {
        if (++Queued > 4096) { --Queued; ++Lost; return; }
        Pending.Enqueue(MoveTemp(Text));
    }

    void Flush(bool Final)
    {
        if (Writer.IsValid())
        {
            if (!Final && !Writer.IsReady()) return;
            if (!Writer.Get()) ++Lost;
        }
        FString Line;
        while (Pending.Dequeue(Line)) { --Queued; Buffer += Line; }
        LastWrite = FPlatformTime::Seconds();
        if (Buffer.IsEmpty()) return;
        const FString File = Root / TEXT("ue.tsv");
        Bytes += Buffer.Len();
        if (Bytes > 512ll * 1024 * 1024) { Buffer.Reset(); ++Lost; return; }
        auto Save = [File, Text = MoveTemp(Buffer)]()
        {
            return FFileHelper::SaveStringToFile(Text, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
                &IFileManager::Get(), FILEWRITE_Append | FILEWRITE_AllowRead);
        };
        if (Final) Save();
        else Writer = Async(EAsyncExecution::ThreadPool, MoveTemp(Save));
    }
    void Begin()
    {
        const double Now = FPlatformTime::Seconds();
        if (StartTime)
        {
            if (Now - LastSysPoll >= 0.5)
            {
                LastSysPoll = Now;
                CachedCpuPct = FPlatformTime::GetCPUTime().CPUTimePct;
                CachedRamBytes = FPlatformMemory::GetStats().UsedPhysical;
                FRHIMemoryStats Memory;
                if (GDynamicRHI) RHIGetMemoryStats(Memory);
                CachedVramBytes = Memory.UsedLocal;
                CachedVramBudgetBytes = Memory.BudgetLocal;
            }
            Buffer.Appendf(TEXT("F\t%llu\t%.6f\t%.6f\t%d\t%s\t%d\t%d\t%.3f\t%.3f\t%d\t%.3f\t%d"),
                Frame, StartTime, Now, Revision, *Context, int32(FPlatformApplicationMisc::IsThisApplicationForeground()),
                BridgeQuality::ActiveCloudBudgetLevel(), Clouds, Storm, Lost.Load(), Cost * 1e6,
                Buffer.GetAllocatedSize() > MAX_int32 ? MAX_int32 : int32(Buffer.GetAllocatedSize()));
            Buffer.Appendf(TEXT("\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%.1f\t%llu\t%llu\t%d\t%d\n"),
                FPlatformTime::ToMilliseconds(GGameThreadTime), FPlatformTime::ToMilliseconds(GRenderThreadTime),
                FPlatformTime::ToMilliseconds(GRHIThreadTime), FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles()),
                FPlatformTime::ToMilliseconds(GSwapBufferTime), CachedCpuPct,
                CachedRamBytes, CachedVramBytes, GNumDrawCallsRHI[0], GNumPrimitivesDrawnRHI[0]);
            Buffer.Appendf(TEXT("E\t%llu\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%d\t%d\t%.1f\t%llu\t%llu\t%llu\n"),
                Frame, FPlatformTime::ToMilliseconds(GGameThreadTime), FPlatformTime::ToMilliseconds(GRenderThreadTime),
                FPlatformTime::ToMilliseconds(GRHIThreadTime), FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles()),
                FPlatformTime::ToMilliseconds(GSwapBufferTime), GNumDrawCallsRHI[0], GNumPrimitivesDrawnRHI[0],
                CachedCpuPct, CachedRamBytes >> 20, CachedVramBytes >> 20, CachedVramBudgetBytes >> 20);
        }
        if (Buffer.Len() > 1024 * 1024) { Buffer.Reset(); ++Lost; }
        if (Now - LastWrite >= 1.0 || Buffer.Len() > 65536) Flush(false);
        StartTime = Now;
        Frame = GFrameCounter;
        Context = TEXT("0\t0\t0\t0\t0\t0\t0\t0\t0\tunknown\t-1");
        Scope = nullptr;
        Cost = FPlatformTime::Seconds() - Now;
    }
}

bool Enabled() { return Running.Load(); }

void Start()
{
    Root = FPlatformMisc::GetEnvironmentVariable(TEXT("VOXGLINT_SESSION_DIR"));
    if (Root.IsEmpty() || !IFileManager::Get().DirectoryExists(*Root)) return;
    Buffer.Appendf(TEXT("B\t%.6f\t%lld\t%d\t%s\t%s\t%s\n"), FPlatformTime::Seconds(),
        FDateTime::UtcNow().GetTicks(), UE_BUILD_SHIPPING, *FPlatformMisc::GetCPUBrand(),
        *FPlatformMisc::GetPrimaryGPUBrand(), *FEngineVersion::Current().ToString());
    Running.Store(true);
    BeginHandle = FCoreDelegates::OnBeginFrame.AddStatic(&Begin);
    EndHandle = FCoreDelegates::OnEndFrame.AddLambda([] { Mark(nullptr); });
    PreGcHandle = FCoreUObjectDelegates::GetPreGarbageCollectDelegate().AddLambda([]
    {
        if (Enabled()) GcStart = FPlatformTime::Seconds();
    });
    PostGcHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddLambda([]
    {
        if (Enabled() && GcStart > 0 && StartTime > 0)
            Buffer.Appendf(TEXT("S\t%llu\tue_gc\t%.6f\t%.6f\n"), Frame, GcStart, FPlatformTime::Seconds());
        GcStart = 0;
    });
    Milestone(TEXT("ueStart"));
}

void Stop()
{
    if (!Enabled()) return;
    Milestone(TEXT("ueStop"));
    Running.Store(false);
    FCoreDelegates::OnBeginFrame.Remove(BeginHandle);
    FCoreDelegates::OnEndFrame.Remove(EndHandle);
    FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(PreGcHandle);
    FCoreUObjectDelegates::GetPostGarbageCollect().Remove(PostGcHandle);
    Buffer.Appendf(TEXT("X\t%.6f\t%d\n"), FPlatformTime::Seconds(), Lost.Load());
    Flush(true);
}

void Mark(const TCHAR* Next)
{
    if (!Enabled() || !StartTime) return;
    const double Now = FPlatformTime::Seconds();
    if (Scope)
        Buffer.Appendf(TEXT("S\t%llu\t%s\t%.6f\t%.6f\n"), Frame, Scope, LastMark, Now);
    Scope = Next;
    LastMark = FPlatformTime::Seconds();
    Cost += LastMark - Now;
}

void State(uint32 Scene, bool World, bool Play, FVector P, int32 Sections, int32 Backlog, uint64 Camera)
{
    if (!Enabled()) return;
    const TCHAR* Backend = BridgeQuality::VoxelGiEnabled() ? TEXT("DDA") :
        BridgeQuality::LumenGiEnabled() ? (BridgeQuality::SoftwareTracing() ? TEXT("SW-Lumen") : TEXT("HW-Lumen")) : TEXT("Raster");
    Context = FString::Printf(TEXT("%u\t%d\t%d\t%.2f\t%.2f\t%.2f\t%d\t%d\t%llu\t%s\t%d"),
        Scene, int32(World), int32(Play), P.X, P.Y, P.Z, Sections, Backlog, Camera, Backend, BridgeQuality::ActivePresetIndex());
    if (World && !bWorldSeen) { bWorldSeen = true; Milestone(TEXT("worldVisible")); }
    if (Play && !bPlaySeen) { bPlaySeen = true; Milestone(TEXT("gameplay")); }
}
void LightCounts(int32 Points, int32 Lava, int32 Clusters, int32 Api, int32 Held, int32 Lightning, int32 GlassPlanes)
{
    if (Enabled())
        Buffer.Appendf(TEXT("I\t%llu\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n"),
            Frame, Points, Lava, Clusters, Api, Held, Lightning, GlassPlanes);
}
void Climate(float Overcast, float Thunder) { Clouds = Overcast; Storm = Thunder; }
void Settings(const FString& Text)
{
    if (!Enabled()) return;
    FString Clean = Text.Replace(TEXT("\n"), TEXT(" ")).Replace(TEXT("\r"), TEXT(" ")).Replace(TEXT("\t"), TEXT(" "));
    Buffer.Appendf(TEXT("C\t%d\t%llu\t%s\t%s\n"), ++Revision, GFrameCounter, GDynamicRHI ? GDynamicRHI->GetName() : TEXT("unknown"), *Clean);
}
void Lighting(uint64 Source, FString Data)
{
    if (Enabled()) Push(FString::Printf(TEXT("L\t%llu\t%s\n"), Source, *Data));
}
void GpuPasses(uint64 Source, FString Data)
{
    if (Enabled() && !Data.IsEmpty()) Push(FString::Printf(TEXT("P\t%llu\t%s\n"), Source, *Data.Replace(TEXT("\n"), TEXT(" "))));
}
void RtStages(uint64 Source, double TPreView, double TPreBase, double TPostBase, double TPrePost, double TPostView)
{
    if (Enabled())
        Push(FString::Printf(TEXT("T\t%llu\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\n"),
            Source, TPreView, TPreBase, TPostBase, TPrePost, TPostView));
}
void GPU(uint64 Source, const uint64* T)
{
    if (Enabled())
        Push(FString::Printf(TEXT("G\t%llu\t%.6f\t%llu\t%llu\t%llu\t%llu\t%llu\n"),
            Source, FPlatformTime::Seconds(), T[0], T[1], T[2], T[3], T[4]));
}
void Submit(bool bBegin)
{
    if (!Enabled() || !GIsThreadedRendering) return;
    const uint64 Source = GFrameCounter;
    const double Submitted = FPlatformTime::Seconds();
    ENQUEUE_RENDER_COMMAND(VoxSessionMarker)([Source, Submitted, bBegin](FRHICommandListImmediate&)
    {
        if (Enabled()) Push(FString::Printf(TEXT("R\t%llu\t%d\t%.6f\t%.6f\n"), Source,
            int32(bBegin), Submitted, FPlatformTime::Seconds()));
    });
}
void Milestone(const TCHAR* Name)
{
    if (Enabled() && Name)
        Buffer.Appendf(TEXT("M\t%llu\t%.6f\t%s\n"), Frame, FPlatformTime::Seconds(), Name);
}
}
