// Development-only replay of controlled tanks at Y=151 and optionally 161.
// No simulation is created outside an explicit BridgeFlowLab session.
#include "BridgeVelocityDomain.h"
#include "DynamicRHI.h"
#include "RenderTimer.h"
#include "RHIStats.h"

namespace FlowLab
{
    struct FExperiment
    {
        FString Dir, Rows, Completed;
        FRHIGPUFrameTimeHistory::FState GPUHistory;
        BridgeFluid::FVelocityDomain Domain;
        BridgeFluid::FVelocityField Field;
        bool bReady=false;
        FIntPoint Start{};
        int32 Model=-1, Frame=0, Count=0, Expected=0;
        bool bHold=false, bStack=false;
        // The upper MC trough has one blocked branch. In timed batches its
        // visibility to the solver alternates, with both actual meshes fixed.
        // No mesh rebuild or allocation of P3 layers is attributed to this test.
        bool HasUpper() const { return bStack && (bHold || (Frame/12)%2!=0); }
        float Clock=6.f;
        double Last=0;
        // Same decoder, revision checks, geometry tests, graph, packing and
        // upload for all candidates. Only this isolated tank has a known
        // effective floor and explicit inflow / outflow boundary conditions.
        bool Match(const BridgeFluid::FTopology& Grid,FIntPoint Origin,double& ResetVolume)
        {
            BridgeFluid::FVelocityDomain New;
            const FIntRect Clip(-10,-6,2,8);
            Grid.BuildDomain(Origin,New,Field,&Clip,151);
            auto& Solver=New.Solver;
            if (int32(Solver.C.size())!=Expected) return false;
            if (HasUpper())
            {
                BridgeFluid::FVelocityDomain Upper;
                BridgeFluid::FVelocityField Other;
                Grid.BuildDomain(Origin,Upper,Other,&Clip,161);
                if (Upper.Slots.Num()!=52) return false;
                for (int32 K=0;K<Upper.Slots.Num();++K)
                {
                    const int32 Slot=Upper.Slots[K];
                    if (Field.Connectivity[Slot]!=0 || Upper.Solver.C[K].Page!=0) return false;
                    Field.Connectivity[Slot]=Other.Connectivity[Slot];
                    auto A=Upper.Solver.C[K];
                    for (int& J:A.To) if (J>=0) J+=Expected;
                    Solver.C.push_back(A);
                }
                New.Slots.Append(Upper.Slots);
                New.Levels.Append(Upper.Levels);
                New.Revisions.Append(Upper.Revisions);
                New.Slopes.Append(Upper.Slopes);
            }
            for (int32 I=0;I<New.Slots.Num();++I)
            {
                auto& A=Solver.C[I];
                const int32 X=A.X,Z=A.Z;
                A.H0=New.Levels[I]/64.+Grid.FirstSection*16-(I<Expected ? 151 : 161);
                A.Bed=0;
                A.Evidence=FlowModels::Cell::DepthSource::MeasuredFixture;
                if ((!bStack && A.Page!=0) || A.H0<=0 || A.H0>1) return false;
                if (Z==0 && X==-3) A.Source=.16;
                if (Z==0 && X==1) A.Source=-.16;
                if (Z==-6 && X==-5) A.Source=.08;
                if (Z==-4 && X==0) A.Source=-.08;
            }
            Solver.Init();
            if (Frame && Model==2)
            {
                ResetVolume=New.Migrate(Domain);
                Solver.Steps=Domain.Solver.Steps;
                Solver.Lost=Domain.Solver.Lost;
                Solver.MaxDrift=Domain.Solver.MaxDrift;
                Solver.RejectedSink=Domain.Solver.RejectedSink;
            }
            Domain=MoveTemp(New);
            return true;
        }

