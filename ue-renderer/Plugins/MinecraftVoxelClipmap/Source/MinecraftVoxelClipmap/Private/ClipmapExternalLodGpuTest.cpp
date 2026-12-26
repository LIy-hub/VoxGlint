#include "ClipmapExternalLodData.h"

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
#include "ClipmapRingComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "DynamicRHI.h"
#include "Engine/DirectionalLight.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Materials/Material.h"
#include "Misc/AutomationTest.h"
#include "RenderingThread.h"
#include "UObject/StrongObjectPtr.h"
#include "UnrealClient.h"

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 ImageEdge = 128;

// Keep the floor and the raised occluder in one brick, with the occluder's
// top in the second 64-quad visible block. Its walls begin a separate wide brick.
FPackedTileMesh MakeDhRenderFixture(bool bCompact)
{
    FPackedTileMesh Mesh;
    const auto AddFace = [&Mesh](bool bNarrow, EFace Face, FIntVector Min, FIntVector Max, FBox3f& Bounds)
    {
        const FIntVector Low(Min.X, Min.Y * ExternalLodWaterUnits, Min.Z);
        const FIntVector High(Max.X, Max.Y * ExternalLodWaterUnits, Max.Z);
        if (bNarrow)
        {
            check(CanPackExternalLodDhSolid(0, Low, High, {0x909090u, uint32(Face)}));
            Mesh.Quads.Add(PackExternalLodDhSolidBounds(Low, High));
        }
        else
        {
            Mesh.Quads.Add({uint32(Min.X), uint32(Min.Z)});
            Mesh.Quads.Add({uint32(Max.X), uint32(Max.Z)});
            Mesh.Quads.Add({uint32(Low.Y), uint32(High.Y)});
        }
        Mesh.Quads.Add({0x909090u, uint32(Face) | (15u << 3)});
        Bounds += FVector3f(Min.Z, -Min.X, Min.Y);
        Bounds += FVector3f(Max.Z, -Max.X, Max.Y);
    };

    FBox3f FloorAndRoof(ForceInit);
    for (int32 Z = 0; Z < 8; ++Z)
        for (int32 X = 0; X < 8; ++X)
            AddFace(bCompact, EFace::PositiveY, {X, 0, Z}, {X + 1, 0, Z + 1}, FloorAndRoof);
    AddFace(bCompact, EFace::PositiveY, {2, 3, 2}, {4, 3, 4}, FloorAndRoof);
    Mesh.Bricks.Add({{FIntVector::ZeroValue, bCompact ? ClipmapNativeDhSolidBrick : ClipmapNativeWideBrick},
        FloorAndRoof, 0, 65, EChannel::Solid});

    FBox3f Walls(ForceInit);
    const int32 WideFirst = Mesh.Quads.Num();
    AddFace(false, EFace::NegativeX, {2, 0, 2}, {2, 3, 4}, Walls);
    AddFace(false, EFace::PositiveX, {4, 0, 2}, {4, 3, 4}, Walls);
    AddFace(false, EFace::NegativeZ, {2, 0, 2}, {4, 3, 2}, Walls);
    AddFace(false, EFace::PositiveZ, {2, 0, 4}, {4, 3, 4}, Walls);
    Mesh.Bricks.Add({{FIntVector::ZeroValue, ClipmapNativeWideBrick}, Walls, WideFirst, 4, EChannel::Solid});
    return Mesh;
}

