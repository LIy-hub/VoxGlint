// Included by BridgeQuality.cpp. Opt in with -BridgeQualityTrace -BridgeGlassTimingCsv=<path>.
// One query pair per main view. The GPU history used by the regular quality trace
// may return several completed frames in a tick and does not carry frame numbers.
class FBridgeGlassTiming final : public FSceneViewExtensionBase
{
public:
    static void Tick(const FBridgeQualityTrace& Sizes, bool bReady, uint32 Scene, int32 Lights)
    {
        static const FString Filename = []
        {
            FString Value;
            FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassTimingCsv="), Value);
            return Value;
        }();
        if (Filename.IsEmpty()) return;
        static const auto Timing = FSceneViewExtensions::NewExtension<FBridgeGlassTiming>(Filename, Sizes);
        const FTag Tag{GFrameCounter, Scene, bReady, Lights};
        ENQUEUE_RENDER_COMMAND(GlassTimingTag)([Tag](FRHICommandListImmediate&) { Timing->Latest = Tag; });
    }

    FBridgeGlassTiming(const FAutoRegister& AutoRegister, const FString& Path, const FBridgeQualityTrace& Sizes)
        : FSceneViewExtensionBase(AutoRegister), CsvPath(Path), QualityTrace(Sizes)
    {
        if (!GSupportsTimestampRenderQueries)
        {
            UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Glass timing requires graphics timestamp queries."));
            bStopped = true;
            return;
        }
        Write(TEXT("frame,scene,ready,lights,input_w,input_h,output_w,output_h,submit_s,gpu_start_us,gpu_end_us,gpu_ms,interval_ms,vram_bytes,budget_bytes\n"), false);
        FCoreDelegates::OnEnginePreExit.AddLambda([this]()
        {
            ENQUEUE_RENDER_COMMAND(GlassTimingRelease)([this](FRHICommandListImmediate&)
            {
                if (!bStopped) Drain();
                bStopped = true;
                Pending.Reset();
            });
        });
    }

    int32 GetPriority() const override { return MAX_int32; }

    void PreRenderViewFamily_RenderThread(FRDGBuilder& Graph, FSceneViewFamily& Family) override
    {
        if (bStopped || !Family.bIsMainViewFamily || Family.Views.Num() != 1) return;
        Drain();
        if (bStopped) return;
        if (Pending.Num() >= 128)
        {
            UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Glass GPU timing stalled at frame %llu."), Pending[0].Tag.Frame);
            bStopped = true;
            return;
        }
        FSample& Sample = Pending.AddDefaulted_GetRef();
        // SceneViewFamily copies GFrameCounter when rendering starts. Never
        // attribute a stale game-thread scene tag to a later rendered view.
        Sample.Tag = Latest.Frame == Family.FrameCounter ? Latest : FTag{Family.FrameCounter, 0, false, 0};
        Sample.Submit = FPlatformTime::Seconds();
        Sample.Begin = RHICreateRenderQuery(RQT_AbsoluteTime);
        Sample.End = RHICreateRenderQuery(RQT_AbsoluteTime);
        Sample.Fence = RHICreateGPUFence(TEXT("BridgeGlassTiming"));
        if (!Sample.Begin || !Sample.End || !Sample.Fence)
        {
            UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Unable to allocate glass GPU timing queries."));
            bStopped = true;
            return;
        }
        ActiveFamily = &Family;
        Graph.AddPass(RDG_EVENT_NAME("GlassTimingBegin"), ERDGPassFlags::None,
            [Query = Sample.Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Query); });
    }

    void PostRenderViewFamily_RenderThread(FRDGBuilder& Graph, FSceneViewFamily& Family) override
    {
        if (&Family != ActiveFamily) return;
        ActiveFamily = nullptr;
        FSample& Sample = Pending.Last();
        Sample.Dims = QualityTrace.Dimensions.Load();
        // D3D12 caches DXGI local process usage once per frame. This is a
        // residency sample, not the logical size of any particular resource.
        FRHIMemoryStats Memory{};
        RHIGetMemoryStats(Memory);
        Sample.Used = Memory.UsedLocal;
        Sample.Budget = Memory.BudgetLocal;
        Graph.AddPass(RDG_EVENT_NAME("GlassTimingEnd"), ERDGPassFlags::None,
            [Query = Sample.End, Fence = Sample.Fence](FRHICommandList& Cmd)
            {
                Cmd.EndRenderQuery(Query);
                Cmd.WriteGPUFence(Fence);
            });
    }

private:
    struct FTag { uint64 Frame; uint32 Scene; bool bReady; int32 Lights; };
    struct FSample
    {
        FTag Tag{};
        double Submit = 0;
        uint64 Dims = 0, Used = 0, Budget = 0;
        FRenderQueryRHIRef Begin, End;
        FGPUFenceRHIRef Fence;
    };

    void Drain()
    {
        int32 Complete = 0;
        FString Rows;
        for (const FSample& S : Pending)
        {
            uint64 Start = 0, End = 0;
            if (!S.Fence->Poll() || !RHIGetRenderQueryResult(S.Begin, Start, false) ||
                !RHIGetRenderQueryResult(S.End, End, false)) break;
            if (Start == 0 || End <= Start || Start < PreviousEnd)
            {
                UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Invalid glass GPU timestamps at frame %llu."), S.Tag.Frame);
                bStopped = true;
                break;
            }
            const FString Interval = PreviousEnd ? FString::Printf(TEXT("%.3f"), (End - PreviousEnd) * 0.001) : FString();
            Rows += FString::Printf(TEXT("%llu,%u,%d,%d,%u,%u,%u,%u,%.6f,%llu,%llu,%.3f,%s,%llu,%llu\n"),
                S.Tag.Frame, S.Tag.Scene, int32(S.Tag.bReady), S.Tag.Lights, uint32(S.Dims & 65535), uint32((S.Dims >> 16) & 65535),
                uint32((S.Dims >> 32) & 65535), uint32(S.Dims >> 48), S.Submit, Start, End, (End - Start) * 0.001,
                *Interval, S.Used, S.Budget);
            PreviousEnd = End;
            ++Complete;
        }
        if (Complete)
        {
            Write(Rows, true);
            Pending.RemoveAt(0, Complete, EAllowShrinking::No);
        }
    }

    void Write(const FString& Rows, bool bAppend)
    {
        if (!FFileHelper::SaveStringToFile(Rows, *CsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
            &IFileManager::Get(), FILEWRITE_AllowRead | (bAppend ? FILEWRITE_Append : FILEWRITE_None)))
        {
            UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Could not write glass timing file %s."), *CsvPath);
            bStopped = true;
        }
    }

    const FString CsvPath;
    const FBridgeQualityTrace& QualityTrace;
    TArray<FSample> Pending;
    FTag Latest{};
    FSceneViewFamily* ActiveFamily = nullptr;
    uint64 PreviousEnd = 0;
    bool bStopped = false;
};
