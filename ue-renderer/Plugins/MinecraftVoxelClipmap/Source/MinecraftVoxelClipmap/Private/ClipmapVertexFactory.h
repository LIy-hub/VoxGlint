#pragma once

#include "VertexFactory.h"

namespace MinecraftVoxelClipmap
{
inline constexpr uint8 PackedVertexStride = 2 * sizeof(uint32);

class FClipmapVertexFactory final : public FVertexFactory
{
    DECLARE_VERTEX_FACTORY_TYPE(FClipmapVertexFactory);

public:
    FClipmapVertexFactory(ERHIFeatureLevel::Type FeatureLevel, const FVertexBuffer& InBuffer)
        : FVertexFactory(FeatureLevel), Buffer(InBuffer) {}

    static bool ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters);
    static void ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters,
        FShaderCompilerEnvironment& Environment);
    static void ValidateCompiledResult(const FVertexFactoryType* Type, EShaderPlatform Platform,
        const FShaderParameterMap& Parameters, TArray<FString>& Errors);
    static void GetPSOPrecacheVertexFetchElements(EVertexInputStreamType Stream, FVertexDeclarationElementList& Elements);

    void InitRHI(FRHICommandListBase& RHICmdList) override;

private:
    const FVertexBuffer& Buffer;
};

struct FClipmapQuadDraw
{
    FRHIShaderResourceView* Quads;
    FRHIShaderResourceView* Bricks;
    FRHIShaderResourceView* Materials;
    FRHIShaderResourceView* Ring0FaceLut;
    FRHIShaderResourceView* BlockLight;
    FIntVector4 OriginAndBrick;
    FRHIShaderResourceView* VisibleBlocks = nullptr;
    uint32 FirstBlock = 0;
};

class FClipmapQuadVertexFactory final : public FVertexFactory
{
    DECLARE_VERTEX_FACTORY_TYPE(FClipmapQuadVertexFactory);

public:
    explicit FClipmapQuadVertexFactory(ERHIFeatureLevel::Type FeatureLevel) : FVertexFactory(FeatureLevel) {}

    static bool ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters);
    static void ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters,
        FShaderCompilerEnvironment& Environment);
    static void ValidateCompiledResult(const FVertexFactoryType* Type, EShaderPlatform Platform,
        const FShaderParameterMap& Parameters, TArray<FString>& Errors);
    static void GetPSOPrecacheVertexFetchElements(EVertexInputStreamType Stream, FVertexDeclarationElementList& Elements);

    void InitRHI(FRHICommandListBase& RHICmdList) override;
};
}