class FDhQuadDrawCheck final : public IAutomationLatentCommand
{
public:
    FDhQuadDrawCheck(FAutomationTestBase& InTest, UWorld& InWorld, FClipmapArena::FPtr InArena)
        : Test(InTest), World(InWorld), Arena(MoveTemp(InArena))
    {
        auto* Owner = World.SpawnActor<AActor>();
        auto* Material = UMaterial::GetDefaultMaterial(MD_Surface);
        TArray<FClipmapArenaUpload> Uploads;
        uint32 UploadBytes = 0;
        FClipmapArenaAllocation ReferenceAllocation;
        for (int32 Variant = 0; Variant < 2; ++Variant)
        {
            auto Mesh = MakeDhRenderFixture(Variant == 1);
            FClipmapArenaAllocation Allocation;
            if (!Arena->Allocate(Mesh, Allocation)) return;
            const uint32 AlignedBytes = uint32(Align(Mesh.GetGeometryBytes(), ClipmapExternalArenaGeometryAlignment));
            if (!Test.TestEqual(TEXT("External geometry allocation rounds to 256 bytes"), Allocation.QuadBytes.Size, AlignedBytes)) return;
            if (Variant == 0) ReferenceAllocation = Allocation;
            else
            {
                const uint32 Offset = Allocation.QuadBytes.Start;
                if (!Test.TestTrue(TEXT("Mixed compact and wide faces start at a sub-page offset in the reference slab"),
                    Allocation.Slab == ReferenceAllocation.Slab && Offset == ReferenceAllocation.QuadBytes.Size
                        && Offset % ClipmapExternalArenaGeometryAlignment == 0 && Offset % ClipmapArenaPageBytes != 0)) return;
                Test.AddInfo(FString::Printf(TEXT("Mixed compact and wide fixture starts at byte %u in the shared slab"), Offset));
            }
            Ring[Variant] = NewObject<UClipmapRingComponent>(Owner);
            Owner->AddInstanceComponent(Ring[Variant]);
            FClipmapRingGeometry Geometry;
            for (const auto& Brick : Mesh.Bricks)
            {
                const FBox Bounds(FVector(Brick.LocalBounds.Min) * 100.0, FVector(Brick.LocalBounds.Max) * 100.0);
                Geometry.Bricks.Add({Bounds, Allocation.QuadBytes.Start / uint32(sizeof(FPackedClipmapQuad)) + uint32(Brick.FirstQuad),
                    uint32(Brick.QuadCount), Brick.Channel, ClipmapQuadWordsPerFace(Brick.Gpu.SignedVoxelSize)});
                Geometry.WorldBounds += Bounds;
            }
            Geometry.Tiles.Add({{FIntVector::ZeroValue, 0}, Geometry.WorldBounds, Allocation, 0, Geometry.Bricks.Num()});
            Ring[Variant]->Initialize(Arena, FIntVector::ZeroValue, MoveTemp(Geometry), {Material}, {{0, 0}}, true);
            Ring[Variant]->SetVisibility(Variant == 0);
            Ring[Variant]->RegisterComponent();

            UploadBytes += uint32(Mesh.GetGpuBytes());
            Uploads.Emplace(Allocation, MoveTemp(Mesh));
        }
        Slot = Arena->FindAvailableStagingSlot();
        if (Slot == INDEX_NONE) return;
        Arena->QueueUploads(Slot, MoveTemp(Uploads), UploadBytes);

        Light = World.SpawnActor<ADirectionalLight>();
        Light->SetActorRotation(FRotator(-50, 35, 0));
        Light->GetLightComponent()->SetMobility(EComponentMobility::Movable);
        Light->GetLightComponent()->SetIntensity(4.0f);

        Target.Reset(NewObject<UTextureRenderTarget2D>());
        Target->ClearColor = FLinearColor::Black;
        Target->InitCustomFormat(ImageEdge, ImageEdge, PF_FloatRGBA, true);
        Target->UpdateResourceImmediate(true);
        Capture = NewObject<USceneCaptureComponent2D>(Owner);
        Owner->AddInstanceComponent(Capture);
        Capture->bCaptureEveryFrame = false;
        Capture->bCaptureOnMovement = false;
        Capture->bAlwaysPersistRenderingState = false;
        Capture->TextureTarget = Target.Get();
        Capture->FOVAngle = 47;
        Capture->ShowFlags.SetAtmosphere(false);
        Capture->ShowFlags.SetFog(false);
        Capture->ShowFlags.SetAntiAliasing(false);
        Capture->ShowFlags.SetEyeAdaptation(false);
        Capture->ShowFlags.SetMotionBlur(false);
        Capture->ShowFlags.SetScreenSpaceReflections(false);
        Capture->ShowFlags.SetDynamicShadows(true);
        const FVector Camera(80, -700, 1450), LookAt(400, -400, 15);
        Capture->SetWorldLocationAndRotation(Camera, (LookAt - Camera).Rotation());
        Capture->RegisterComponent();
    }

    ~FDhQuadDrawCheck() override
    {
        World.DestroyWorld(false);
    }

