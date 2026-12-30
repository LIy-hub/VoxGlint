#include "BridgeGlassSun.h"
#if MC_GLASS_RGB
#include "BridgeWire.h"
#include "GlobalShader.h"
#include "SystemTextures.h"
#include "RenderGraphUtils.h"
#include "RenderTargetPool.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"
#include "ShaderCore.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"

#include "SceneRendering.h"
#include "Misc/SecureHash.h"
#include "PixelShaderUtils.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "ScreenPass.h"
#include "HAL/IConsoleManager.h"

#include "BridgeLocalShadow.inl"
#include "BridgeLightMotion.inl"
#include "BridgeGlassLiteRender.inl"
#include "BridgeGlassProbe.inl"
#include "BridgeGlassDeep.inl"

#if WITH_EDITOR
static bool GGlassHookInstalled = false;
// An installed engine cannot add a new parameter to FDeferredLightPS. The two old
// Atmosphere*Texture bindings have no shader readers in 5.8.4. SkyAtmosphere
// uses TransmittanceLutTexture and SkyViewLutTexture instead. Pin the hook and
// generate a private mirror locally, never write to or redistribute Engine sources.
void FBridgeGlassSun::InstallShaders()
{
    IFileManager& Files = IFileManager::Get();
    const FString Source = FPaths::EngineDir() / TEXT("Shaders/Private");
    const FString Mirror = FPaths::ProjectIntermediateDir() / TEXT("McGlass/Private");
    const FString Pixel = TEXT("DeferredLightPixelShaders.usf");
    const FString Cluster = TEXT("ClusteredDeferredShadingPixelShader.usf");
    FString ClusterCode;
    if (!FFileHelper::LoadFileToString(ClusterCode, *(Source / Cluster)))
        UE_LOG(LogTemp, Fatal, TEXT("Cannot read clustered light shader for glass transmission"));
    ClusterCode.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
    FString Code;
    if (!FFileHelper::LoadFileToString(Code, *(Source / Pixel)))
        UE_LOG(LogTemp, Fatal, TEXT("Cannot read deferred light shader for glass transmission"));
    Code.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
    const TCHAR* Reflections = TEXT("Lumen/LumenReflectionHardwareRayTracing.usf");
    FString Projection, Composite, Velocity, Cube, CubeFilter, ReflectionCode;
    if (!McLocalShadow::ReadShader(Source, Reflections, TEXT("889b4be69d51c627bda91cbab0de078e"), ReflectionCode) ||
        !McLocalShadow::ReadShader(Source, McLocalShadow::CubeFile, TEXT("7abba31378c76f11ac31c1c3e87585bf"), Cube) ||
        !McLocalShadow::ReadShader(Source, TEXT("ShadowProjectionCommon.ush"), TEXT("ca95f19c9a32835b044a3aeea33afc39"), CubeFilter) ||
        !McLocalShadow::ReadShader(Source, McLocalShadow::ProjectionFile, TEXT("270626a4b094954ff515fe1e89df6049"), Projection) ||
        !McLocalShadow::ReadShader(Source, McLocalShadow::VelocityFile, TEXT("836ecb3e46a20c3687e3b384154a2c75"), Velocity) ||
        !McLocalShadow::ReadShader(Source, McLocalShadow::CompositeFile, TEXT("60b971e6e4d0d223cc27773e9815ef3b"), Composite) ||
        !FMD5::HashAnsiString(*ClusterCode).Equals(TEXT("00980cfd563d89fc10cca996105f11c3"), ESearchCase::IgnoreCase) ||
        !FMD5::HashAnsiString(*Code).Equals(TEXT("9f8f7a90f96c78e17d40e1c3821b8c51"), ESearchCase::IgnoreCase))
    {
        // Cooked builds cannot inspect the source, so never cook a mismatched single-light path.
        if (IsRunningCookCommandlet())
            UE_LOG(LogTemp, Fatal, TEXT("Check the UE 5.8.4 glass shader hook before cooking this customized engine."));
        UE_LOG(LogTemp, Warning, TEXT("Unrecognized deferred light shader. Using legacy glass lights."));
        return;
    }
    TArray<FString> Paths;
    Files.FindFilesRecursive(Paths, *Source, TEXT("*"), true, false);
    for (FString Path : Paths)
    {
        FPaths::NormalizeFilename(Path);
        FString Relative = Path;
        if (!Relative.RemoveFromStart(Source + TEXT("/")))
            UE_LOG(LogTemp, Fatal, TEXT("Unexpected shader path %s"), *Path);
        if (Relative == Pixel || Relative == Cluster || Relative == Reflections || Relative == McLocalShadow::CubeFile ||
            Relative == McLocalShadow::ProjectionFile ||
            Relative == McLocalShadow::CompositeFile || Relative == McLocalShadow::VelocityFile) continue;
        const FString Target = Mirror / Relative;
        const FDateTime Stamp = Files.GetTimeStamp(*Path);
        if (Files.GetTimeStamp(*Target) == Stamp && Files.FileSize(*Target) == Files.FileSize(*Path)) continue;
        Files.MakeDirectory(*FPaths::GetPath(Target), true);
        if (Files.Copy(*Target, *Path) != COPY_OK)
            UE_LOG(LogTemp, Fatal, TEXT("Cannot mirror shader %s"), *Relative);
        Files.SetTimeStamp(*Target, Stamp);
    }
    Code.ReplaceInline(TEXT("void UpdateLightDataColor(inout float3 LightDataColor, float2"),
        TEXT("#include \"/MinecraftUEViewer/Private/McGlassSun.ush\"\n")
        TEXT("#if !USE_VIRTUAL_SHADOW_MAP_MASK\n#define MC_VSM_READER 0\n")
        TEXT("#include \"/MinecraftUEViewer/Private/McLocalShadow.ush\"\n#endif\n")
        TEXT("void UpdateLightDataColor(inout float3 LightDataColor, float2"));
    McLocalShadow::Patch(Code, TEXT("LightDataColor *= AttenuationRGB;"),
        TEXT("LightDataColor *= AttenuationRGB;\n#if LIGHT_SOURCE_SHAPE == 0\n#if USE_HAIR_LIGHTING\n")
        TEXT("LightDataColor *= McGlassSunTransmission(InTranslatedWorldPosition, InScreenUV, 1.f);\n#endif\n#else\n")
        TEXT("LightDataColor *= McGlassLocal(InTranslatedWorldPosition, GetDeferredLightTranslatedWorldPosition());\n#endif\n"));
    // Reuse UE's decoded whole-scene directional visibility, before evaluating
    // the BSDF. Only the glass query moves within the lit part of a penumbra.
    const TCHAR* ShadowCall = TEXT("GetLightAttenuationFromShadow(InputParams, SceneDepth, DerivedParams.TranslatedWorldPosition);");
    const FString WithGlass = FString(ShadowCall) + TEXT("\n#if LIGHT_SOURCE_SHAPE == 0\n")
        TEXT("#if SUBSTRATE_ENABLED\nfloat McSunVisibility = SubstrateShadowTermInputParameters.LightAttenuation.x;\n")
        TEXT("#else\nfloat McSunVisibility = LightAttenuation.x;\n#endif\n")
        TEXT("LightData.Color *= McGlassSunTransmission(DerivedParams.TranslatedWorldPosition, InputParams.ScreenUV, McSunVisibility);\n#endif\n");
    if (Code.ReplaceInline(ShadowCall, *WithGlass, ESearchCase::CaseSensitive) != 2)
        UE_LOG(LogTemp, Fatal, TEXT("Mismatched directional shadow calls"));
    ClusterCode.ReplaceInline(TEXT("float4 GetLightGridLocalLighting("),
        TEXT("#include \"/MinecraftUEViewer/Private/McGlassTrace.ush\"\nfloat4 GetLightGridLocalLighting("));
    // Clustered lighting must apply Beer absorption even without an IES profile.
    McLocalShadow::Patch(ClusterCode, TEXT("LightData.ShadowedBits = 1;"),
        TEXT("LightData.ShadowedBits = 1;\n")
        TEXT("LightData.Color *= McGlassLocal(TranslatedWorldPosition, LightData.TranslatedWorldPosition);\n")
        TEXT("[branch] if (!any(LightData.Color)) continue;"));
    // The glass path returns exact zero when all three channels reach the
    // existing optical-depth cutoff. Skip remaining shadow reads and the BRDF.
    const TCHAR* LightingCall = TEXT("UpdateLightDataColor(LightData.Color, InputParams, DerivedParams.TranslatedWorldPosition);");
    const FString Filtered = FString(LightingCall) +
        TEXT("\n#if LIGHT_SOURCE_SHAPE > 0 && !VISUALIZE_LIGHT_CULLING\n")
        TEXT("    [branch] if (!any(LightData.Color) && (McShadowMarker() == 73522.f || McShadowMarker() == 73523.f))\n")
        TEXT("    {\n")
        TEXT("#if SSS_SUPPORT_SEPARATED_SUBSURFACE_DIFFUSE && !SUBSTRATE_OPAQUE_ROUGH_REFRACTION_ENABLED && !SUBSTRATE_OUTPUT_TOON_DATA\n")
        TEXT("        OutSeparatedSubsurfaceDiffuse = 0;\n")
        TEXT("#endif\n")
        TEXT("        return;\n    }\n#endif\n");
    if (Code.ReplaceInline(LightingCall,*Filtered,ESearchCase::CaseSensitive) != 2)
        UE_LOG(LogTemp,Fatal,TEXT("Mismatched deferred lighting calls"));
    if (DeepResolution())
    {
        const TCHAR* Enable = TEXT("#define MC_GLASS_DEEP 1\n");
        Code.InsertAt(0,Enable);
        ClusterCode.InsertAt(0,Enable);
    }
    // ReflectionPass 2 in UE 5.8.4 is FrontLayerTranslucency. The stock
    // fallback switch applies to all three reflection passes. Restrict only
    // automatically requested retries. The forced hit-lighting mode wins.
    McLocalShadow::Patch(ReflectionCode, TEXT("#include \"LumenReflectionCommon.ush\""),
        TEXT("#include \"LumenReflectionCommon.ush\"\n#include \"/MinecraftUEViewer/Private/McGlassView.ush\""));
    McLocalShadow::Patch(ReflectionCode,
        TEXT("if (Result.bIsHit && (HitLightingForceEnabled != 0 || !Result.bIsRadianceCompleted))"),
        TEXT("if (Result.bIsHit && (HitLightingForceEnabled != 0 ||\n")
        TEXT("                (!Result.bIsRadianceCompleted && (ReflectionPass == 2 || !McFrontRetryOnly()))))"));
    McLocalShadow::WriteShader(Mirror, Reflections, ReflectionCode);
    McLocalShadow::InstallCube(Mirror, Cube, CubeFilter);
    McLocalShadow::Install(Projection, Composite, Code, ClusterCode, Velocity);
    McLocalShadow::WriteShader(Mirror, McLocalShadow::VelocityFile, Velocity);
    McLocalShadow::WriteShader(Mirror, McLocalShadow::ProjectionFile, Projection);
    McLocalShadow::WriteShader(Mirror, McLocalShadow::CompositeFile, Composite);
    FString CachedCluster;
    if (!FFileHelper::LoadFileToString(CachedCluster, *(Mirror / Cluster)) || CachedCluster != ClusterCode)
    {
        if (!FFileHelper::SaveStringToFile(ClusterCode, *(Mirror / Cluster), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
            UE_LOG(LogTemp, Fatal, TEXT("Cannot prepare clustered glass shader"));
    }
    FString Previous;
    const FString Target = Mirror / Pixel;
    if (!FFileHelper::LoadFileToString(Previous, *Target) || Previous != Code)
    {
        if (!FFileHelper::SaveStringToFile(Code, *Target, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
            UE_LOG(LogTemp, Fatal, TEXT("Cannot prepare glass deferred shader"));
    }
    AddShaderSourceDirectoryMapping(TEXT("/Engine/Private"), Mirror);
    GGlassHookInstalled = true;
}
#endif

class FMcGlassIndexCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassIndexCS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassIndexCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, Tree)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, IndexMap)
        SHADER_PARAMETER(FVector4f, GlassDirection)
        SHADER_PARAMETER(FVector4f, AnchorHigh)
        SHADER_PARAMETER(FVector4f, AnchorLow)
        SHADER_PARAMETER(FVector4f, GlassTint)
        SHADER_PARAMETER(FVector2f, Corner)
        SHADER_PARAMETER(uint32, GlassNodeCount)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcGlassIndexCS, "/MinecraftUEViewer/Private/McGlassIndex.usf", "BuildCS", SF_Compute);

bool FBridgeGlassSun::Enabled()
{
#if WITH_EDITOR
    if (!GGlassHookInstalled) return false;
#endif
    static const bool UseRGB = !FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassLegacy"));
    return UseRGB && IsUsingGBuffers(GMaxRHIShaderPlatform) && GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5;
}

bool FBridgeGlassSun::LocalShadows()
{
    static const bool Legacy = FParse::Param(FCommandLine::Get(), TEXT("BridgeLocalShadowLegacy"));
    return !Legacy && Enabled();
}

void FBridgeGlassSun::Publish(FTextureResource* Resource, FVector InAnchor, uint32 InNodes,
    FVector3f InDirection, FVector3f InTint, uint64 Revision)
{
    check(IsInRenderingThread());
    if (TreeRevision != Revision || Direction != InDirection || Tint != InTint || Anchor != InAnchor || !Resource)
        Index.SafeRelease();
    Tree = Resource ? Resource->TextureRHI : FTextureRHIRef();
    TreeRevision = Revision;
    NodeCount = InNodes;
    Direction = InDirection;
    Tint = InTint;
    Anchor = InAnchor;
}

void FBridgeGlassSun::PostRenderBasePassDeferred_RenderThread(FRDGBuilder& Graph, FSceneView& View,
    const FRenderTargetBindingSlots& Targets, TRDGUniformBufferRef<FSceneTextureUniformParameters>)
{
    if (!View.bIsViewInfo) return;
    auto& V = static_cast<FViewInfo&>(View);
    if (!V.CachedViewUniformShaderParameters) return;
    if (LiteMode)
    {
        if (View.bIsGameView && !View.bIsSceneCapture && !View.bIsReflectionCapture &&
            !View.bIsPlanarReflection && !View.Family->EngineShowFlags.PathTracing && LiteData)
            DrawLite(Graph, View);
        return;
    }
    if (bShadowOnly)
    {
        // No glass in this world. A cached 1x1 texture selects the same VSM path
        // without allocating a tree, a transmission atlas or a camera filter.
        if (!View.bIsGameView || View.bIsSceneCapture || View.bIsReflectionCapture) return;
        auto& Uniforms = *V.CachedViewUniformShaderParameters;
        FRDGTextureRef Marker;
        const bool bHasMotion = !MovingBounds.IsEmpty();
        if (!bHasMotion)
        {
            // System textures are already locked for external reads (SkipTracking).
            Marker = GSystemTextures.GetDefaultTexture2D(Graph, PF_R32_FLOAT, ViewTag);
        }
        else
        {
            Marker = Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(66,1), PF_A32B32G32R32F,
                FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV), TEXT("Minecraft.MovingLights"));
            WriteMotion(Graph, View, Marker);
        }
        Index = Graph.ConvertToExternalTexture(Marker);
        if (bHasMotion)
            Graph.UseExternalAccessMode(Marker, ERHIAccess::SRVMask);
        Uniforms.AtmosphereIrradianceTexture = Index->GetRHI();
        V.ViewUniformBuffer = TUniformBufferRef<FViewUniformShaderParameters>::CreateUniformBufferImmediate(Uniforms, UniformBuffer_SingleFrame);
        return;
    }
    if (!Tree || !NodeCount) return;
    // At low sun angles or for huge trees skip the projected index, never truncate the tree.
    const bool bIndex = Direction.Z > 0.12f && NodeCount <= 16383;
    FIntPoint Next = FIntPoint::ZeroValue;
    if (bIndex)
    {
        const FVector C = (View.ViewMatrices.GetViewOrigin() - Anchor) / double(BridgeWire::BlockSize);
        const FVector Plane = C - FVector(Direction) * (C.Z / Direction.Z);
        Next = FIntPoint(FMath::RoundToInt(Plane.X / 8.), FMath::RoundToInt(Plane.Y / 8.));
    }
    const int32 Side = DeepResolution();
    const int32 OldCapacity = PageCapacity;
    if (Sparse()) PlanSparse(Graph, View, Targets.DepthStencil.GetTexture());
    const int32 Extra = Sparse() ? 512 + PageCapacity * 128 : DeepOrigins.Num() * 12 * Side * Side;
    const bool Rebuild = !Index || Tile != Next ||
        (Sparse() ? OldCapacity != PageCapacity : BuiltOrigins.Num() != DeepOrigins.Num());
    FRDGTextureRef Tex = nullptr;
    if (Rebuild)
    {
        // Reserve the last row for motion, independent of cache page layout.
        // Two RGBA32F records/direction. Keep 1025 rows for the existing
        // sun table. No mode silently lowers the requested resolution.
        int32 Width = 512;
        while (1026 + Extra / Width > int32(GetMax2DTextureDimension())) Width *= 2;
        BuiltOrigins.Reset();
        UE_LOG(LogTemp,Verbose,TEXT("GlassAtlas frame=%llu side=%d slots=%d nodes=%u revision=%llu"),
            View.Family->FrameCounter,Side,DeepOrigins.Num(),NodeCount,TreeRevision);
        UE_LOG(LogTemp, Verbose, TEXT("Glass RGB sun nodes=%u projected=%d tile=%d,%d"), NodeCount, int32(bIndex), Next.X, Next.Y);
        Tile = Next;
        Tex = Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(Width, 1026 + Extra / Width), PF_A32B32G32R32F,
            FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV), TEXT("Minecraft.GlassSunIndex"));
        auto* Params = Graph.AllocParameters<FMcGlassIndexCS::FParameters>();
        Params->Tree = Graph.RegisterExternalTexture(CreateRenderTarget(Tree, TEXT("Minecraft.GlassTree")));
        Params->GlassNodeCount = NodeCount;
        Params->Corner = FVector2f(Next.X * 8.f - 16.f, Next.Y * 8.f - 16.f);
        Params->GlassDirection = FVector4f(Direction, bIndex ? 1.f : 0.f);
        const FVector3f High(Anchor);
        Params->AnchorHigh = FVector4f(High, 1.f / float(BridgeWire::BlockSize));
        Params->AnchorLow = FVector4f(FVector3f(Anchor - FVector(High)), 0.f);
        Params->GlassTint = FVector4f(Tint, ViewTag);
        Params->IndexMap = Graph.CreateUAV(Tex);
        TShaderMapRef<FMcGlassIndexCS> Shader(GetGlobalShaderMap(View.GetFeatureLevel()));
        Graph.AddPass(RDG_EVENT_NAME("Minecraft.GlassSunIndex"), Params, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
            [Shader, Params, bIndex](FRHICommandList& Cmd)
        {
            FComputeShaderUtils::Dispatch(Cmd, Shader, *Params, bIndex ? FIntVector(64,64,1) : FIntVector(1,1,1));
        });
        Index = Graph.ConvertToExternalTexture(Tex);
    }
    if (Extra)
    {
        if (!Tex) Tex = Graph.RegisterExternalTexture(Index);
        UpdateDeep(Graph,View,Tex,Rebuild);
    }
    if (Rebuild || bClearMotion || !MovingBounds.IsEmpty())
    {
        if (!Tex) Tex = Graph.RegisterExternalTexture(Index);
        WriteMotion(Graph, View, Tex);
    }
    if (Tex) Graph.UseExternalAccessMode(Tex, ERHIAccess::SRVMask);
    auto& Uniforms = *V.CachedViewUniformShaderParameters;
    Uniforms.AtmosphereTransmittanceTexture = Tree;
    Uniforms.AtmosphereIrradianceTexture = Index->GetRHI();
    V.ViewUniformBuffer = TUniformBufferRef<FViewUniformShaderParameters>::CreateUniformBufferImmediate(Uniforms, UniformBuffer_SingleFrame);
}

