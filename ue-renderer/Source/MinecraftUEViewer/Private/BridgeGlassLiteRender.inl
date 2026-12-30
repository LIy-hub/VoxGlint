// Included by BridgeGlassSun.cpp for the installed UE deferred path only.
#include "CommonRenderResources.h"
#include "PipelineStateCache.h"

class FMcGlassLiteVS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassLiteVS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassLiteVS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, GlassBoxes)
        SHADER_PARAMETER(FVector4f, GlassAxisU)
        SHADER_PARAMETER(FVector4f, GlassAxisV)
        SHADER_PARAMETER(FVector3f, GlassSunDir)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
class FMcGlassLitePS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassLitePS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassLitePS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return FMcGlassLiteVS::ShouldCompilePermutation(P);
    }
};
class FMcGlassLiteHeaderCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassLiteHeaderCS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassLiteHeaderCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, HeaderInput)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, HeaderOutput)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return FMcGlassLiteVS::ShouldCompilePermutation(P);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcGlassLiteVS, "/MinecraftUEViewer/Private/McGlassLite.usf", "ProjectVS", SF_Vertex);
IMPLEMENT_GLOBAL_SHADER(FMcGlassLitePS, "/MinecraftUEViewer/Private/McGlassLite.usf", "ProjectPS", SF_Pixel);
IMPLEMENT_GLOBAL_SHADER(FMcGlassLiteHeaderCS, "/MinecraftUEViewer/Private/McGlassLite.usf", "HeaderCS", SF_Compute);
BEGIN_SHADER_PARAMETER_STRUCT(FMcGlassLitePass,)
    SHADER_PARAMETER_STRUCT_INCLUDE(FMcGlassLiteVS::FParameters, VS)
    RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

void FBridgeGlassSun::PublishLite(TSharedPtr<const FBridgeGlassLiteData, ESPMode::ThreadSafe> Input,
    TArray<FVector4f>&& Meta, FVector3f Dir, FVector RelativeCm)
{
    check(IsInRenderingThread());
    if (LiteData != Input || Direction != Dir) LiteSun.SafeRelease();
    LiteData = MoveTemp(Input);
    Direction = Dir;
    Anchor = RelativeCm;
    if (!Meta.IsEmpty()) LiteMeta = MoveTemp(Meta);
    check(LiteMeta.Num() == 66 * (LiteMode == 3 ? 36 : 2));
    bLiteMetaDirty = true;
}