    bool Update() override
    {
        if (!Test.TestTrue(TEXT("Created both GPU fixtures and a capture"), Slot != INDEX_NONE && Capture != nullptr)) return true;
        Arena->Pump();
        if (!Arena->IsStagingSlotComplete(Slot))
        {
            if (FPlatformTime::Seconds() - Started < 15.0) return false;
            Test.AddError(TEXT("The mixed native upload did not complete."));
            return true;
        }

        TArray<FLinearColor> WideColor, WideDepth, WideShadow, CompactColor, CompactDepth, CompactShadow;
        Light->GetLightComponent()->SetCastShadows(false);
        if (!Read(SCS_SceneColorHDRNoAlpha, WideColor) || !Read(SCS_SceneDepth, WideDepth)) return true;
        Light->GetLightComponent()->SetCastShadows(true);
        if (!Read(SCS_SceneColorHDRNoAlpha, WideShadow)) return true;
        Ring[0]->SetVisibility(false);
        Ring[1]->SetVisibility(true);
        if (!Read(SCS_SceneColorHDRNoAlpha, CompactShadow)) return true;
        Light->GetLightComponent()->SetCastShadows(false);
        if (!Read(SCS_SceneColorHDRNoAlpha, CompactColor) || !Read(SCS_SceneDepth, CompactDepth)) return true;

        int32 Foreground = 0, Shadowed = 0, ColorDifferences = 0, DepthDifferences = 0, ShadowDifferences = 0;
        for (int32 Index = 0; Index < WideDepth.Num(); ++Index)
        {
            const float Depth = WideDepth[Index].R;
            Foreground += Depth > 0.0f && Depth < 2000.0f;
            DepthDifferences += Depth != CompactDepth[Index].R;
            ColorDifferences += !WideColor[Index].Equals(CompactColor[Index], 0.003f);
            ShadowDifferences += !WideShadow[Index].Equals(CompactShadow[Index], 0.003f);
            Shadowed += WideColor[Index].GetLuminance() - WideShadow[Index].GetLuminance() > 0.03f;
        }
        Test.TestTrue(TEXT("The reference is drawn on the GPU"), Foreground > 400);
        Test.TestTrue(TEXT("The raised compact-face fixture casts a real dynamic shadow"), Shadowed > 8);
        Test.TestEqual(TEXT("Mixed strides preserve pixels across the visible-block boundary"), ColorDifferences, 0);
        Test.TestEqual(TEXT("Position-only/depth output matches the wide reference"), DepthDifferences, 0);
        Test.TestEqual(TEXT("Dynamic-shadow output matches the wide reference"), ShadowDifferences, 0);
        Test.AddInfo(FString::Printf(TEXT("Raster reference: %d foreground pixels, %d shadow-affected pixels"), Foreground, Shadowed));
        return true;
    }

private:
    bool Read(ESceneCaptureSource Source, TArray<FLinearColor>& Pixels)
    {
        Capture->CaptureSource = Source;
        Capture->CaptureScene();
        FlushRenderingCommands();
        return Test.TestTrue(TEXT("Read rasterized clipmap pixels"),
            Target->GameThread_GetRenderTargetResource()->ReadLinearColorPixels(Pixels) && Pixels.Num() == ImageEdge * ImageEdge);
    }

    FAutomationTestBase& Test;
    UWorld& World;
    FClipmapArena::FPtr Arena;
    UClipmapRingComponent* Ring[2]{};
    ADirectionalLight* Light = nullptr;
    USceneCaptureComponent2D* Capture = nullptr;
    TStrongObjectPtr<UTextureRenderTarget2D> Target;
    int32 Slot = INDEX_NONE;
    const double Started = FPlatformTime::Seconds();
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalDhSolidQuadDrawTest, "MinecraftVoxelClipmap.ExternalLod.DhSolidQuadDraw",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FExternalDhSolidQuadDrawTest::RunTest(const FString&)
{
    if (!TestTrue(TEXT("Requires D3D12 SM6 vertex factories and readback"), !GUsingNullRHI && GMaxRHIShaderPlatform == SP_PCD3D_SM6))
        return false;
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
    auto Arena = FClipmapArena::Create(8 * 1024 * 1024, 32, World->GetFeatureLevel(), FClipmapArena::EGeometryLayout::ExternalLod);
    if (!TestTrue(TEXT("Created an isolated render scene and arena"), World->Scene && Arena.IsValid()))
    {
        World->DestroyWorld(false);
        return false;
    }
    ADD_LATENT_AUTOMATION_COMMAND(FDhQuadDrawCheck(*this, *World, MoveTemp(Arena)));
    return true;
}
}
#endif
