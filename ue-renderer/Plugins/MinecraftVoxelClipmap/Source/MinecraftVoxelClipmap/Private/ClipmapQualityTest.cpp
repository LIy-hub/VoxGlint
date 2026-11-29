#include "MinecraftVoxelClipmap.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AnvilClipmapSource.h"
#include "Async/Async.h"
#include "MinecraftAnvil.h"
#include "Camera/CameraActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/Engine.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/GameViewportClient.h"
#include "Engine/SkyLight.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "SceneInterface.h"
#include "UnrealClient.h"
#include "VoxelClipmapActor.h"

namespace MinecraftVoxelClipmap
{
namespace
{
class FQualityLandscape final : public IVoxelSource
{
public:
    bool Visit(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit, FString&) override
    {
        for (int32 Z = Box.Min.Z; Z < Box.Max.Z; ++Z)
        {
            const float Bend = 78.0f * FMath::Sin(Z * 0.0054f) + 35.0f * FMath::Sin(Z * 0.0021f);
            const float Ridge = FMath::Sin(Z * 0.0071f) + 0.5f * FMath::Sin(Z * 0.016f);
            for (int32 X = Box.Min.X; X < Box.Max.X; ++X)
            {
                const float Bank = FMath::Abs(X - Bend);
                const float Hill = FMath::SmoothStep(75.0f, 355.0f, Bank);
                const float Relief = 127.0f + 40.0f * FMath::Sin(X * 0.012f + Ridge)
                    + 27.0f * Ridge + 12.0f * FMath::Sin((X + Z) * 0.034f);
                const int32 Y = FMath::FloorToInt32(49.0f + FMath::Min(Bank * 0.28f, 39.0f) + Hill * Relief);
                constexpr int32 WaterY = 79;
                const bool bWater = Y < WaterY;
                const bool bRock = Y >= 178 + ((Z >> 4) & 7);
                const bool bShore = Y < WaterY + 4;
                const int32 TreeX = (X & ~15) + 8 + (((Z >> 4) * 3) & 3);
                const int32 TreeZ = (Z & ~15) + 8 + (((X >> 4) * 7) & 3);
                const int32 Canopy = FMath::Square(X - TreeX) + FMath::Square(Z - TreeZ);
                const bool bGrove = !bShore && !bRock && FMath::Abs(X) < 340 && FMath::Abs(Z) < 440
                    && (((X >> 4) * 17 + (Z >> 4) * 13) & 7) < 5;
                const bool bTreeShade = bGrove && Canopy <= 16;
                const FLinearColor Soil = bRock ? FLinearColor(0.25f, 0.231f, 0.203f)
                    : FLinearColor(0.17f, 0.114f, 0.068f);
                const float GrassPatch = 0.89f + 0.065f * (((X >> 5) + (Z >> 5) * 7) & 3);
                const FLinearColor Surface = bRock ? Soil : bShore ? FLinearColor(0.34f, 0.269f, 0.151f)
                    : FLinearColor(0.106f, 0.234f, 0.058f) * GrassPatch;
                const uint8 Sky = bTreeShade ? 8 : bWater ? 10 : 15;
                if (!Emit({{X, Y - 2, Z}, Soil, 0.91f, 0.0f, Sky})
                    || !Emit({{X, Y - 1, Z}, Soil, 0.91f, 0.0f, Sky})
                    || !Emit({{X, Y, Z}, Surface, 0.90f, 0.0f, Sky}))
                {
                    return false;
                }
                if (bWater && !Emit({{X, WaterY, Z}, FLinearColor(0.038f, 0.16f, 0.23f), 0.17f,
                    0.0f, 15, EChannel::Water, false}))
                {
                    return false;
                }
                if (bGrove && Canopy <= 9)
                {
                    const int32 CrownY = Y + 6 + ((TreeX ^ TreeZ) & 3);
                    const FLinearColor Leaves(0.071f, 0.172f, 0.036f);
                    if (!Emit({{X, CrownY, Z}, Leaves, 0.89f, 0.0f, uint8(Canopy <= 4 ? 11 : 15), EChannel::Solid, false})
                        || (Canopy <= 4 && !Emit({{X, CrownY + 1, Z}, Leaves, 0.89f, 0.0f, 15, EChannel::Solid, false})))
                    {
                        return false;
                    }
                    if (Canopy == 0)
                    {
                        for (int32 TrunkY = Y + 1; TrunkY < CrownY; ++TrunkY)
                        {
                            if (!Emit({{X, TrunkY, Z}, FLinearColor(0.14f, 0.083f, 0.035f), 0.93f, 0.0f, 7}))
                            {
                                return false;
                            }
                        }
                    }
                }
            }
        }
        return true;
    }
};

struct FQualityView
{
    const TCHAR* Name;
    float Height;
    FRotator CameraRotation;
    FRotator SunRotation;
};

const FQualityView QualityViews[] = {
    {TEXT("day"), 113.0f, FRotator(-5.5, -1.0, 0.0), FRotator(-43.0, 127.0, 0.0)},
    {TEXT("sunset"), 113.0f, FRotator(-5.5, -1.0, 0.0), FRotator(-4.0, 161.0, 0.0)},
    {TEXT("aerial"), 704.0f, FRotator(-42.0, -16.0, 0.0), FRotator(-49.0, 132.0, 0.0)},
};

constexpr int32 WarmFrames = 60;
constexpr int32 FramesPerSample = 120;
// ABBA keeps the two states equidistant in time within a view.
constexpr bool TerrainVisible[] = {true, false, false, true};

class FClipmapQualityCapture final : public IAutomationLatentCommand
{
public:
    FClipmapQualityCapture(FAutomationTestBase& Test, AVoxelClipmapActor& Clipmap, ACameraActor& Camera,
        ADirectionalLight& Sun, ASkyLight& Sky, AExponentialHeightFog& Fog, ASkyAtmosphere& Atmosphere,
        FString Evidence, bool bRealSave)
        : Test(Test), Clipmap(&Clipmap), Camera(&Camera), Sun(&Sun), Sky(&Sky), Fog(&Fog), Atmosphere(&Atmosphere)
        , Evidence(MoveTemp(Evidence)), Start(FPlatformTime::Seconds())
    {
        if (bRealSave)
        {
            const TCHAR* CommandLine = FCommandLine::Get();
            FParse::Value(CommandLine, TEXT("ClipmapSave="), SourceSettings.SaveDirectory);
            FParse::Value(CommandLine, TEXT("ClipmapDimension="), SourceSettings.Dimension);
            FParse::Value(CommandLine, TEXT("ClipmapCache="), SourceSettings.CacheDirectory);
            FParse::Value(CommandLine, TEXT("ClipmapRadius="), Radius);
            Radius = NormalizeRadius(Radius);
            ViewFuture = Async(EAsyncExecution::ThreadPool,
                [Request = MinecraftAnvil::FTileReaderRequest{SourceSettings.SaveDirectory, SourceSettings.Dimension,
                    SourceSettings.CacheDirectory}, CaptureRadius = Radius]
                {
                    return MinecraftAnvil::FindSaveView(Request, CaptureRadius);
                });
        }
        else
        {
            SetView();
        }
    }

