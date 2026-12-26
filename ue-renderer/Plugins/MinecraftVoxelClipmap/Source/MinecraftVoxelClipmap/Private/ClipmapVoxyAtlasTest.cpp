#if WITH_DEV_AUTOMATION_TESTS

#include "ClipmapVoxyAtlas.h"
#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"
#include "UObject/StrongObjectPtr.h"

namespace MinecraftVoxelClipmap
{
namespace
{
class FClipmapVoxyAtlasTestCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FClipmapVoxyAtlasTestCS);
    SHADER_USE_PARAMETER_STRUCT(FClipmapVoxyAtlasTestCS, FGlobalShader);

    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, Atlas)
        SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, Results)
    END_SHADER_PARAMETER_STRUCT()

    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
    {
        return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM6);
    }
};

IMPLEMENT_GLOBAL_SHADER(FClipmapVoxyAtlasTestCS, "/Plugin/MinecraftVoxelClipmap/Private/ClipmapVoxyAtlasTest.usf",
    "ProbeClipmapVoxyAtlas", SF_Compute);

constexpr int32 ModelCount = 4;
constexpr int32 FaceCount = 6;
constexpr int32 SampleCount = ModelCount * FaceCount * VoxyAtlasMips;
constexpr int32 ResultCount = SampleCount * 3;
constexpr uint32 VoxyAtlasReadbackBytes = ResultCount * sizeof(uint32);

uint32 ProbePixel(uint32 Slot, uint32 Face, uint32 Mip, uint32 X, uint32 Y)
{
    return Slot | ((Face * 24 + X) << 8) | ((Mip * 40 + Y) << 16) | ((250u - Face * 20) << 24);
}

FClipmapVoxyAtlasTile MakeProbeModel(uint16 Slot)
{
    auto Pixels = MakeShared<TArray<uint8>, ESPMode::ThreadSafe>();
    Pixels->SetNumUninitialized(VoxyAtlasModelBytes);
    int32 Offset = 0;
    for (int32 Mip = 0; Mip < VoxyAtlasMips; ++Mip)
    {
        const int32 Edge = 16 >> Mip;
        const int32 Pitch = Edge * 3 * 4;
        for (int32 Face = 0; Face < FaceCount; ++Face)
        {
            const int32 FaceOffset = Offset + (Face & 1) * Edge * Pitch + (Face >> 1) * Edge * 4;
            for (int32 Y = 0; Y < Edge; ++Y)
            for (int32 X = 0; X < Edge; ++X)
            {
                uint32 Value = ProbePixel(Slot, Face, Mip, X, Y);
                if (Slot == 130 && Face == 0) Value = ((X ^ Y) & 1) ? 0xff00ff00u : 0x000000ffu;
                if (Slot == 130 && Face == 1) Value = 0x4000ff00u;
                FMemory::Memcpy(Pixels->GetData() + FaceOffset + Y * Pitch + X * 4, &Value, sizeof(Value));
            }
        }
        Offset += Pitch * Edge * 2;
    }
    return {Slot, MoveTemp(Pixels)};
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapVoxyAtlasGpuTest, "MinecraftVoxelClipmap.ExternalLod.VoxyNativeAtlasGpu",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FClipmapVoxyAtlasGpuTest::RunTest(const FString&)
{
    if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM6)
    {
        AddInfo(TEXT("The native atlas probe requires an SM6 render device."));
        return true;
    }
    const TStrongObjectPtr<UClipmapVoxyAtlas> Atlas(NewObject<UClipmapVoxyAtlas>());
    Atlas->Init();
    auto First = Atlas->Upload({MakeProbeModel(127), MakeProbeModel(126)});
    auto Second = Atlas->Upload({MakeProbeModel(128), MakeProbeModel(129), MakeProbeModel(130)});
    if (!TestTrue(TEXT("Original and growth uploads are accepted"), First.IsValid() && Second.IsValid())) return false;

    TArray<uint32> Results;
    FTextureResource* Resource = Atlas->GetResource();
    ENQUEUE_RENDER_COMMAND(ProbeClipmapVoxyAtlas)([Resource, &Results](FRHICommandListImmediate& Cmd)
    {
        FRDGBuilder Graph(Cmd);
        auto* Parameters = Graph.AllocParameters<FClipmapVoxyAtlasTestCS::FParameters>();
        Parameters->Atlas = RegisterExternalTexture(Graph, Resource->TextureRHI, TEXT("VoxyAtlasTest.Texture"));
        const auto Buffer = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), ResultCount),
            TEXT("VoxyAtlasTest.Results"));
        Parameters->Results = Graph.CreateUAV(Buffer);
        TShaderMapRef<FClipmapVoxyAtlasTestCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("ProbeClipmapVoxyAtlas"), Shader, Parameters,
            FIntVector(FMath::DivideAndRoundUp(SampleCount, 32), 1, 1));
        FRHIGPUBufferReadback Readback(TEXT("VoxyAtlasTest.Readback"));
        AddEnqueueCopyPass(Graph, &Readback, Buffer, VoxyAtlasReadbackBytes);
        Graph.Execute();
        Cmd.SubmitAndBlockUntilGPUIdle();
        if (Readback.IsReady())
        {
            Results.Append(static_cast<const uint32*>(Readback.Lock(VoxyAtlasReadbackBytes)), ResultCount);
            Readback.Unlock();
        }
    });
    First->Pump();
    Second->Pump();
    FlushRenderingCommands();
    if (!TestEqual(TEXT("Three probes per model, face and mip"), Results.Num(), ResultCount)) return false;
    for (int32 Index = 0; Index < SampleCount; ++Index)
    {
        const int32 Mip = Index % VoxyAtlasMips;
        const int32 Face = Index / VoxyAtlasMips % FaceCount;
        const int32 Slot = 126 + Index / (FaceCount * VoxyAtlasMips);
        const int32 Edge = 16 >> Mip;
        TestEqual(FString::Printf(TEXT("RGBA at model %d, face %d and mip %d"), Slot, Face, Mip),
            Results[Index * 3], ProbePixel(Slot, Face, Mip, Edge / 4, Edge * 3 / 4));
        TestEqual(FString::Printf(TEXT("Opaque corner at model %d, face %d and mip %d"), Slot, Face, Mip),
            Results[Index * 3 + 1], ProbePixel(Slot, Face, Mip, Edge - 1, 0) | 0xff000000u);
        TestEqual(TEXT("Subpixel cutout keeps its colour and coverage"), Results[Index * 3 + 2],
            (Face & 1) ? 0x4000ff00u : 0x8000ff00u);
    }
    TestTrue(TEXT("Original texture GPU fence completed"), First->GetState() == FClipmapVoxyAtlasReceipt::EState::Ready);
    TestTrue(TEXT("Grown texture GPU fence completed"), Second->GetState() == FClipmapVoxyAtlasReceipt::EState::Ready);
    return !HasAnyErrors();
}
}

#endif
