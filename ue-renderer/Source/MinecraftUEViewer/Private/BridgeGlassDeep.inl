// Editor switches retain the grid-only and original dense controls for paired QA.
int32 FBridgeGlassSun::DeepResolution()
{
#if WITH_EDITOR
    static const int32 Side = []
    {
        int32 R = 128;
        FParse::Value(FCommandLine::Get(),TEXT("BridgeGlassDeep="),R);
        if (R != 0 && R != 128 && R != 256 && R != 512)
            UE_LOG(LogTemp,Fatal,TEXT("BridgeGlassDeep must be 0, 128, 256 or 512"));
        return R;
    }();
    return Side;
#else
    return 128;
#endif
}

bool FBridgeGlassSun::Sparse()
{
#if WITH_EDITOR
    static const bool UseSparse = DeepResolution() == 128 && !FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassDense"));
    return UseSparse;
#else
    return true;
#endif
}

#include "BridgeGlassSparse.inl"

class FMcGlassDeepCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassDeepCS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassDeepCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, DeepTree)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, DeepAtlas)
        SHADER_PARAMETER(FVector3f, DeepOrigin)
        SHADER_PARAMETER(uint32, DeepSlot)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, DeepPages)
        SHADER_PARAMETER(uint32, DeepCount)
        SHADER_PARAMETER(uint32, DeepSide)
        SHADER_PARAMETER(uint32, DeepWidth)
        SHADER_PARAMETER(uint32, DeepNodes)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcGlassDeepCS, "/MinecraftUEViewer/Private/McGlassDeep.usf", "BuildDeepCS", SF_Compute);

void FBridgeGlassSun::UpdateDeep(FRDGBuilder& Graph, FSceneView& View, FRDGTextureRef Tex, bool Rebuild)
{
    const int32 Side = DeepResolution();
    const int32 Count = DeepOrigins.Num();
    int32 Updates = 0;
    // Two rows hold lamp locations, per-face bounds, and a 256-entry spatial hash.
    // The remaining upload describes the changed 8x8 pages. All jobs write disjoint records.
    const bool Changed = Rebuild || BuiltOrigins != DeepOrigins || BuiltRects != Rects;
    const bool IsSparse = Sparse();
    int32 Dirty = 0;
    TArray<FVector4f> Upload;
    if (IsSparse && Changed)
    {
        Upload.SetNumZeroed(768);
        Upload[7] = FVector4f(128, Count, 512, 2);
        for (int32 I = 0; I < Count; ++I)
        {
            const FVector3f O = DeepOrigins[I];
            Upload[8 + I] = FVector4f(O,1);
            const FIntVector K(FMath::FloorToInt(O.X*2+.5f), FMath::FloorToInt(O.Y*2+.5f), FMath::FloorToInt(O.Z*2+.5f));
            uint32 H = (uint32(K.X)*73856093u ^ uint32(K.Y)*19349663u ^ uint32(K.Z)*83492791u) & 255u;
            while (Upload[512 + H].W > 0) H = (H+1) & 255u;
            Upload[512 + H] = FVector4f(O, I+1);
            bool Touched = false;
            for (int32 F = 0; F < 6; ++F)
            {
                const int32 J = I*6+F;
                Upload[72 + J] = Rects[J];
                if (!Rebuild && BuiltOrigins.IsValidIndex(I) && BuiltOrigins[I] == O && BuiltRects[J] == Rects[J]) continue;
                const FIntRect R = GlassSparse::Decode(Rects[J]);
                for (int32 Y = R.Min.Y; Y < R.Max.Y; Y += 8)
                for (int32 X = R.Min.X; X < R.Max.X; X += 8)
                {
                    Upload.Emplace(X,Y,J,Rects[J].W + 2*((Y-R.Min.Y)*R.Width()+X-R.Min.X));
                    ++Dirty;
                    Touched = true;
                }
            }
            Updates += int32(Touched);
        }
    }

    TShaderMapRef<FMcGlassDeepCS> Shader(GetGlobalShaderMap(View.GetFeatureLevel()));
    auto* Source = Graph.RegisterExternalTexture(CreateRenderTarget(Tree,TEXT("Minecraft.GlassTree")));
#if !UE_BUILD_SHIPPING
    // Capture the first fill and subsequent invalidations separately. Timestamp
    // both sides of the dispatch range, never wait on a live GPU query.
    struct FDeepSample
    {
        uint64 Frame;
        FRenderQueryRHIRef Begin, End;
        FGPUFenceRHIRef Fence;
    };
    static TArray<FDeepSample> Pending;
    static FString TimingFile;
    static const bool Timing = FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassTimingCsv="), TimingFile);
    if (Timing)
    {
        while (Pending.Num() && Pending[0].Fence->Poll())
        {
            uint64 Begin = 0, End = 0;
            if (!RHIGetRenderQueryResult(Pending[0].Begin,Begin,false) ||
                !RHIGetRenderQueryResult(Pending[0].End,End,false)) break;
            UE_LOG(LogTemp,Display,TEXT("GlassFill frame=%llu begin=%llu end=%llu"),
                Pending[0].Frame,Begin,End);
            Pending.RemoveAt(0,1,EAllowShrinking::No);
        }
    }
    const bool Measure = Timing && Changed && Pending.Num() < 128;
    if (Measure)
    {
        auto& Pair = Pending.AddDefaulted_GetRef();
        Pair.Frame = View.Family->FrameCounter;
        Pair.Begin = RHICreateRenderQuery(RQT_AbsoluteTime);
        Pair.End = RHICreateRenderQuery(RQT_AbsoluteTime);
        Pair.Fence = RHICreateGPUFence(TEXT("GlassFillFence"));
        Graph.AddPass(RDG_EVENT_NAME("GlassFillBegin"), ERDGPassFlags::None,
            [Query=Pair.Begin](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Query); });
    }
