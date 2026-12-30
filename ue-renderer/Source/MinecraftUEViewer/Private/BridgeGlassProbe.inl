// Included at global scope in BridgeGlassSun.cpp. QA only. Request after timing.
#if !UE_BUILD_SHIPPING
#include "RHIGPUReadback.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Algo/AllOf.h"

class FMcGlassProbeCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassProbeCS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassProbeCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, ProbeAtlas)
        SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ProbeCounts)
        SHADER_PARAMETER(FVector3f, ProbeOrigin)
        SHADER_PARAMETER(FVector3f, ProbeForward)
        SHADER_PARAMETER(FVector3f, ProbeRight)
        SHADER_PARAMETER(FVector3f, ProbeUp)
        SHADER_PARAMETER(uint32, ProbeResolution)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcGlassProbeCS, "/MinecraftUEViewer/Private/McGlassProbe.usf", "ProbeCS", SF_Compute);

static void SampleGlassCache(FRDGBuilder& Graph, FSceneView& View, FRDGTextureRef Atlas, uint32 N, uint32 Resolution)
{
    static const FString Path = []
    {
        FString Csv;
        FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassTimingCsv="), Csv);
        return Csv.IsEmpty() ? FString() : FPaths::GetPath(Csv) / TEXT("probe.txt");
    }();
    if (Path.IsEmpty()) return;

    constexpr uint32 Bytes = 6 * sizeof(uint32);
    static FString Last;
    static TUniquePtr<FRHIGPUBufferReadback> Pending;
    static uint64 ProbeFrame = 0;
    static uint32 Lights = 0;
    if (Pending)
    {
        if (!Pending->IsReady()) return;
        if (const uint32* C = static_cast<const uint32*>(Pending->Lock(Bytes)))
        {
            UE_LOG(LogTemp, Display,
                TEXT("GlassProbe name=%s frame=%llu lights=%u samples=%u full=%u first=%u edges=%u overflow=%u fallback=%u invalid=%u"),
                *Last, ProbeFrame, Lights, Lights * 64u * 36u, C[0], C[1], C[2], C[3], C[3] + C[4], C[5]);
            Pending->Unlock();
        }
        else UE_LOG(LogTemp, Error, TEXT("GlassProbe readback failed name=%s"), *Last);
        Pending.Reset();
    }
    if (!Atlas || !N || !Resolution) return;
    static double NextPoll = 0.;
    const double Now = FPlatformTime::Seconds();
    if (Now < NextPoll) return;
    NextPoll = Now + 0.1;
    const int64 Size = IFileManager::Get().FileSize(*Path);
    FString Request;
    if (Size <= 0 || Size > 128 || !FFileHelper::LoadFileToString(Request, *Path)) return;
    Request.TrimStartAndEndInline();
    if (Request.IsEmpty() || Request == Last ||
        !Algo::AllOf(Request, [](TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('-') || C == TEXT('_'); })) return;
    Last = Request;
    ProbeFrame = View.Family ? View.Family->FrameCounter : GFrameCounterRenderThread;
    Lights = N;
    auto* Counts = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 6), TEXT("Glass.CacheProbeCounts"));
    auto* Params = Graph.AllocParameters<FMcGlassProbeCS::FParameters>();
    Params->ProbeAtlas = Atlas;
    Params->ProbeCounts = Graph.CreateUAV(Counts);
    Params->ProbeResolution = Resolution;
    const FMatrix& Projection = View.ViewMatrices.GetViewToClipNoAA();
    Params->ProbeOrigin = FVector3f(View.ViewMatrices.GetViewOrigin());
    Params->ProbeForward = FVector3f(View.GetViewDirection());
    Params->ProbeRight = FVector3f(View.GetViewRight() / Projection.M[0][0]);
    Params->ProbeUp = FVector3f(View.GetViewUp() / Projection.M[1][1]);
    AddClearUAVPass(Graph, Params->ProbeCounts, 0u);
    FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Minecraft.GlassProbe"),
        TShaderMapRef<FMcGlassProbeCS>(GetGlobalShaderMap(View.GetFeatureLevel())), Params, FIntVector(8, 9, int32(N)));
    Pending = MakeUnique<FRHIGPUBufferReadback>(TEXT("Minecraft.GlassProbeReadback"));
    AddEnqueueCopyPass(Graph, Pending.Get(), Counts, Bytes);
}
#endif