bool BridgeUseGlassDeferredLights()
{
    static const IConsoleVariable* Glass = IConsoleManager::Get().FindConsoleVariable(TEXT("mcue.Glass.Lighting"));
    static const bool Disabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassDisabled"));
    return !Disabled && Glass && Glass->GetInt() == 1 && FBridgeGlassSun::Enabled();
}

// A shared 16^3 macrogrid for finite segments. It is rebuilt only when the BVH
// changes, not per moving lamp. Branch zero's otherwise unused data texel
// points to the grid. A zero offset selects the exact tree for small scenes.
void FBridgeGlassSun::AppendSpatialIndex(TArray<FVector4f>& Data, int32 Count, int32 MaxRows)
{
    static const bool ForceTree = FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassForceTree"));
    constexpr int32 Dim = 16, Cells = Dim * Dim * Dim, Capacity = 32;
    if (Count <= 15 || ForceTree || Data.Num() + Cells > MaxRows * 512) return;
    const FVector3f Min(FMath::FloorToFloat(Data[0].X), FMath::FloorToFloat(Data[0].Y), FMath::FloorToFloat(Data[0].Z));
    const FVector3f Span = (FVector3f(Data[1]) - Min) / float(Dim);
    const FVector3f Step(FMath::Max(1.f, FMath::CeilToFloat(Span.X)), FMath::Max(1.f, FMath::CeilToFloat(Span.Y)),
        FMath::Max(1.f, FMath::CeilToFloat(Span.Z)));
    TArray<uint8> Sizes;
    TArray<uint32> Lists;
    Sizes.SetNumZeroed(Cells);
    Lists.SetNumUninitialized(Cells * Capacity);
    auto Cell = [](float V) { return FMath::Clamp(FMath::FloorToInt(V), 0, 15); };
    // Half-open boxes ending at an integer face do not occupy the next cell.
    auto LastCell = [](float V) { return FMath::Clamp(FMath::CeilToInt(V) - 1, 0, 15); };
    for (int32 Node = 1; Node < Count; ++Node)
    {
        if (Data[Node * 3 + 1].W < .5f) continue;
        const FVector3f A = (FVector3f(Data[Node * 3]) - Min) / Step;
        const FVector3f B = (FVector3f(Data[Node * 3 + 1]) - Min) / Step;
        for (int32 Z = Cell(A.Z); Z <= LastCell(B.Z); ++Z)
        for (int32 Y = Cell(A.Y); Y <= LastCell(B.Y); ++Y)
        for (int32 X = Cell(A.X); X <= LastCell(B.X); ++X)
        {
            const int32 I = X + Dim * (Y + Dim * Z);
            if (Sizes[I] < Capacity) Lists[I * Capacity + Sizes[I]++] = Node;
            else Sizes[I] = Capacity + 1;
        }
    }
    int32 Extra = Cells;
    for (uint8 Size : Sizes)
        if (Size <= Capacity) Extra += (Size + 3) / 4;
    const int32 Offset = Data.Num();
    if (Offset + Extra > MaxRows * 512) return;
    Data.SetNumZeroed(Align(Offset + Extra, 512));
    Data[2] = FVector4f(Step, float(Offset));
    int32 Write = Offset + Cells;
    for (int32 I = 0; I < Cells; ++I)
    {
        const int32 Size = Sizes[I];
        Data[Offset + I] = FVector4f(float(Write), float(Size), 0, 0);
        if (Size > Capacity) continue;
        for (int32 J = 0; J < Size; ++J)
            Data[Write + J / 4][J % 4] = float(Lists[I * Capacity + J]);
        Write += (Size + 3) / 4;
    }
    check(Write == Offset + Extra);
    UE_LOG(LogTemp, Verbose, TEXT("Glass finite grid nodes=%d texels=%d"), Count, Extra);
}

