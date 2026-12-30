// Included by BridgeGlassSun.cpp. Reuse the view binding used by local shadows.
class FMcLightMotionCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcLightMotionCS);
    SHADER_USE_PARAMETER_STRUCT(FMcLightMotionCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, MotionAtlas)
        SHADER_PARAMETER(FVector4f, BoundsMinCount)
        SHADER_PARAMETER(FVector4f, BoundsMaxTag)
        SHADER_PARAMETER_ARRAY(FVector4f, Spheres, [64])
        SHADER_PARAMETER(uint32, MotionRow)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcLightMotionCS, "/MinecraftUEViewer/Private/McLightMotion.usf", "PackCS", SF_Compute);

void FBridgeGlassSun::WriteMotion(FRDGBuilder& Graph, const FSceneView& View, FRDGTextureRef Atlas)
{
    auto* Params = Graph.AllocParameters<FMcLightMotionCS::FParameters>();
    Params->MotionAtlas = Graph.CreateUAV(Atlas);
    Params->MotionRow = Atlas->Desc.Extent.Y - 1;
    FBox3f Total(ForceInit);
    const FVector Offset = View.ViewMatrices.GetPreViewTranslation();
    // Selection admits at most 64 API lights, including unshadowed sources.
    check(MovingBounds.Num() <= 64);
    for (int32 I = 0; I < MovingBounds.Num(); ++I)
    {
        const FSphere& Sphere = MovingBounds[I];
        const FVector3f Center(Sphere.Center + Offset);
        const float Radius = float(Sphere.W);
        Total += Center - FVector3f(Radius);
        Total += Center + FVector3f(Radius);
        Params->Spheres[I] = FVector4f(Center, Radius * Radius);
    }
    Params->BoundsMinCount = FVector4f(Total.Min, float(MovingBounds.Num()));
    Params->BoundsMaxTag = FVector4f(Total.Max, ViewTag);
    TShaderMapRef<FMcLightMotionCS> Shader(GetGlobalShaderMap(View.GetFeatureLevel()));
    Graph.AddPass(RDG_EVENT_NAME("Minecraft.MovingLightVolumes"), Params, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
        [Shader,Params](FRHICommandList& Cmd)
    {
        FComputeShaderUtils::Dispatch(Cmd, Shader, *Params, FIntVector(1,1,1));
    });
    bClearMotion = !MovingBounds.IsEmpty();
}