#endif
    if (Changed)
    {
        if (!IsSparse) Upload.Add(FVector4f(0,0,0,0));
        auto* Buffer = CreateStructuredBuffer(Graph, TEXT("Glass.Pages"), Upload);
        auto* Output = Graph.CreateUAV(Tex, ERDGUnorderedAccessViewFlags::SkipBarrier);
        for (int32 I = 0; I < (IsSparse ? 1 : Count); ++I)
        {
            if (!IsSparse && !Rebuild && BuiltOrigins[I] == DeepOrigins[I]) continue;
            auto* Params = Graph.AllocParameters<FMcGlassDeepCS::FParameters>();
            Params->DeepTree = Source;
            Params->DeepAtlas = Output;
            Params->DeepOrigin = IsSparse ? FVector3f::ZeroVector : DeepOrigins[I];
            Params->DeepSlot = IsSparse ? MAX_uint32 : uint32(I);
            Params->DeepPages = Graph.CreateSRV(Buffer);
            Params->DeepCount = Count;
            Params->DeepSide = Side;
            Params->DeepWidth = Tex->Desc.Extent.X;
            Params->DeepNodes = NodeCount;
            const FIntVector Groups = IsSparse ? FIntVector(1,1,12+Dirty) : FIntVector(Side/8,Side/8,6);
            Graph.AddPass(RDG_EVENT_NAME("Minecraft.GlassDeep %d",I), Params,
                ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
                [Shader,Params,Groups](FRHICommandList& Cmd)
            {
                FComputeShaderUtils::Dispatch(Cmd,Shader,*Params,Groups);
            });
            if (!IsSparse) ++Updates;
        }
    }
#if !UE_BUILD_SHIPPING
    if (Measure)
    {
        Graph.AddPass(RDG_EVENT_NAME("GlassFillEnd"), ERDGPassFlags::None,
            [Query=Pending.Last().End,Fence=Pending.Last().Fence](FRHICommandList& Cmd)
            {
                Cmd.EndRenderQuery(Query);
                Cmd.WriteGPUFence(Fence);
            });
    }
#endif
    BuiltOrigins = DeepOrigins;
    BuiltRects = Rects;
    const FVector3f First = Count ? DeepOrigins[0] : FVector3f::ZeroVector;
    static const bool Trace = FParse::Param(FCommandLine::Get(),TEXT("BridgeTrace"));
    UE_CLOG(Trace,LogTemp,Display,TEXT("GlassDeep frame=%llu side=%d nodes=%u slots=%d updates=%d bytes=%lld revision=%llu first=%.5f,%.5f,%.5f"),
        View.Family->FrameCounter,Side,NodeCount,Count,Updates,int64(Tex->Desc.Extent.X)*Tex->Desc.Extent.Y*16,
        TreeRevision,First.X,First.Y,First.Z);
    UE_CLOG(Trace && IsSparse,LogTemp,Display,TEXT("GlassSparse frame=%llu candidates=%d selected=%d pages=%d capacity=%d dirty=%d receivers=%d"),
        View.Family->FrameCounter,Candidates.Num(),Count,UsedPages,PageCapacity,Dirty,Receivers.Num());
#if !UE_BUILD_SHIPPING
    SampleGlassCache(Graph,View,Tex,Count,Side);
#endif
}