class FMcGlassEyePS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassEyePS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassEyePS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, GlassScene)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, GlassDepth)
        RENDER_TARGET_BINDING_SLOTS()
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcGlassEyePS, "/MinecraftUEViewer/Private/McGlassEye.usf", "GlassEyePS", SF_Pixel);

void FBridgeGlassSun::SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
    FPostProcessingPassDelegateArray& Callbacks, bool)
{
    // After raster diffuse lighting, before lens effects, tonemapping and the HUD.
    if (!bShadowOnly && Pass == EPostProcessingPass::BeforeDOF && View.bIsGameView && !View.bIsSceneCapture &&
        !View.bIsReflectionCapture && View.IsPerspectiveProjection() && !View.Family->EngineShowFlags.PathTracing)
        Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FBridgeGlassSun::FilterView));
}

FScreenPassTexture FBridgeGlassSun::FilterView(FRDGBuilder& Graph, const FSceneView& View,
    const FPostProcessMaterialInputs& Inputs)
{
    const auto Textures = Inputs.SceneTextures.SceneTextures;
    if (!Tree || !NodeCount || !Index || !Textures || !Textures->GetParameters()->SceneDepthTexture)
        return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
    const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
    FScreenPassRenderTarget Output = Inputs.OverrideOutput;
    if (!Output.IsValid())
        Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction, TEXT("Minecraft.GlassEye"));
    auto* Params = Graph.AllocParameters<FMcGlassEyePS::FParameters>();
    Params->View = View.ViewUniformBuffer;
    Params->GlassScene = Scene.Texture;
    Params->GlassDepth = Textures->GetParameters()->SceneDepthTexture;
    Params->RenderTargets[0] = Output.GetRenderTargetBinding();
    const auto* Map = GetGlobalShaderMap(View.GetFeatureLevel());
    FPixelShaderUtils::AddFullscreenPass(Graph, Map, RDG_EVENT_NAME("Minecraft.GlassEye"),
        TShaderMapRef<FMcGlassEyePS>(Map), Params, Output.ViewRect);
    return Output;
}
#endif
