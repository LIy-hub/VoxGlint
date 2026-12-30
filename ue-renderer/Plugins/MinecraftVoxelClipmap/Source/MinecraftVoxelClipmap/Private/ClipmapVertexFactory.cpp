#include "ClipmapVertexFactory.h"

#include "ClipmapShaderPlatform.h"
#include "LocalVertexFactory.h"
#include "MaterialDomain.h"
#include "MeshBatch.h"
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
    explicit FClipmapLocalUniform(int32 InTextureCoordinates) : TextureCoordinates(InTextureCoordinates) {}

    TUniformBufferRef<FLocalVertexFactoryUniformShaderParameters> Uniform;

    void InitRHI(FRHICommandListBase& RHICmdList) override
    {
        FLocalVertexFactoryUniformShaderParameters Data{};
        Data.VertexFetch_Parameters = FIntVector4(0, TextureCoordinates, 0, 0);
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

private:
    const int32 TextureCoordinates;
};

TGlobalResource<FClipmapLocalUniform> GClipmapLocalUniform(7);
TGlobalResource<FClipmapLocalUniform> GClipmapQuadLocalUniform(8);
}

bool FClipmapVertexFactory::ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters)
{
    if (!SupportsBuiltinClipmap(Parameters.Platform)) return false;
    const FMaterialShaderParameters& Material = Parameters.MaterialParameters;
    if (Material.bIsSpecialEngineMaterial) return true;
    if (Material.MaterialDomain != MD_Surface || !Material.bIsUsedWithStaticMesh) return false;

    // Built-in rings reject WPO in MatchesSurfaceMaterial. Avoid compiling both
    // packed factories for near water and moving foliage during Metal startup.
    // Only the D3D external provider also draws translucent model pages.
    const bool bExternalModels = Parameters.Platform == SP_PCD3D_SM6;
    // Keep Metal in sync with the built-in terrain, edge and water graphs.
    // Static mesh usage alone would also compile sky and hand materials.
    if (!bExternalModels && (Material.bHasVertexPositionOffsetConnected ||
        !(Material.ShadingModels.HasOnlyShadingModel(MSM_ClearCoat) ||
          Material.ShadingModels.HasOnlyShadingModel(MSM_SingleLayerWater)))) return false;
    return Material.BlendMode == BLEND_Opaque || Material.BlendMode == BLEND_Masked
        || (bExternalModels && Material.BlendMode == BLEND_Translucent && Material.ShadingModels.HasOnlyShadingModel(MSM_Unlit));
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
    Elements.Add(FVertexElement(0, sizeof(uint32), VET_UInt, bFull ? 1 : 2, PackedVertexStride, false));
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

    // Depth and shadow depth must apply the same saved water offsets as the base pass.
    for (EVertexInputStreamType Stream : {EVertexInputStreamType::PositionOnly, EVertexInputStreamType::PositionAndNormalOnly})
    {
        FVertexDeclarationElementList DepthElements;
        DepthElements.Add(AccessStreamComponent(Word0, 0, Stream));
        DepthElements.Add(AccessStreamComponent(Word1, 2, Stream));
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
}

using MinecraftVoxelClipmap::FClipmapVertexFactory;
using MinecraftVoxelClipmap::FClipmapVertexFactoryParameters;
IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FClipmapVertexFactory, SF_Vertex, FClipmapVertexFactoryParameters);

namespace MinecraftVoxelClipmap
{
IMPLEMENT_VERTEX_FACTORY_TYPE(FClipmapVertexFactory, "/Plugin/MinecraftVoxelClipmap/Private/ClipmapVertexFactory.ush",
    EVertexFactoryFlags::UsedWithMaterials | EVertexFactoryFlags::SupportsDynamicLighting |
    EVertexFactoryFlags::SupportsPrecisePrevWorldPos | EVertexFactoryFlags::SupportsPositionOnly |
    EVertexFactoryFlags::SupportsCachingMeshDrawCommands | EVertexFactoryFlags::SupportsPrimitiveIdStream |
    EVertexFactoryFlags::SupportsPSOPrecaching);

bool FClipmapQuadVertexFactory::ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters)
{
    return FClipmapVertexFactory::ShouldCompilePermutation(Parameters);
}

void FClipmapQuadVertexFactory::ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters,
    FShaderCompilerEnvironment& Environment)
{
    FClipmapVertexFactory::ModifyCompilationEnvironment(Parameters, Environment);
}

void FClipmapQuadVertexFactory::ValidateCompiledResult(const FVertexFactoryType* Type, EShaderPlatform Platform,
    const FShaderParameterMap& Parameters, TArray<FString>& Errors)
{
    FClipmapVertexFactory::ValidateCompiledResult(Type, Platform, Parameters, Errors);
}

