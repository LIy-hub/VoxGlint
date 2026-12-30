#if WITH_DEV_AUTOMATION_TESTS

#include "ClipmapShaderPlatform.h"
#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "ShaderParameterStruct.h"

namespace
{
bool SupportsHandoffTest(EShaderPlatform Platform)
{
    return MinecraftVoxelClipmap::SupportsBuiltinClipmap(Platform)
        || IsFeatureLevelSupported(Platform, ERHIFeatureLevel::SM6);
}

class FWaterHandoffTestCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FWaterHandoffTestCS);
    SHADER_USE_PARAMETER_STRUCT(FWaterHandoffTestCS, FGlobalShader);

    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, LoadedSections)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Samples)
        SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, Weights)
        SHADER_PARAMETER(uint32, SampleCount)
    END_SHADER_PARAMETER_STRUCT()

    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
    {
        return SupportsHandoffTest(Parameters.Platform);
    }
};

IMPLEMENT_GLOBAL_SHADER(FWaterHandoffTestCS, "/MinecraftUEViewer/Private/McWaterHandoffTest.usf", "MainCS", SF_Compute);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterHandoffTest, "MinecraftUEViewer.Water.LoadedSectionGeometryHandoff",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterHandoffTest::RunTest(const FString&)
{
    if (GUsingNullRHI || !SupportsHandoffTest(GMaxRHIShaderPlatform))
    {
        AddInfo(TEXT("The handoff shader probe requires desktop Metal or an SM6 render device."));
        return true;
    }

    constexpr int32 Edge = 4;
    constexpr uint32 Lower = 1u << 20;
    constexpr uint32 Upper = 1u << 21;
    constexpr uint32 Highest = 1u << 31;
    constexpr float LowerTop = 320.875f;
    constexpr float UpperTop = 336.875f;
    const struct
    {
        const TCHAR* Name;
        FVector4f Sample;
        float Weight;
    } Cases[] = {
        {TEXT("Without clipmap, preserve displacement"), FVector4f(32, 24, LowerTop, 0), 1},
        {TEXT("A missing water layer anchors the shared edge"), FVector4f(32, 24, LowerTop, Edge), 0},
        {TEXT("Halfway through the blend"), FVector4f(30, 24, LowerTop, Edge), 0.5f},
        {TEXT("Displacement is intact past the blend"), FVector4f(28, 24, LowerTop, Edge), 1},
        {TEXT("Loaded neighbor preserves displacement across an internal edge"), FVector4f(16, 24, LowerTop, Edge), 1},
        {TEXT("A vertex on an exact section ceiling belongs to the section below"), FVector4f(32, 24, 336, Edge), 0},
        {TEXT("The same neighbor can own the water one section above"), FVector4f(32, 24, UpperTop, Edge), 1},
        {TEXT("A missing diagonal anchors a shared corner"), FVector4f(32, 32, UpperTop, Edge), 0},
        {TEXT("Diagonal blend with both cardinal neighbors present"), FVector4f(30, 30, UpperTop, Edge), 0.5f},
        {TEXT("Sampler bounds at the first texel"), FVector4f(0, 24, LowerTop, Edge), 0},
        {TEXT("Bit 31 is read from the alpha byte"), FVector4f(16, 24, 496.875f, Edge), 1},
    };

    TStaticArray<uint32, Edge * Edge> Mask(InPlace, Lower | Upper | Highest);
    Mask[2 + Edge] = Upper | Highest;
    Mask[2 + Edge * 2] = Lower | Highest;
    TArray<FVector4f> Samples;
    for (const auto& Case : Cases) Samples.Add(Case.Sample);

    TArray<float> Weights;
    ENQUEUE_RENDER_COMMAND(TestWaterHandoff)([&Weights, Samples = MoveTemp(Samples), Mask](FRHICommandListImmediate& RHICmdList)
    {
        const FTextureRHIRef Texture = RHICmdList.CreateTexture(FRHITextureCreateDesc::Create2D(
            TEXT("WaterHandoffTest.LoadedSections"), Edge, Edge, PF_R8G8B8A8).SetFlags(ETextureCreateFlags::ShaderResource)
            .SetInitialState(ERHIAccess::SRVMask));
        const FUpdateTextureRegion2D Region(0, 0, 0, 0, Edge, Edge);
        RHICmdList.UpdateTexture2D(Texture, 0, Region, Edge * sizeof(uint32), reinterpret_cast<const uint8*>(Mask.GetData()));

        FRDGBuilder Graph(RHICmdList);
        auto* Parameters = Graph.AllocParameters<FWaterHandoffTestCS::FParameters>();
        const FRDGBufferRef Output = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(float), Samples.Num()),
            TEXT("WaterHandoffTest.Weights"));
        Parameters->LoadedSections = RegisterExternalTexture(Graph, Texture, TEXT("WaterHandoffTest.LoadedSections"));
        Parameters->Samples = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("WaterHandoffTest.Samples"), Samples));
        Parameters->Weights = Graph.CreateUAV(Output);
        Parameters->SampleCount = uint32(Samples.Num());
        TShaderMapRef<FWaterHandoffTestCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("TestWaterHandoff"), Shader, Parameters,
            FIntVector(FMath::DivideAndRoundUp(Samples.Num(), 16), 1, 1));
        FRHIGPUBufferReadback Readback(TEXT("WaterHandoffTest.Readback"));
        const uint32 Bytes = Samples.Num() * sizeof(float);
        AddEnqueueCopyPass(Graph, &Readback, Output, Bytes);
        Graph.Execute();
        RHICmdList.SubmitAndBlockUntilGPUIdle();
        if (Readback.IsReady())
        {
            Weights.Append(static_cast<const float*>(Readback.Lock(Bytes)), Samples.Num());
            Readback.Unlock();
        }
    });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("GPU handoff weight count"), Weights.Num(), int32(UE_ARRAY_COUNT(Cases)))) return false;
    for (int32 Index = 0; Index < Weights.Num(); ++Index)
        TestEqual(Cases[Index].Name, Weights[Index], Cases[Index].Weight);
    return true;
}

#endif
