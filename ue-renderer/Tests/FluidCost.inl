// Paired build instrumentation. Included from BridgeQuality.cpp in the
// isolated benchmark copies only. Use the completed GPU samples already
// collected by TraceFrame. Write to disk only between timed shots.
namespace FluidCostCapture
{
    struct FCapture
    {
        FString Rows, Completed;
        FRHIGPUFrameTimeHistory::FState GPU;
        int32 Remaining=0, Frame=0;
    };
    static FCapture& State()
    {
        static FCapture Value;
        return Value;
    }
    static FString Folder()
    {
        FString Path;
        if (FParse::Param(FCommandLine::Get(),TEXT("RenderOffscreen")) &&
            FParse::Value(FCommandLine::Get(),TEXT("BridgeFluidCost="),Path)) return Path;
        return {};
    }
    static void Begin()
    {
        static const FString Dir=Folder();
        if (Dir.IsEmpty()) return;
        auto& S=State();
        if (!S.Remaining)
        {
            const FString File=Dir/TEXT("request.txt");
            FString Request;
            if (!FPaths::FileExists(File) || !FFileHelper::LoadFileToString(Request,*File))
            {
                FPlatformProcess::SleepNoStats(.085f);
                return;
            }
            const int32 Frames=FCString::Atoi(*Request);
            if (Frames<80 || Frames>1000 || !IFileManager::Get().Delete(*File)) return;
            S.Completed=TEXT("observed_frame,gpu_ms,disjoint\n");
            S.Rows=TEXT("frame,frame_ms,game_ms,render_ms,gpu_ms,texture_mib,input_width,input_height,output_width,output_height\n");
            S.Remaining=Frames;
            S.Frame=0;
            // Snapshot after quality and MC preferences have been applied.
            // Never sample console variables or write this file mid-window.
            FString Settings=TEXT("key,value\n");
            for (const TCHAR* Name : { TEXT("r.ScreenPercentage"),TEXT("t.MaxFPS"),TEXT("r.VSync"),
                TEXT("r.AntiAliasingMethod"),TEXT("r.DynamicRes.OperationMode"),TEXT("mc.Water.P3"),
                TEXT("mc.Water.Foam"),TEXT("mc.Water.P3.SurfaceParticles"),TEXT("mc.WaterFFT"),
                TEXT("mc.WaterFlowMap"),TEXT("mc.Water.FoamTransport"),TEXT("mc.Fluid.Falls"),
                TEXT("mc.Fluid.Impacts"),TEXT("mc.Water.Habitat"),TEXT("mc.Fluid.ProfileWaves"),
                TEXT("mc.Fluid.Leases"),TEXT("mc.Fluid.Impacts.Mist"),TEXT("mc.Water.Habitat.Mist") })
            {
                const auto* V=IConsoleManager::Get().FindConsoleVariable(Name);
                Settings+=FString::Printf(TEXT("%s,%d\n"),Name,V ? V->GetInt() : -1);
            }
            if (!FFileHelper::SaveStringToFile(Settings,*(Dir/TEXT("settings.csv")),FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
                UE_LOG(LogTemp,Error,TEXT("FluidCostCapture settings write failed"));
        }
    }

    static bool Tick(double FrameMs, uint64 Dimensions)
    {
        static const FString Dir=Folder();
        if (Dir.IsEmpty()) return false;
        auto& S=State();
        using EResult=FRHIGPUFrameTimeHistory::EResult;
        uint64 Cycles=0;
        for (;;)
        {
            const auto Result=S.GPU.PopFrameCycles(Cycles);
            if (Result==EResult::Empty) break;
            if (S.Remaining && Cycles)
                S.Completed+=FString::Printf(TEXT("%d,%.6f,%d\n"),S.Frame,
                    FPlatformTime::ToMilliseconds64(Cycles),Result==EResult::Disjoint ? 1 : 0);
        }
        // Drain completions even between requests. Count all game ticks in
        // the timed interval, including those with no new GPU observation.
        if (!S.Remaining) return true;
        FTextureMemoryStats Mem;
        RHIGetTextureMemoryStats(Mem);
        S.Rows+=FString::Printf(TEXT("%d,%.6f,%.6f,%.6f,%.6f,%.3f,%u,%u,%u,%u\n"),S.Frame++,FrameMs,
            FPlatformTime::ToMilliseconds64(GGameThreadTime),FPlatformTime::ToMilliseconds64(GRenderThreadTime),
            FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles()),double(Mem.StreamingMemorySize+Mem.NonStreamingMemorySize)/1048576.,
            uint32(Dimensions&65535),uint32((Dimensions>>16)&65535),uint32((Dimensions>>32)&65535),uint32((Dimensions>>48)&65535));
        if (!--S.Remaining)
        {
            const FString Tmp=Dir/TEXT("result.tmp");
            const FString Final=Dir/TEXT("result.csv");
            if (!FFileHelper::SaveStringToFile(S.Completed,*(Dir/TEXT("completed.csv")),FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
                !FFileHelper::SaveStringToFile(S.Rows,*Tmp,FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
                !IFileManager::Get().Move(*Final,*Tmp,true))
                UE_LOG(LogTemp,Error,TEXT("FluidCostCapture output failed"));
        }
        return true;
    }
}
