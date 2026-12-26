#pragma once

#include "BridgeVoxelData.h"
#include "GlobalShader.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"
#include "SceneRenderTargetParameters.h"
#include "SceneView.h"
#include "ShaderParameterStruct.h"

BEGIN_SHADER_PARAMETER_STRUCT(FMcVoxelGrid, )
    SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, VoxelCells)
    SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, VoxelPages)
    SHADER_PARAMETER(FIntVector, GridMin)
END_SHADER_PARAMETER_STRUCT()

// Render thread. The camera can advance several ticks without drawing a view.
// Merge updates by physical slot until the next graph consumes them.
class FMcVoxelPagePool
{
public:
    bool IsReady() const { return Pages || !Window.Pages.IsEmpty(); }
    int32 Resident() const { return Window.Resident; }
    void Receive(BridgeVoxel::FWindowUpdate&& Delta);
    void Upload(FRDGBuilder& Graph, FMcVoxelGrid& Grid);

private:
    BridgeVoxel::FWindowUpdate Window;
    TRefCountPtr<FRDGPooledBuffer> Cells, Pages;
};

BEGIN_SHADER_PARAMETER_STRUCT(FMcVoxelLight, )
    SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelGrid, Grid)
    SHADER_PARAMETER(FVector3f, SkyLightRGB)
    SHADER_PARAMETER(FVector3f, SunLightRGB)
    SHADER_PARAMETER(FVector3f, ToSunMC)
    SHADER_PARAMETER(FIntVector, ProbeMin)
    SHADER_PARAMETER(float, EmissionGain)
    SHADER_PARAMETER(uint32, Sequence)
    SHADER_PARAMETER(uint32, MaxDistance)
END_SHADER_PARAMETER_STRUCT()

BEGIN_SHADER_PARAMETER_STRUCT(FMcVoxelView, )
    SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
    SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
    SHADER_PARAMETER(FIntPoint, PixelMin)
    SHADER_PARAMETER(FIntPoint, PixelSize)
    SHADER_PARAMETER(FIntPoint, WorkSize)
    SHADER_PARAMETER(int32, PixelStep)
END_SHADER_PARAMETER_STRUCT()

BEGIN_SHADER_PARAMETER_STRUCT(FMcVoxelSignal, )
    SHADER_PARAMETER_RDG_TEXTURE(Texture2D, InGeo)
    SHADER_PARAMETER_RDG_TEXTURE(Texture2D, InDiffuse)
    SHADER_PARAMETER_RDG_TEXTURE(Texture2D, InSpecular)
END_SHADER_PARAMETER_STRUCT()

// A perspective ray at unit linear depth is affine in work-pixel coordinates.
BEGIN_SHADER_PARAMETER_STRUCT(FMcVoxelRays, )
    SHADER_PARAMETER(FVector3f, Ray00)
    SHADER_PARAMETER(FVector3f, RayDx)
    SHADER_PARAMETER(FVector3f, RayDy)
    SHADER_PARAMETER(FVector2f, LastSample)
END_SHADER_PARAMETER_STRUCT()

class FMcVoxelIrradianceCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcVoxelIrradianceCS);
    SHADER_USE_PARAMETER_STRUCT(FMcVoxelIrradianceCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelLight, Light)
        SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint4>, ProbeOutput)
        SHADER_PARAMETER(uint32, ProbePeriod)
        SHADER_PARAMETER(uint32, ProbeRays)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};

class FMcVoxelTraceCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcVoxelTraceCS);
    SHADER_USE_PARAMETER_STRUCT(FMcVoxelTraceCS, FGlobalShader);
    class FPerHitBounce : SHADER_PERMUTATION_BOOL("MC_VOXEL_PER_HIT");
    class FGlossyReference : SHADER_PERMUTATION_BOOL("MC_VOXEL_GLOSSY_REFERENCE");
    using FPermutationDomain = TShaderPermutationDomain<FPerHitBounce, FGlossyReference>;
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelView, Screen)
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelLight, Light)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Probes)
        SHADER_PARAMETER(FVector3f, CameraInGrid)
        SHADER_PARAMETER(float, FarSkyVisibility)
        SHADER_PARAMETER(float, ReflectionLimit)
        SHADER_PARAMETER(uint32, DiffuseRays)
        SHADER_PARAMETER(uint32, UseCache)
        SHADER_PARAMETER(uint32, LastSequence)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutDiffuse)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutSpecular)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutGeo)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutReproject)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        const FPermutationDomain Mode(P.PermutationId);
        if (Mode.Get<FPerHitBounce>() && Mode.Get<FGlossyReference>()) return false;
#if UE_BUILD_SHIPPING
        if (Mode.Get<FPerHitBounce>() || Mode.Get<FGlossyReference>()) return false;
#endif
        return FMcVoxelIrradianceCS::ShouldCompilePermutation(P);
    }
};

class FMcVoxelTemporalCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcVoxelTemporalCS);
    SHADER_USE_PARAMETER_STRUCT(FMcVoxelTemporalCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelSignal, Input)
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelRays, Rays)
        SHADER_PARAMETER(FVector3f, PrevRay00)
        SHADER_PARAMETER(FVector3f, PrevRayDx)
        SHADER_PARAMETER(FVector3f, PrevRayDy)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, Reproject)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PrevGeo)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PrevDiffuse)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PrevSpecular)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PrevMoments)
        SHADER_PARAMETER(FIntPoint, WorkSize)
        SHADER_PARAMETER(FVector2f, HistoryLimit)
        SHADER_PARAMETER(uint32, HistoryValid)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutDiffuse)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutSpecular)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutMoments)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return FMcVoxelIrradianceCS::ShouldCompilePermutation(P);
    }
};

class FMcVoxelSpatialCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcVoxelSpatialCS);
    SHADER_USE_PARAMETER_STRUCT(FMcVoxelSpatialCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelSignal, Input)
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelRays, Rays)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, Moments)
        SHADER_PARAMETER(FIntPoint, WorkSize)
        SHADER_PARAMETER(int32, FilterStep)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutDiffuse)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutSpecular)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return FMcVoxelIrradianceCS::ShouldCompilePermutation(P);
    }
};

class FMcVoxelCompositePS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcVoxelCompositePS);
    SHADER_USE_PARAMETER_STRUCT(FMcVoxelCompositePS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelView, Screen)
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelSignal, Input)
        SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelRays, Rays)
        SHADER_PARAMETER(FVector3f, SkyLightRGB)
        SHADER_PARAMETER(float, FarSkyVisibility)
        SHADER_PARAMETER(float, ReflectionLimit)
        SHADER_PARAMETER(float, IndirectScale)
        SHADER_PARAMETER(uint32, DebugMode)
        RENDER_TARGET_BINDING_SLOTS()
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return FMcVoxelIrradianceCS::ShouldCompilePermutation(P);
    }
};