        void Tick(const BridgeFluid::FTopology& Grid,UTexture2D* Texture,FIntPoint Origin)
        {
            if (!Count)
            {
                const FString Request=Dir/TEXT("request.txt");
                if (!IFileManager::Get().FileExists(*Request))
                {
                    // Only the opt-in, offscreen lab idles between batches.
                    // No delay is applied inside a batch, including warm-up.
                    FPlatformProcess::SleepNoStats(.100f);
                    return;
                }
                FString Cmd;
                if (!FFileHelper::LoadFileToString(Cmd,*Request)) return;
                TArray<FString> Parts;
                Cmd.ParseIntoArrayWS(Parts);
                bStack=Parts.Num()==5 && Parts[4]==TEXT("stack");
                if (Parts.Num()!=3 && Parts.Num()!=4 && !bStack) return;
                Model=FCString::Atoi(*Parts[0]);
                Expected=FCString::Atoi(*Parts[1]);
                Count=FCString::Atoi(*Parts[2]);
                if (Model< -1 || Model>2 || Count<1 || Count>900 || Expected<1 || Expected>16384)
                {
                    Count=0;
                    return;
                }
                bHold=Count==1;
                Clock=bHold && Parts.Num()==4 ? FMath::Clamp(FCString::Atof(*Parts[3]),0.f,12.f) : 6.f;
                bReady=false;
                Domain={};
                Frame=0;
                Completed=TEXT("observed_frame,gpu_ms\n");
                Rows=TEXT("frame,frame_ms,game_ms,render_ms,gpu_ms,build_ms,solve_upload_ms,bytes,steps,lost,drift,iterations,texture_mib,converged,reset_m3,caps,refused_sink,dual\n");
                IFileManager::Get().Delete(*Request);
                IConsoleManager::Get().FindConsoleVariable(TEXT("mc.WaterFlowMap"))->Set(Model<0 ? 0 : 2,ECVF_SetByConsole);
                Last=FPlatformTime::Seconds();
                return;
            }
            const double Now=FPlatformTime::Seconds(), Elapsed=Now-Last;
            Last=Now;
            if (Model>=0 && (!Texture || !Texture->GetResource())) return;
            if (!Frame) Start=Origin;
            const bool Rebuild=Model>=0 && (bStack ? Frame%12==0 : Frame==0 || (Frame>=100 && Frame%5==0));
            double BuildMs=0,UpdateMs=0,ResetVolume=0;
            int32 Bytes=0;
            if (Rebuild)
            {
                if (!Match(Grid,Origin,ResetVolume))
                {
                    bReady=false;
                    if (Frame!=0)
                    {
                        FFileHelper::SaveStringToFile(TEXT("domain changed"),*(Dir/TEXT("failed.txt")));
                        Count=0;
                    }
                    return;
                }
                BuildMs=(FPlatformTime::Seconds()-Now)*1000.;
            }
            auto& Solver=Domain.Solver;
            if (Rebuild || Model==2)
            {
                const double Before=FPlatformTime::Seconds();
                if (Model==0) Solver.Baseline();
                if (Model==1) Solver.Project(64);
                if (Model==2)
                {
                    if (bHold) for (int32 I=0;I<240;++I) Solver.Advance(.025);
                    else Solver.Advance(Frame==0 ? .025 : Elapsed);
                }
                if (!Solver.Feasible || !Solver.Converged || Start!=Origin)
                {
                    FFileHelper::SaveStringToFile(TEXT("invalid domain or unconverged solve"),*(Dir/TEXT("failed.txt")));
                    bReady=false;
                    Count=0;
                    return;
                }
                Domain.Pack(Field);
                if (bHold)
                {
                    FString Packed=TEXT("x,z,height,vx,vz,slope,h,links,revision,deck,page\n");
                    for (int32 I=0;I<Domain.Slots.Num();++I)
                    {
                        const auto& A=Solver.C[I];
                        const int32 Slot=Domain.Slots[I];
                        const auto& V=Field.Packed[Slot];
                        Packed+=FString::Printf(TEXT("%d,%d,%.0f,%.0f,%.0f,%.0f,%.9f,%u,%llu,%d,%d\n"),
                            A.X,A.Z,V.X,V.Y,V.Z,V.W,A.H,uint32(Field.Connectivity[Slot]&255),Domain.Revisions[I],I<Expected ? 151 : 161,A.Page);
                    }
                    FFileHelper::SaveStringToFile(Packed,*(Dir/TEXT("field.csv")),FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
                }
                Bytes=Field.Packed.Num()*sizeof(FVector4f);
                Field.Upload(*Texture);
                bReady=true;
                UpdateMs=(FPlatformTime::Seconds()-Before)*1000.;
            }
            // A game tick can see zero or several completed GPU frames.
            // Keep all observations separately, without waiting for a fence.
            if (!bHold)
            {
                uint64 Cycles=0;
                while (GPUHistory.PopFrameCycles(Cycles)!=FRHIGPUFrameTimeHistory::EResult::Empty)
                {
                    if (Cycles) Completed+=FString::Printf(TEXT("%d,%.6f\n"),Frame,FPlatformTime::ToMilliseconds64(Cycles));
                }
            }
            FTextureMemoryStats Mem;
            RHIGetTextureMemoryStats(Mem);
            Rows+=FString::Printf(TEXT("%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d,%d,%.8f,%.8f,%d,%.3f,%d,%.12f,%d,%.9f,%d\n"),
                Frame,Elapsed*1000.,FPlatformTime::ToMilliseconds64(GGameThreadTime),
                FPlatformTime::ToMilliseconds64(GRenderThreadTime),FPlatformTime::ToMilliseconds64(RHIGetGPUFrameCycles()),
                BuildMs,UpdateMs,Bytes,Solver.Steps,Solver.Lost,Solver.MaxDrift,Solver.Iter,double(Mem.StreamingMemorySize+Mem.NonStreamingMemorySize)/1048576.,
                Solver.Converged ? 1 : 0,ResetVolume,Solver.Caps,Solver.RejectedSink,HasUpper() ? 1 : 0);
            if (++Frame==Count)
            {
                Count=0;
                const FString Tmp=Dir/TEXT("result.tmp");
                if ((!bHold && !FFileHelper::SaveStringToFile(Completed,*(Dir/TEXT("completed.csv")),FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)) ||
                    !FFileHelper::SaveStringToFile(Rows,*Tmp,FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
                    !IFileManager::Get().Move(*(Dir/TEXT("result.csv")),*Tmp,true))
                    FFileHelper::SaveStringToFile(TEXT("failed to publish metrics"),*(Dir/TEXT("failed.txt")));
            }
        }
    };
    static FExperiment* Get()
    {
        static TUniquePtr<FExperiment> Session=[]() -> TUniquePtr<FExperiment>
        {
            FString Folder;
            if (!FParse::Param(FCommandLine::Get(),TEXT("RenderOffscreen")) ||
                !FParse::Value(FCommandLine::Get(),TEXT("BridgeFlowLab="),Folder)) return nullptr;
            auto Test=MakeUnique<FExperiment>();
            Test->Dir=Folder;
            return Test;
        }();
        return Session.Get();
    }
}