    bool Update() override
    {
        if (!Clipmap.IsValid() || !Camera.IsValid() || !Sun.IsValid() || !Sky.IsValid())
        {
            Test.AddError(TEXT("The quality fixture disappeared during capture."));
            return true;
        }
        if (ViewFuture.IsValid())
        {
            if (!ViewFuture.IsReady()) { return false; }
            const MinecraftAnvil::FSaveView Save = ViewFuture.Consume();
            if (!Save.Error.IsEmpty()) { return Fail(*Save.Error); }
            Surface = Save.Surface;
            const TCHAR* CommandLine = FCommandLine::Get();
            FParse::Value(CommandLine, TEXT("ClipmapCameraX="), Surface.X);
            FParse::Value(CommandLine, TEXT("ClipmapCameraY="), Surface.Y);
            FParse::Value(CommandLine, TEXT("ClipmapCameraZ="), Surface.Z);
            FParse::Value(CommandLine, TEXT("ClipmapCameraYaw="), CameraYaw);
            bUseSaveView = true;
            UE_LOG(LogTemp, Display, TEXT("Clipmap saved view: %s explored_chunks=%d radius=%d camera_surface=%s"),
                *Save.RegionDirectory, Save.ExploredChunks, Radius, *Surface.ToString());
            SourceSettings.SaveDirectory = Save.RegionDirectory;
            Clipmap->SetRenderRadius(Radius);
            SetView();
            Clipmap->SetVoxelSource(MakeAnvilClipmapSource(MoveTemp(SourceSettings), false));
        }
        if (!bCapturing)
        {
            if (Clipmap->GetStreamingStatus().CommittedLayouts && ++Frame >= WarmFrames)
            {
                const FGeometryStatus Geometry = Clipmap->GetGeometryStatus();
                Test.TestTrue(TEXT("Visible clipmap has resident geometry"),
                    Geometry.ActiveTriangles > 0 && Geometry.ActiveBufferBytes > 0
                    && Geometry.ActiveBufferBytes == Geometry.ResidentBufferBytes);
                Clipmap->GetWorld()->GetFirstPlayerController()->ConsoleCommand(TEXT("mcue.Clipmap.Stats"), true);
                FCsvProfiler::Get()->BeginCapture(-1, Evidence, TEXT("gpu"));
                bCapturing = true;
                Frame = 0;
            }
            else if (FPlatformTime::Seconds() - Start > (bUseSaveView ? 900.0 : 120.0))
            {
                return Fail(TEXT("The initial clipmap layout did not finish."));
            }
            return false;
        }
        if (ViewIndex >= UE_ARRAY_COUNT(QualityViews))
        {
            // Only tilt the aerial camera after the timing windows. This exposes the entire fade band.
            if (Frame++ == 0)
            {
                Camera->SetActorRotation(FRotator(-28.0, -37.0, 0.0));
            }
            if (Frame == WarmFrames)
            {
                Capture(TEXT("horizon"), TEXT(""));
            }
            if (Frame < WarmFrames + 8)
            {
                return false;
            }
            return Finish();
        }

        const FQualityView& View = QualityViews[ViewIndex];
        if (Frame >= WarmFrames && Frame < WarmFrames + FramesPerSample)
        {
            CSV_CUSTOM_STAT_GLOBAL(ClipmapQualityView, ViewIndex + 1, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT_GLOBAL(ClipmapQualityTerrain, int32(TerrainVisible[SampleIndex]), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT_GLOBAL(ClipmapQualityPhase, ViewIndex * int32(UE_ARRAY_COUNT(TerrainVisible)) + SampleIndex + 1,
                ECsvCustomStatOp::Set);
        }
        if (++Frame < WarmFrames + FramesPerSample)
        {
            return false;
        }

        // Screenshots and the stat overlay stay outside the timing windows.
        if (SampleIndex + 1 == UE_ARRAY_COUNT(TerrainVisible))
        {
            if (Frame == WarmFrames + FramesPerSample)
            {
                Capture(View.Name, TEXT(""));
                return false;
            }
            if (Frame == WarmFrames + FramesPerSample + 6)
            {
                SetStatOverlay(true);
                UE_LOG(LogTemp, Display, TEXT("Clipmap GPU profile %s"), View.Name);
                Clipmap->GetWorld()->GetFirstPlayerController()->ConsoleCommand(TEXT("ProfileGPU"), true);
            }
            if (Frame == WarmFrames + FramesPerSample + 24)
            {
                Capture(View.Name, TEXT("-stat"));
            }
            if (Frame < WarmFrames + FramesPerSample + 30)
            {
                return false;
            }
            SetStatOverlay(false);
            SampleIndex = 0;
            ++ViewIndex;
            if (ViewIndex == UE_ARRAY_COUNT(QualityViews))
            {
                Csv = FCsvProfiler::Get()->EndCapture();
                End = FPlatformTime::Seconds();
                Frame = 0;
                return false;
            }
            SetView();
        }
        else
        {
            Clipmap->SetActorHiddenInGame(!TerrainVisible[++SampleIndex]);
        }
        Frame = 0;
        return false;
    }

private:
    void SetView()
    {
        const auto& View = QualityViews[ViewIndex];
        if (bUseSaveView)
        {
            const double Offset = ViewIndex == 2 ? 580.0 : 12.0;
            FRotator Rotation = View.CameraRotation;
            Rotation.Yaw += CameraYaw;
            Camera->SetActorLocationAndRotation(FVector(Surface.Z, -Surface.X, Surface.Y + Offset) * 100.0, Rotation);
        }
        else
        {
            Camera->SetActorLocationAndRotation(FVector(-10400.0, 5400.0, View.Height * 100.0), View.CameraRotation);
        }
        Sun->SetActorRotation(View.SunRotation);
    }

    void Capture(const TCHAR* View, const TCHAR* Suffix) const
    {
        FScreenshotRequest::RequestScreenshot(Evidence / FString::Printf(TEXT("%s%s.png"), View, Suffix), Suffix[0] != 0, false);
    }

    void SetStatOverlay(bool bShow)
    {
        if (bStatOverlay != bShow)
        {
            Clipmap->GetWorld()->GetFirstPlayerController()->ConsoleCommand(TEXT("stat gpu"), true);
            bStatOverlay = bShow;
        }
    }

    void DestroyScene()
    {
        Clipmap->Destroy();
        Camera->Destroy();
        Sun->Destroy();
        Sky->Destroy();
        Fog->Destroy();
        Atmosphere->Destroy();
    }

    bool Fail(const TCHAR* Reason)
    {
        Test.AddError(Reason);
        DestroyScene();
        return true;
    }

    bool Finish()
    {
        if (!Csv.IsReady() && FPlatformTime::Seconds() - End < 30.0)
        {
            return false;
        }
        Test.TestTrue(TEXT("GPU CSV completed"), Csv.IsReady());
        for (const auto& View : QualityViews)
        {
            for (const TCHAR* Suffix : {TEXT(""), TEXT("-stat")})
            {
                const FString Path = Evidence / FString::Printf(TEXT("%s%s.png"), View.Name, Suffix);
                FImage Image;
                const bool bValid = FImageUtils::LoadImage(*Path, Image) && Image.SizeX == 2560 && Image.SizeY == 1440;
                Test.TestTrue(FString::Printf(TEXT("Native 1440p screenshot %s%s"), View.Name, Suffix), bValid);
            }
        }
        Test.TestTrue(TEXT("Aerial horizon image was written"),
            IFileManager::Get().FileSize(*(Evidence / TEXT("horizon.png"))) > 0);
        DestroyScene();
        return true;
    }

    FAutomationTestBase& Test;
    TWeakObjectPtr<AVoxelClipmapActor> Clipmap;
    TWeakObjectPtr<ACameraActor> Camera;
    TWeakObjectPtr<ADirectionalLight> Sun;
    TWeakObjectPtr<ASkyLight> Sky;
    TWeakObjectPtr<AExponentialHeightFog> Fog;
    TWeakObjectPtr<ASkyAtmosphere> Atmosphere;
    FString Evidence;
    TSharedFuture<FString> Csv;
    TFuture<MinecraftAnvil::FSaveView> ViewFuture;
    FAnvilSourceSettings SourceSettings;
    FVector Surface;
    double CameraYaw = 0;
    int32 Radius = RadiusChunks;
    bool bUseSaveView = false;
    double Start, End = 0.0;
    int32 ViewIndex = 0;
    int32 SampleIndex = 0;
    int32 Frame = 0;
    bool bCapturing = false;
    bool bStatOverlay = false;
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapQualityTest, "MinecraftVoxelClipmap.RenderQuality",
    EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FClipmapQualityTest::RunTest(const FString& Parameters)
{
    UWorld* World = GEngine->GameViewport ? GEngine->GameViewport->GetWorld() : nullptr;
    APlayerController* Player = World ? World->GetFirstPlayerController() : nullptr;
    if (!Player || !World->Scene || World->Scene->GetShaderPlatform() != SP_PCD3D_SM6)
    {
        AddError(TEXT("Run the quality capture in standalone DX12/SM6 at 2560x1440."));
        return false;
    }
    ACameraActor* Camera = World->SpawnActor<ACameraActor>();
    AVoxelClipmapActor* Clipmap = World->SpawnActor<AVoxelClipmapActor>();
    ADirectionalLight* Sun = World->SpawnActor<ADirectionalLight>();
    ASkyAtmosphere* Atmosphere = World->SpawnActor<ASkyAtmosphere>();
    ASkyLight* Sky = World->SpawnActor<ASkyLight>();
    AExponentialHeightFog* Fog = World->SpawnActor<AExponentialHeightFog>(FVector(0, 0, 8000), FRotator::ZeroRotator);
    UDirectionalLightComponent* SunLight = CastChecked<UDirectionalLightComponent>(Sun->GetLightComponent());
    SunLight->SetMobility(EComponentMobility::Movable);
    SunLight->SetAtmosphereSunLight(true);
    SunLight->SetIntensity(9.5f);
    SunLight->SetCastShadows(false);
    SunLight->SetAtmosphereSunDiskColorScale(FLinearColor(0.015f, 0.015f, 0.015f));
    USkyAtmosphereComponent* Air = Atmosphere->GetComponent();
    Air->SetHeightFogContribution(1.0f);
    Air->SetAerialPespectiveViewDistanceScale(3.0f);
    USkyLightComponent* Ambient = Sky->GetLightComponent();
    Ambient->SetMobility(EComponentMobility::Movable);
    Ambient->CubemapResolution = 64;
    Ambient->SetRealTimeCapture(true);
    Ambient->SetIntensity(1.0f);
    UExponentialHeightFogComponent* Mist = Fog->GetComponent();
    Mist->SetFogDensity(0.031f);
    Mist->SetFogHeightFalloff(0.025f);
    Mist->SetFogInscatteringColor(FLinearColor::Black);
    Mist->SetDirectionalInscatteringColor(FLinearColor::Black);
    Mist->SetStartDistance(1500.0f);
    Mist->SetVolumetricFog(false);
    Player->SetViewTarget(Camera);
    Clipmap->CameraTarget = Camera;
    const bool bRealSave = FParse::Param(FCommandLine::Get(), TEXT("ClipmapRealSave"));
    if (!bRealSave)
    {
        Clipmap->SetVoxelSource(MakeShared<FQualityLandscape, ESPMode::ThreadSafe>());
    }

    FString Evidence;
    if (!FParse::Value(FCommandLine::Get(), TEXT("ClipmapEvidence="), Evidence))
    {
        Evidence = FPaths::ProjectSavedDir() / TEXT("ClipmapQuality");
    }
    Evidence = FPaths::ConvertRelativePathToFull(Evidence);
    IFileManager::Get().MakeDirectory(*Evidence, true);
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FClipmapQualityCapture>(
        *this, *Clipmap, *Camera, *Sun, *Sky, *Fog, *Atmosphere, MoveTemp(Evidence), bRealSave));
    return true;
}
}

#endif