void FClipmapQuadVertexFactory::GetPSOPrecacheVertexFetchElements(EVertexInputStreamType Stream,
    FVertexDeclarationElementList& Elements)
{
    if (UseGPUScene(GMaxRHIShaderPlatform))
    {
        Elements.Add(FVertexElement(0, 0, VET_UInt, Stream == EVertexInputStreamType::Default ? 13 : 1, 0, true));
    }
}

void FClipmapQuadVertexFactory::InitRHI(FRHICommandListBase& RHICmdList)
{
    for (EVertexInputStreamType Stream : {EVertexInputStreamType::Default, EVertexInputStreamType::PositionOnly,
        EVertexInputStreamType::PositionAndNormalOnly})
    {
        FVertexDeclarationElementList Elements;
        const uint8 Attribute = Stream == EVertexInputStreamType::Default ? 13 : 1;
        AddPrimitiveIdStreamElement(Stream, Elements, Attribute, Attribute);
        InitDeclaration(Elements, Stream);
    }
}

class FClipmapQuadVertexFactoryParameters final : public FVertexFactoryShaderParameters
{
    DECLARE_TYPE_LAYOUT(FClipmapQuadVertexFactoryParameters, NonVirtual);

public:
    void Bind(const FShaderParameterMap& ParameterMap)
    {
        LocalUniform.Bind(ParameterMap, TEXT("LocalVF"));
        Quads.Bind(ParameterMap, TEXT("ClipmapQuadBuffer"));
        Bricks.Bind(ParameterMap, TEXT("ClipmapBrickMetadata"));
        Materials.Bind(ParameterMap, TEXT("ClipmapMaterialLut"));
        Ring0FaceLut.Bind(ParameterMap, TEXT("ClipmapRing0FaceLut"));
        BlockLight.Bind(ParameterMap, TEXT("ClipmapBlockLightBuffer"));
        OriginAndBrick.Bind(ParameterMap, TEXT("ClipmapOriginAndBrick"));
        VisibleBlocks.Bind(ParameterMap, TEXT("ClipmapVisibleBlocks"));
        FirstBlock.Bind(ParameterMap, TEXT("ClipmapFirstVisibleBlock"));
    }

    void GetElementShaderBindings(const FSceneInterface*, const FSceneView*, const FMeshMaterialShader*,
        EVertexInputStreamType, ERHIFeatureLevel::Type, const FVertexFactory*, const FMeshBatchElement& Element,
        FMeshDrawSingleShaderBindings& Bindings, FVertexInputStreamArray&) const
    {
        const auto& Draw = *static_cast<const FClipmapQuadDraw*>(Element.UserData);
        Bindings.Add(LocalUniform, GClipmapQuadLocalUniform.Uniform.GetReference());
        Bindings.Add(Quads, Draw.Quads);
        Bindings.Add(Bricks, Draw.Bricks);
        Bindings.Add(Materials, Draw.Materials);
        Bindings.Add(Ring0FaceLut, Draw.Ring0FaceLut);
        Bindings.Add(BlockLight, Draw.BlockLight);
        Bindings.Add(OriginAndBrick, Draw.OriginAndBrick);
        Bindings.Add(VisibleBlocks, Draw.VisibleBlocks);
        Bindings.Add(FirstBlock, Draw.FirstBlock);
    }

private:
    LAYOUT_FIELD(FShaderUniformBufferParameter, LocalUniform);
    LAYOUT_FIELD(FShaderResourceParameter, Quads);
    LAYOUT_FIELD(FShaderResourceParameter, Bricks);
    LAYOUT_FIELD(FShaderResourceParameter, Materials);
    LAYOUT_FIELD(FShaderResourceParameter, Ring0FaceLut);
    LAYOUT_FIELD(FShaderResourceParameter, BlockLight);
    LAYOUT_FIELD(FShaderParameter, OriginAndBrick);
    LAYOUT_FIELD(FShaderResourceParameter, VisibleBlocks);
    LAYOUT_FIELD(FShaderParameter, FirstBlock);
};

IMPLEMENT_TYPE_LAYOUT(FClipmapQuadVertexFactoryParameters);
}

using MinecraftVoxelClipmap::FClipmapQuadVertexFactory;
using MinecraftVoxelClipmap::FClipmapQuadVertexFactoryParameters;
IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FClipmapQuadVertexFactory, SF_Vertex, FClipmapQuadVertexFactoryParameters);

namespace MinecraftVoxelClipmap
{
IMPLEMENT_VERTEX_FACTORY_TYPE(FClipmapQuadVertexFactory, "/Plugin/MinecraftVoxelClipmap/Private/ClipmapQuadVertexFactory.ush",
    EVertexFactoryFlags::UsedWithMaterials | EVertexFactoryFlags::SupportsDynamicLighting |
    EVertexFactoryFlags::SupportsPrecisePrevWorldPos | EVertexFactoryFlags::SupportsPositionOnly |
    EVertexFactoryFlags::SupportsPrimitiveIdStream | EVertexFactoryFlags::SupportsPSOPrecaching);
}
