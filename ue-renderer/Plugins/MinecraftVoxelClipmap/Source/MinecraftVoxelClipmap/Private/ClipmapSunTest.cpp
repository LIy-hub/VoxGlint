#if WITH_DEV_AUTOMATION_TESTS

#include "ClipmapSunOcclusion.h"
#include "ClipmapExternalLodData.h"
#include "Engine/Texture2D.h"
#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"

namespace MinecraftVoxelClipmap
{
namespace
{
class FClipmapSunTestCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FClipmapSunTestCS);
    SHADER_USE_PARAMETER_STRUCT(FClipmapSunTestCS, FGlobalShader);

    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, Heights)
        SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float>, Visibility)
    END_SHADER_PARAMETER_STRUCT()

    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
    {
        return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM6);
    }
};

IMPLEMENT_GLOBAL_SHADER(FClipmapSunTestCS, "/Plugin/MinecraftVoxelClipmap/Private/ClipmapSunTest.usf",
    "ProbeClipmapSun", SF_Compute);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapSunTest, "MinecraftVoxelClipmap.Lighting.DirectionalTerrain",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FClipmapSunTest::RunTest(const FString&)
{
    FTileMesh Mesh;
    Mesh.Origin = FIntVector(0, 60, 0);
    Mesh.Packed = MakeUnique<FPackedTileMesh>();
    auto& Packed = *Mesh.Packed;
    Packed.Quads.Add(FPackedClipmapQuad::Pack({0, 3, 0}, 32, 32, EFace::PositiveY, 15, 0, 0, 255));
    Packed.Quads.Add(FPackedClipmapQuad::Pack({6, 15, 0}, 4, 2, EFace::PositiveY, 15, 0, 0, 255));
    Packed.Quads.Add(FPackedClipmapQuad::Pack({0, 31, 0}, 32, 32, EFace::PositiveY, 15, 0, 0, 255));
    Packed.Bricks.Add({{Mesh.Origin, 1}, FBox3f(ForceInit), 0, 2, EChannel::Solid});
    Packed.Bricks.Add({{Mesh.Origin, 1}, FBox3f(ForceInit), 2, 1, EChannel::Water});
    auto Tile = FClipmapSunTile::FromMesh(Mesh);
    if (!TestTrue(TEXT("Top surfaces retained"), Tile.IsValid())) return false;
    TestEqual(TEXT("No water caster"), int32(Tile->Tops[0]), 64 * 4);
    TestEqual(TEXT("Ridge top"), int32(Tile->Tops[3]), 76 * 4);
    TestEqual(TEXT("Span V is X"), int32(Tile->Tops[4]), 64 * 4);
    TestEqual(TEXT("Span U is Z"), int32(Tile->Tops[19]), 76 * 4);

    // A split edge, two shared corners, and an unrelated skirt vertex in the
    // middle of the vertex array defeat consecutive-four-vertex decoding.
    FTileMesh Legacy;
    Legacy.Origin = FIntVector(-32, 60, -32);
    const uint32 Top = (uint32(EFace::PositiveY) << 18) | (4u << 6);
    Legacy.Solid.VertexWords = {
        Top, 0, Top | 2u, 0, Top | 30u | (30u << 12) | VertexSkirt, 0, Top | (2u << 12), 0,
        Top | 2u | (2u << 12), 0, Top | (1u << 27), 0, Top | 4u, 0, Top | 4u | (2u << 12), 0
    };
    Legacy.Solid.Indices = {0, 3, 5, 5, 3, 4, 5, 4, 1, 1, 4, 7, 1, 7, 6, 0, 3, 2};
    Legacy.Solid.SurfaceIndexCount = 15;
    const auto Indexed = FClipmapSunTile::FromMesh(Legacy);
    if (!TestTrue(TEXT("Legacy indexed top retained"), Indexed.IsValid())) return false;
    TestEqual(TEXT("Split top"), int32(Indexed->Tops[0]), 64 * 4);
    TestEqual(TEXT("Adjacent top shares vertices"), int32(Indexed->Tops[1]), 64 * 4);
    TestEqual(TEXT("No caster beyond the indexed surfaces"), int32(Indexed->Tops[2]), int32(MIN_int16));
    TestEqual(TEXT("Skirt range ignored"), int32(Indexed->Tops[16]), int32(MIN_int16));

    FPackedTileMesh Native;
    Native.Bricks.Add({{{-32, -64, -32}, ClipmapNativeWideBrick}, FBox3f(ForceInit), 0, 1, EChannel::VoxyMasked});
    Native.Quads.Add({0, 128u | (128u << 16)});
    Native.Quads.Add({128u | (128u << 16), 0});
    Native.Quads.Add({0, 0});
    Native.Quads.Add({ExternalLodQuadVoxyModel, uint32(EFace::PositiveY)});
    FClipmapSunTile::FPtr Voxy;
    FClipmapSunTile::AppendNative(Voxy, Native, 32);
    if (!TestTrue(TEXT("Native model produces a top"), Voxy.IsValid())) return false;
    TestEqual(TEXT("Voxy Q6 and signed base"), int32(Voxy->Tops[0]), -62 * 4);
    auto Far = MakeShared<FClipmapSunTile, ESPMode::ThreadSafe>(FIntPoint(608, 0), 32);
    Far->AddTop({616, 0}, {624, 8}, 90);
    TArray<FClipmapSunTile::FPtr> Tiles{Tile, Far, Voxy};
    FClipmapSunRaster Raster;
    Raster.Build(Tiles, FIntPoint::ZeroValue, 8);
    TestEqual(TEXT("No phantom terrain between pages"), float(Raster.Pixels[256 * Raster.Pitch + 255]), Raster.Unknown);
    TestEqual(TEXT("Negative coordinates"), float(Raster.Pixels[240 * Raster.Pitch + 240]), -62.0f);
    if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM6)
    {
        AddInfo(TEXT("Directional GPU tests require an SM6 device. Only terrain extraction was exercised."));
        return true;
    }
    TStrongObjectPtr<UTexture2D> Field(UTexture2D::CreateTransient(Raster.Pitch, Raster.Side, PF_R16F));
    if (!TestTrue(TEXT("Sun height texture allocated"), Field.IsValid())) return false;
    Field->SRGB = false;
    Field->NeverStream = true;
    auto& Mip = Field->GetPlatformData()->Mips[0];
    FMemory::Memcpy(Mip.BulkData.Lock(LOCK_READ_WRITE), Raster.Pixels.GetData(), Raster.Pixels.Num() * sizeof(FFloat16));
    Mip.BulkData.Unlock();
    Field->UpdateResource();
    FTextureResource* Resource = Field->GetResource();
    TArray<float> Values;
    ENQUEUE_RENDER_COMMAND(ProbeClipmapSun)([Resource, &Values](FRHICommandListImmediate& Cmd)
    {
        constexpr uint32 Bytes = 10 * sizeof(float);
        FRDGBuilder Graph(Cmd);
        auto* Params = Graph.AllocParameters<FClipmapSunTestCS::FParameters>();
        Params->Heights = RegisterExternalTexture(Graph, Resource->TextureRHI, TEXT("ClipmapSunTest.Heights"));
        auto* Output = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(float), 10), TEXT("ClipmapSunTest.Output"));
        Params->Visibility = Graph.CreateUAV(Output);
        TShaderMapRef<FClipmapSunTestCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("ProbeClipmapSun"), Shader, Params, FIntVector(1, 1, 1));
        FRHIGPUBufferReadback Readback(TEXT("ClipmapSunTest.Readback"));
        AddEnqueueCopyPass(Graph, &Readback, Output, Bytes);
        Graph.Execute();
        Cmd.SubmitAndBlockUntilGPUIdle();
        if (Readback.IsReady())
        {
            Values.Append(static_cast<const float*>(Readback.Lock(Bytes)), 10);
            Readback.Unlock();
        }
    });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("Visibility samples"), Values.Num(), 10)) return false;
    const TCHAR* Names[] = {TEXT("Toward ridge"), TEXT("Away from ridge"), TEXT("Night"), TEXT("Horizon"),
        TEXT("Flat ground"), TEXT("Missing negative terrain"), TEXT("Zenith"), TEXT("Above ridge"),
        TEXT("Toward far ridge"), TEXT("Away from far ridge")};
    for (int32 I = 0; I < Values.Num(); ++I) TestEqual(Names[I], Values[I], I == 0 || I == 8 ? 0.0f : 1.0f);
    return true;
}
}
#endif