void FBridgeGlassSun::DrawLite(FRDGBuilder& Graph, FSceneView& View)
{
    const auto* Map = GetGlobalShaderMap(View.GetFeatureLevel());
    // Use integral texels per block. At noon, boundaries of both the glass
    // and openings must coincide with texel edges even after an anchor jump.
    // The outer 1/18 on each side fades to unfiltered sunlight. Keep this
    // guard band outside the full-strength 32/48 block projection.
    const int32 InnerBlocks = LiteMode == 2 ? 32 : 48;
    const int32 SpanBlocks = InnerBlocks + InnerBlocks / 8;
    // Multiples of four also align half- and quarter-block boundaries.
    const int32 Side = SpanBlocks * (LiteMode == 2 ? 8 : 12);
    const float Span = float(SpanBlocks);
    if (bLiteMetaDirty)
    {
        const FVector3f High(Anchor);
        LiteMeta[0] = FVector4f(Direction, LiteMeta[0].W);
        LiteMeta[1] = FVector4f(High, 1.f / float(BridgeWire::BlockSize));
        LiteMeta[2] = FVector4f(FVector3f(Anchor - FVector(High)), float(Side));
        // Stable orthonormal basis down to the horizon. Snap in light space, in
        // double precision, so crossing a camera tile does not shift the texel grid.
        const FVector3f D = Direction.IsNearlyZero() ? FVector3f(0,0,1) : Direction;
        const float Sign = D.Z < 0.f ? -1.f : 1.f;
        const float K = -1.f / (Sign + D.Z);
        const FVector3f U(1.f + Sign * D.X * D.X * K, Sign * D.X * D.Y * K, -Sign * D.X);
        const FVector3f V(D.X * D.Y * K, Sign + D.Y * D.Y * K, -D.Y);
        const auto Axis = [&](const FVector3f& Vector)
        {
            const double Pixel = FVector::DotProduct(LiteData->AbsoluteCm, FVector(Vector)) *
                double(Side) / (double(Span) * BridgeWire::BlockSize);
            return FVector4f(Vector / Span, float((Pixel - FMath::RoundToDouble(Pixel))/Side));
        };
        LiteMeta[3] = Axis(U);
        LiteMeta[4] = Axis(V);
    }
    if (!LiteSun)
    {
        const FIntPoint Size(Side, Side);
        FRDGTextureRef Color = Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_FloatRGBA, FClearValueBinding::White,
            TexCreate_ShaderResource | TexCreate_RenderTargetable), TEXT("Minecraft.GlassLite.ColorDepth"));
        FRDGTextureRef Depth = Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_DepthStencil, FClearValueBinding::DepthFar,
            TexCreate_DepthStencilTargetable), TEXT("Minecraft.GlassLite.Nearest"));
        auto* Params = Graph.AllocParameters<FMcGlassLitePass>();
        Params->VS.GlassBoxes = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("Minecraft.GlassLite.Boxes"),
            MakeConstArrayView(LiteData->Vertices)));
        Params->VS.GlassAxisU = LiteMeta[3];
        Params->VS.GlassAxisV = LiteMeta[4];
        Params->VS.GlassSunDir = Direction;
        Params->RenderTargets[0] = FRenderTargetBinding(Color, ERenderTargetLoadAction::EClear);
        Params->RenderTargets.DepthStencil = FDepthStencilBinding(Depth, ERenderTargetLoadAction::EClear,
            ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);
        const TShaderMapRef<FMcGlassLiteVS> VS(Map);
        const TShaderMapRef<FMcGlassLitePS> PS(Map);
        const uint32 Triangles = uint32(LiteData->Vertices.Num()) * 2u;
        Graph.AddPass(RDG_EVENT_NAME("Minecraft.GlassLite.Project"), Params, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull,
            [Params, VS, PS, Size, Triangles](FRHICommandList& Cmd)
        {
            Cmd.SetViewport(0, 0, 0.f, Size.X, Size.Y, 1.f);
            FGraphicsPipelineStateInitializer Pipeline;
            Cmd.ApplyCachedRenderTargets(Pipeline);
            Pipeline.BlendState = TStaticBlendState<>::GetRHI();
            Pipeline.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
            Pipeline.DepthStencilState = TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI();
            Pipeline.PrimitiveType = PT_TriangleList;
            Pipeline.BoundShaderState.VertexDeclarationRHI = GEmptyVertexDeclaration.VertexDeclarationRHI;
            Pipeline.BoundShaderState.VertexShaderRHI = VS.GetVertexShader();
            Pipeline.BoundShaderState.PixelShaderRHI = PS.GetPixelShader();
            SetGraphicsPipelineState(Cmd, Pipeline, 0);
            SetShaderParameters(Cmd, VS, VS.GetVertexShader(), Params->VS);
            Cmd.DrawPrimitive(0, Triangles, 1);
        });
        LiteSun = Graph.ConvertToExternalTexture(Color);
        Graph.UseExternalAccessMode(Color, ERHIAccess::SRVMask);
    }

    if (bLiteMetaDirty || bClearMotion || !MovingBounds.IsEmpty())
    {
        const int32 Rows = LiteMeta.Num() / 66;
        FRDGTextureRef Header = Index ? Graph.RegisterExternalTexture(Index) :
            Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(66, Rows), PF_A32B32G32R32F,
                FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV), TEXT("Minecraft.GlassLite.Header"));
        if (bLiteMetaDirty)
        {
            auto* Params = Graph.AllocParameters<FMcGlassLiteHeaderCS::FParameters>();
            Params->HeaderInput = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("Minecraft.GlassLite.Input"),
                MakeConstArrayView(LiteMeta.GetData(), 66 * (Rows - 1))));
            Params->HeaderOutput = Graph.CreateUAV(Header);
            TShaderMapRef<FMcGlassLiteHeaderCS> CS(Map);
            Graph.AddPass(RDG_EVENT_NAME("Minecraft.GlassLite.Header"), Params, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
                [CS, Params, Rows](FRHICommandList& Cmd)
            {
                FComputeShaderUtils::Dispatch(Cmd, CS, *Params, FIntVector(1, Rows-1, 1));
            });
            bLiteMetaDirty = false;
        }
        if (!Index || bClearMotion || !MovingBounds.IsEmpty()) WriteMotion(Graph, View, Header);
        if (!Index) Index = Graph.ConvertToExternalTexture(Header);
        Graph.UseExternalAccessMode(Header, ERHIAccess::SRVMask);
    }
    auto& V = static_cast<FViewInfo&>(View);
    auto& Uniforms = *V.CachedViewUniformShaderParameters;
    Uniforms.AtmosphereTransmittanceTexture = LiteSun->GetRHI();
    Uniforms.AtmosphereIrradianceTexture = Index->GetRHI();
    V.ViewUniformBuffer = TUniformBufferRef<FViewUniformShaderParameters>::CreateUniformBufferImmediate(Uniforms, UniformBuffer_SingleFrame);
}
