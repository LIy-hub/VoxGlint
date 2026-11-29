#include "ClipmapVertexFactory.h"

#include "LocalVertexFactory.h"
#include "MeshDrawShaderBindings.h"
#include "MeshMaterialShader.h"

namespace MinecraftVoxelClipmap
{
namespace
{
// The shared LocalVF shader code uses the UV count. All other bindings are unused by
// the packed factory. One uniform buffer serves every tile, including cached draws.
class FClipmapLocalUniform : public FRenderResource
{
public:
    TUniformBufferRef<FLocalVertexFactoryUniformShaderParameters> Uniform;

    void InitRHI(FRHICommandListBase& RHICmdList) override
    {
        FLocalVertexFactoryUniformShaderParameters Data{};
        Data.VertexFetch_Parameters = FIntVector4(0, 3, 0, 0);
        Data.InstanceDitherParameters = MakeNullLocalVertexFactoryInstanceDitherParameters();
        Data.VertexFetch_TexCoordBuffer = GNullVertexBuffer.VertexBufferSRV;
        Data.VertexFetch_PositionBuffer = GNullVertexBuffer.VertexBufferSRV;
        Data.VertexFetch_PreSkinPositionBuffer = GNullVertexBuffer.VertexBufferSRV;
        Data.VertexFetch_PackedTangentsBuffer = GNullColorVertexBuffer.VertexBufferSRV;
        Data.VertexFetch_ColorComponentsBuffer = GNullColorVertexBuffer.VertexBufferSRV;
        Uniform = TUniformBufferRef<FLocalVertexFactoryUniformShaderParameters>::CreateUniformBufferImmediate(
            Data, UniformBuffer_MultiFrame);
    }

    void ReleaseRHI() override { Uniform.SafeRelease(); }
};

TGlobalResource<FClipmapLocalUniform> GClipmapLocalUniform;
}

bool FClipmapVertexFactory::ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters)
{
    const FMaterialShaderParameters& Material = Parameters.MaterialParameters;
    const bool bSupportedBlend = Material.BlendMode == BLEND_Opaque || Material.BlendMode == BLEND_Masked
        || (Material.BlendMode == BLEND_Translucent && Material.ShadingModels.HasOnlyShadingModel(MSM_Unlit));
    return Parameters.Platform == SP_PCD3D_SM6
        && (Material.bIsSpecialEngineMaterial
            || (Material.MaterialDomain == MD_Surface && bSupportedBlend && Material.bIsUsedWithStaticMesh));
}

void FClipmapVertexFactory::ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters,
    FShaderCompilerEnvironment& Environment)
{
    Environment.SetDefine(TEXT("MANUAL_VERTEX_FETCH"), 0);
    Environment.SetDefine(TEXT("VF_SUPPORTS_SPEEDTREE_WIND"), 0);
    FLocalVertexFactory::ModifyCompilationEnvironment(Parameters, Environment);
}

void FClipmapVertexFactory::ValidateCompiledResult(const FVertexFactoryType* Type, EShaderPlatform Platform,
    const FShaderParameterMap& Parameters, TArray<FString>& Errors)
{
    FLocalVertexFactory::ValidateCompiledResult(Type, Platform, Parameters, Errors);
}

void FClipmapVertexFactory::GetPSOPrecacheVertexFetchElements(EVertexInputStreamType Stream, FVertexDeclarationElementList& Elements)
{
    const bool bFull = Stream == EVertexInputStreamType::Default;
    Elements.Add(FVertexElement(0, 0, VET_UInt, 0, PackedVertexStride, false));
    if (bFull)
    {
        Elements.Add(FVertexElement(0, sizeof(uint32), VET_UInt, 1, PackedVertexStride, false));
    }
    if (UseGPUScene(GMaxRHIShaderPlatform))
    {
        Elements.Add(FVertexElement(1, 0, VET_UInt, bFull ? 13 : 1, 0, true));
    }
}

void FClipmapVertexFactory::InitRHI(FRHICommandListBase& RHICmdList)
{
    const FVertexStreamComponent Word0(&Buffer, 0, PackedVertexStride, VET_UInt);
    const FVertexStreamComponent Word1(&Buffer, sizeof(uint32), PackedVertexStride, VET_UInt);
    FVertexDeclarationElementList Elements;
    Elements.Add(AccessStreamComponent(Word0, 0));
    Elements.Add(AccessStreamComponent(Word1, 1));
    AddPrimitiveIdStreamElement(EVertexInputStreamType::Default, Elements, 13, 13);
    InitDeclaration(Elements);

    // Depth and shadow depth both derive position (and, if needed, normal) from Word0.
    for (EVertexInputStreamType Stream : {EVertexInputStreamType::PositionOnly, EVertexInputStreamType::PositionAndNormalOnly})
    {
        FVertexDeclarationElementList DepthElements;
        DepthElements.Add(AccessStreamComponent(Word0, 0, Stream));
        AddPrimitiveIdStreamElement(Stream, DepthElements, 1, 1);
        InitDeclaration(DepthElements, Stream);
    }
}

class FClipmapVertexFactoryParameters final : public FVertexFactoryShaderParameters
{
    DECLARE_TYPE_LAYOUT(FClipmapVertexFactoryParameters, NonVirtual);

public:
    void Bind(const FShaderParameterMap& ParameterMap)
    {
        LocalUniform.Bind(ParameterMap, TEXT("LocalVF"));
    }

    void GetElementShaderBindings(const FSceneInterface*, const FSceneView*, const FMeshMaterialShader*,
        EVertexInputStreamType, ERHIFeatureLevel::Type, const FVertexFactory*, const FMeshBatchElement&,
        FMeshDrawSingleShaderBindings& Bindings, FVertexInputStreamArray&) const
    {
        Bindings.Add(LocalUniform, GClipmapLocalUniform.Uniform.GetReference());
    }

private:
    LAYOUT_FIELD(FShaderUniformBufferParameter, LocalUniform);
};

IMPLEMENT_TYPE_LAYOUT(FClipmapVertexFactoryParameters);
IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FClipmapVertexFactory, SF_Vertex, FClipmapVertexFactoryParameters);
IMPLEMENT_VERTEX_FACTORY_TYPE(FClipmapVertexFactory, "/Plugin/MinecraftVoxelClipmap/Private/ClipmapVertexFactory.ush",
    EVertexFactoryFlags::UsedWithMaterials | EVertexFactoryFlags::SupportsDynamicLighting |
    EVertexFactoryFlags::SupportsPrecisePrevWorldPos | EVertexFactoryFlags::SupportsPositionOnly |
    EVertexFactoryFlags::SupportsCachingMeshDrawCommands | EVertexFactoryFlags::SupportsPrimitiveIdStream |
    EVertexFactoryFlags::SupportsPSOPrecaching);
}
