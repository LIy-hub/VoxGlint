#include "BridgeViewer.h"
#include "BridgeEndSkyContract.h"
#include "BridgeWaterSun.h"
#include "BridgeQuality.h"
#include "MinecraftWeatherSubsystem.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/LocalLightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Containers/BitArray.h"
#include "Curves/CurveFloat.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLightProfile.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Math/Float16.h"
#include "Math/Float16Color.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "ProceduralMeshComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "TextureResource.h"
#include "UObject/ConstructorHelpers.h"

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftBridgeEnvironment, Log, All);

namespace
{
    constexpr float WeatherCloudLayerHeightKm = 6.4f;
    constexpr float RealtimeCloudLayerHeightKm = 1.5f;
    constexpr float StockCloudLayerHeightKm = 4.4f;
    constexpr float VolumeCloudTraceDistanceKm = 50.0f;
    constexpr float StockCloudTraceDistanceKm = 62.0f;
    constexpr float MoonlessCloudAmbient = 0.08f;
    constexpr float MoonlessCloudSHScale = 0.10f;
    constexpr float ClearMieScale = 0.0031f;
    constexpr float ClearMieAnisotropy = 0.89f;
    constexpr float ClearAerialDistanceScale = 1.22f;
    constexpr float SunAngularDiameter = 0.5357f;
    constexpr float ExposureTimeConstant = 0.55f;
    constexpr float ExposureBoundsSpeed = 1.75f; // EV100 per second.
    const FLinearColor SkyAndAerialLuminance(1.54f, 1.48f, 1.68f);
    const FLinearColor NightSkyLuminance(0.60f, 0.62f, 0.72f);
    constexpr double SpaceCmPerKm = 100000.0;
    constexpr double SpaceGroundLockY = 1000.0;
    constexpr float CloudFadeStartY = 1800.0f;
    constexpr float CloudFadeEndY = 3200.0f;
    const FVector GroundAtmosphereLocation(0.0, 0.0, -16000.0);
    constexpr float EndKeyIlluminance = 28.0f;
    const FVector GroundFogLocation(0.0, 0.0, 6400.0);
    const FLinearColor OverworldSkyLowerColor(0.04f, 0.05f, 0.07f);
    // Capture blends this tint with the lower sky so it can still reflect stars.
    const FLinearColor EndSkyLowerColor(0.0018f, 0.0022f, 0.0080f, 1.0f);

    TAutoConsoleVariable<int32> CVarSpaceEnable(TEXT("mcue.Space.Enable"), 1,
        TEXT("Enable the Overworld orbit transition."));
    TAutoConsoleVariable<float> CVarSpaceStartY(TEXT("mcue.Space.StartY"), 1000.0f,
        TEXT("Altitude in Minecraft blocks at which the orbit transition starts (minimum 1000)."));
    TAutoConsoleVariable<float> CVarSpaceFullPlanetY(TEXT("mcue.Space.FullPlanetY"), 8000.0f,
        TEXT("Altitude in Minecraft blocks at which the cubic curve reaches TargetOrbitKm."));
    TAutoConsoleVariable<float> CVarSpaceTargetOrbitKm(TEXT("mcue.Space.TargetOrbitKm"), 9500.0f,
        TEXT("Virtual height added at FullPlanetY, in km."));
    TAutoConsoleVariable<float> CVarSpaceMaxOrbitKm(TEXT("mcue.Space.MaxOrbitKm"), 22000.0f,
        TEXT("Maximum added virtual height, in km."));
    TAutoConsoleVariable<float> CVarSpaceHideTerrainY(TEXT("mcue.Space.HideTerrainY"), 2200.0f,
        TEXT("Hide loaded near terrain at this Minecraft block altitude."));
    TAutoConsoleVariable<int32> CVarSpaceFadeNearChunks(TEXT("mcue.Space.FadeNearChunks"), 1,
        TEXT("Allow near terrain to be hidden in orbit."));
    TAutoConsoleVariable<float> CVarSunDiskLuminanceScale(TEXT("mcue.Sun.DiskLuminanceScale"), 1.0f,
        TEXT("Scale visible photosphere luminance. Does not scale the directional light."));
    TAutoConsoleVariable<float> CVarSpaceSunCoronaIntensity(TEXT("mcue.Space.SunCoronaIntensity"), 1.0f,
        TEXT("Scale visible solar corona luminance in orbit."));
    TAutoConsoleVariable<float> CVarSpaceSunCoronaScale(TEXT("mcue.Space.SunCoronaScale"), 1.0f,
        TEXT("Scale the corona width in units of the unchanged solar disk radius."));
    TAutoConsoleVariable<float> CVarSpaceMoonLuminance(TEXT("mcue.Space.MoonLuminanceScale"), 2.8f,
        TEXT("Scale the lit lunar surface in orbit."));
    TAutoConsoleVariable<float> CVarSpaceMoonAngularScale(TEXT("mcue.Space.MoonAngularScale"), 1.0f,
        TEXT("Scale the orbital Moon's 0.518-degree angular diameter."));

    struct FSpaceEnvironmentFrame
    {
        double OffsetKm = 0.0;
        float Factor = 0.0f;
        float NightUnlock = 0.0f;
        float FogFade = 1.0f;
        float CloudFade = 1.0f;
        bool bHideNearTerrain = false;
    };

    struct FSpaceEnvironmentConfig
    {
        double StartY;
        double FullPlanetY;
        double TargetOrbitKm;
        double MaxOrbitKm;
        double HideTerrainY;
        bool bFadeNearChunks;
        FVector2f SurfaceRange{1200.0f, 6000.0f};
        FVector2f NightSkyRange{1800.0f, 4600.0f};
        FVector2f FogRange{1200.0f, 2600.0f};
        FVector2f CloudRange{CloudFadeStartY, CloudFadeEndY};

        FSpaceEnvironmentFrame Evaluate(double PlayerY) const
        {
            if (PlayerY <= StartY)
                return {};

            const double U = FMath::Clamp((PlayerY - StartY) / (FullPlanetY - StartY), 0.0, 1.0);
            const float Y = float(PlayerY);
            FSpaceEnvironmentFrame Frame;
            Frame.OffsetKm = FMath::Min(TargetOrbitKm * U * U * U + FMath::Max(0.0, PlayerY - FullPlanetY) * 0.5,
                MaxOrbitKm);
            Frame.Factor = FMath::SmoothStep(SurfaceRange.X, SurfaceRange.Y, Y);
            Frame.NightUnlock = FMath::SmoothStep(NightSkyRange.X, NightSkyRange.Y, Y);
            Frame.FogFade = 1.0f - FMath::SmoothStep(FogRange.X, FogRange.Y, Y);
            Frame.CloudFade = 1.0f - FMath::SmoothStep(CloudRange.X, CloudRange.Y, Y);
            Frame.bHideNearTerrain = bFadeNearChunks && PlayerY >= HideTerrainY;
            return Frame;
        }
    };

    FSpaceEnvironmentFrame EvaluateOverworldSpace(double PlayerY)
    {
        if (PlayerY <= SpaceGroundLockY || !FMath::IsFinite(PlayerY) || CVarSpaceEnable.GetValueOnGameThread() == 0)
            return {};

        const double StartY = FMath::Max(SpaceGroundLockY, double(CVarSpaceStartY.GetValueOnGameThread()));
        const double MaxOrbitKm = FMath::Max(0.0, double(CVarSpaceMaxOrbitKm.GetValueOnGameThread()));
        const FSpaceEnvironmentConfig Config{
            StartY,
            FMath::Max(StartY + 1.0, double(CVarSpaceFullPlanetY.GetValueOnGameThread())),
            FMath::Clamp(double(CVarSpaceTargetOrbitKm.GetValueOnGameThread()), 0.0, MaxOrbitKm),
            MaxOrbitKm,
            double(CVarSpaceHideTerrainY.GetValueOnGameThread()),
            CVarSpaceFadeNearChunks.GetValueOnGameThread() != 0,
        };
        return Config.Evaluate(PlayerY);
    }

    float NightLightingWeight(float SunAltitude)
    {
        // The vertical sun vector component is sin(elevation). Blend from -9 to -2 degrees.
        return 1.0f - FMath::SmoothStep(-0.15643447f, -0.03489950f, SunAltitude);
    }

    float MoonIlluminatedFraction(float Phase)
    {
        return Phase == 4.0f ? 0.0f : 0.5f + 0.5f * FMath::Cos(Phase * (UE_TWO_PI / 8.0f));
    }

    float MoonShaftScreenWeight(const ACameraActor& Camera, const FVector& TowardMoon)
    {
        const FVector MoonInView = Camera.GetActorQuat().UnrotateVector(TowardMoon);
        if (MoonInView.X <= UE_SMALL_NUMBER)
        {
            return 0.0f;
        }
        const UCameraComponent* Lens = Camera.GetCameraComponent();
        const double HalfWidth = MoonInView.X * FMath::Tan(FMath::DegreesToRadians(Lens->FieldOfView * 0.5f));
        const double ScreenEdge = FMath::Max(FMath::Abs(MoonInView.Y), FMath::Abs(MoonInView.Z) * Lens->AspectRatio) /
            FMath::Max(HalfWidth, UE_SMALL_NUMBER);
        return 1.0f - FMath::SmoothStep(0.86f, 1.25f, float(ScreenEdge));
    }

    TAutoConsoleVariable<int32> CVarPointLightBudget(TEXT("mcue.PointLights.Max"), 1024,
        TEXT("Maximum nearby Minecraft point lights with hardware MegaLights (0..2048)."));
    TAutoConsoleVariable<int32> CVarFallbackLightBudget(TEXT("mcue.PointLights.FallbackMax"), 48,
        TEXT("Maximum nearby Minecraft point lights with deferred lighting (0..128)."));
    TAutoConsoleVariable<float> CVarFaceLightSpecularScale(TEXT("mcue.PointLights.FaceSpecularScale"), -1.0f,
        TEXT("Specular contribution of face-offset terrain light proxies (-1 = auto, 0..1 = override)."));
    TAutoConsoleVariable<float> CVarContactShadowLength(TEXT("mcue.Shadows.ContactLength"), 65.0f,
        TEXT("World-space screen-space contact shadow reach in cm for directional sun/moon light (0 disables)."));
    TAutoConsoleVariable<float> CVarContactShadowIntensity(TEXT("mcue.Shadows.ContactIntensity"), 0.72f,
        TEXT("Contact shadow occlusion intensity for contact-shadow-casting geometry (0..1)."));
    TAutoConsoleVariable<float> CVarVsmLightAngleStep(TEXT("mcue.Shadows.LightAngleStep"), 0.0f,
        TEXT("Sun and moon angular step in degrees for cached terrain shadows (0 = continuous, max 0.5)."));
    TAutoConsoleVariable<float> CVarNightSkyAirglow(TEXT("mcue.NightSky.Airglow"), -1.0f,
        TEXT("Airglow intensity (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyGalaxy(TEXT("mcue.NightSky.Galaxy"), -1.0f,
        TEXT("Milky Way intensity (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyDim(TEXT("mcue.NightSky.Dim"), -1.0f,
        TEXT("Dim star intensity (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyHero(TEXT("mcue.NightSky.Hero"), -1.0f,
        TEXT("Hero star intensity (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyDust(TEXT("mcue.NightSky.Dust"), -1.0f,
        TEXT("Shadow contrast of the galaxy map (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyClustering(TEXT("mcue.NightSky.Clustering"), -1.0f,
        TEXT("Galactic star density coupling (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyHeroDensity(TEXT("mcue.NightSky.HeroDensity"), -1.0f,
        TEXT("Hero star density multiplier (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyHeroRadius(TEXT("mcue.NightSky.HeroRadius"), -1.0f,
        TEXT("Hero core angular sigma in degrees (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyHeroSaturation(TEXT("mcue.NightSky.HeroSaturation"), -1.0f,
        TEXT("Hero star color saturation (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyHeroHalo(TEXT("mcue.NightSky.HeroHalo"), -1.0f,
        TEXT("Fraction of hero-star energy in the halo (-1 uses the sky material default)."));
    TAutoConsoleVariable<float> CVarNightSkyYaw(TEXT("mcue.NightSky.Yaw"), 0.0f,
        TEXT("Initial celestial heading in degrees."));
    TAutoConsoleVariable<float> CVarNightSkyRotationRate(TEXT("mcue.NightSky.RotationRate"), 0.0f,
        TEXT("Celestial rotation in degrees per game second."));
    TAutoConsoleVariable<int32> CVarGemStars(TEXT("mcue.NightSky.GemStars"), 1,
        TEXT("Enable the filtered dual-core stars and asynchronous scintillation in the main night sky."));
    TAutoConsoleVariable<int32> CVarCaptureCirrus(TEXT("mcue.NightSky.CirrusInSkyLightCapture"), 0,
        TEXT("Include low-frequency night cirrus in the realtime SkyLight capture."));
    TAutoConsoleVariable<int32> CVarWaterNightSky(TEXT("mcue.Water.NightSkyReflection"), 1,
        TEXT("Add directional night sky radiance to the no-SkyLight P3 water fallback."));
    TAutoConsoleVariable<int32> CVarWaterSkyLightNightSpecular(TEXT("mcue.Water.SkyLightNightSpecular"), 1,
        TEXT("Supplement the native SkyLight reflection with directional night radiance on water."));
    constexpr float DefaultWaterMoonReflectionScale = 0.08f;
    TAutoConsoleVariable<float> CVarWaterMoonReflection(TEXT("mcue.Water.NightMoonGlintScale"), DefaultWaterMoonReflectionScale,
        TEXT("Scale the reflected lunar disk. 0 disables it. 0.08 uses the sky disk radiance."));
    TAutoConsoleVariable<int32> CVarMoonShaftBloom(TEXT("mcue.Moon.ShaftBloom"), 1,
        TEXT("Enable native moon-only light-shaft bloom at night."));
    TAutoConsoleVariable<float> CVarMoonShaftScale(TEXT("mcue.Moon.ShaftBloomScale"), 0.14f,
        TEXT("Native shaft bloom scale at unobscured full moon."));
    TAutoConsoleVariable<float> CVarMoonShaftThreshold(TEXT("mcue.Moon.ShaftBloomThreshold"), 0.22f,
        TEXT("Brightness threshold for moon shaft source pixels."));
    TAutoConsoleVariable<int32> CVarMoonVolumetricShaft(TEXT("mcue.Moon.VolumetricShafts"), 1,
        TEXT("Enable the independent moon contribution to existing volumetric fog."));
    TAutoConsoleVariable<float> CVarMoonVolumetricIntensity(TEXT("mcue.Moon.VolumetricIntensity"), 1.10f,
        TEXT("Volumetric scattering coefficient for the moon in clear weather."));
    TAutoConsoleVariable<float> CVarMoonFogPhase(TEXT("mcue.Moon.FogPhaseG"), 0.72f,
        TEXT("Upper forward-scattering phase g during moonlit nights."));
    TAutoConsoleVariable<int32> CVarNightShadowTint(TEXT("mcue.NightPost.ShadowTint"), 0,
        TEXT("Apply a subtle luminance-neutral tint to the outdoor night sky's shadows."));
    TAutoConsoleVariable<int32> CVarNightHighlightRolloff(TEXT("mcue.NightPost.HighlightRolloff"), 0,
        TEXT("Evaluate a chromaticity-preserving soft shoulder from the HDR night sky."));
    TAutoConsoleVariable<int32> CVarNightSoftBloom(TEXT("mcue.NightPost.SoftBloom"), 0,
        TEXT("Add a low-strength wide sky-only highlight bloom."));

    void UpdateNightSkyParameters(UMaterialInstanceDynamic& Sky, int32 PresetTier, double GameTimeSec)
    {
        static const struct
        {
            FName Parameter;
            const TAutoConsoleVariable<float>* Override;
        } Controls[] =
        {
            { TEXT("NightAirglowIntensity"), &CVarNightSkyAirglow },
            { TEXT("NightMilkyWayIntensity"), &CVarNightSkyGalaxy },
            { TEXT("NightDimStarIntensity"), &CVarNightSkyDim },
            { TEXT("NightHeroStarIntensity"), &CVarNightSkyHero },
            { TEXT("NightDustContrast"), &CVarNightSkyDust },
            { TEXT("NightStarClusterStrength"), &CVarNightSkyClustering },
            { TEXT("NightHeroStarDensity"), &CVarNightSkyHeroDensity },
            { TEXT("NightHeroStarRadiusDeg"), &CVarNightSkyHeroRadius },
            { TEXT("NightHeroStarSaturation"), &CVarNightSkyHeroSaturation },
            { TEXT("NightHeroStarHalo"), &CVarNightSkyHeroHalo },
        };
        const UMaterial* Base = Sky.GetMaterial();
        for (const auto& Control : Controls)
        {
            float Value = Control.Override->GetValueOnGameThread();
            if ((!FMath::IsFinite(Value) || Value < 0.0f) &&
                (!Base || !Base->GetScalarParameterValue(FMaterialParameterInfo(Control.Parameter), Value)))
            {
                continue;
            }
            Sky.SetScalarParameterValue(Control.Parameter, Value);
        }

        const double Degrees = FMath::Fmod(double(CVarNightSkyYaw.GetValueOnGameThread()) +
            double(CVarNightSkyRotationRate.GetValueOnGameThread()) * GameTimeSec, 360.0);
        const float Radians = FMath::IsFinite(Degrees) ? float(FMath::DegreesToRadians(Degrees)) : 0.0f;
        float Sine, Cosine;
        FMath::SinCos(&Sine, &Cosine, Radians);
        Sky.SetVectorParameterValue(TEXT("NightSkyRotation"), FLinearColor(Cosine, Sine, 0.0f, 0.0f));
        Sky.SetScalarParameterValue(TEXT("NightSkyQualityTier"), float(FMath::Clamp(PresetTier, 0, 4)));
        Sky.SetScalarParameterValue(TEXT("NightGemStars"), float(CVarGemStars.GetValueOnGameThread() != 0));
        Sky.SetScalarParameterValue(TEXT("NightCirrusCapture"), float(CVarCaptureCirrus.GetValueOnGameThread() != 0));
#if !UE_BUILD_SHIPPING
        // The default texture is reported until the asynchronous platform data is ready.
        static bool bLoggedGalaxyFormat = false;
        if (!bLoggedGalaxyFormat && Base)
        {
            UTexture* Asset = nullptr;
            if (Base->GetTextureParameterValue(FMaterialParameterInfo(TEXT("NightGalaxyMap")), Asset))
            {
                if (const UTexture2D* Galaxy = Cast<UTexture2D>(Asset); Galaxy && Galaxy->GetSizeX() == 2048)
                {
                    UE_LOG(LogMinecraftBridgeEnvironment, Display, TEXT("BridgeNightGalaxy %dx%d %s"),
                        Galaxy->GetSizeX(), Galaxy->GetSizeY(), GPixelFormats[Galaxy->GetPixelFormat()].Name);
                    bLoggedGalaxyFormat = true;
                }
            }
        }
#endif
    }

    TAutoConsoleVariable<float> CVarCloudCoverage(TEXT("mcue.Clouds.Coverage"), 0.5f,
        TEXT("Fair-weather low cumulus coverage (0..1). Rain and thunder override it."));
    TAutoConsoleVariable<float> CVarMidCloudAmount(TEXT("mcue.Clouds.MidLayer"), 1.0f,
        TEXT("Middle cloud bank density in the weather material (0 = off, 1 = default, up to 2)."));
    TAutoConsoleVariable<float> CVarCirrusAmount(TEXT("mcue.Clouds.Cirrus"), 1.0f,
        TEXT("High-altitude cirrus amount (0 = off, 1 = default, up to 4 = denser)."));
    TAutoConsoleVariable<float> CVarNightCirrusAmount(TEXT("mcue.Clouds.NightCirrusAmount"), 0.70f,
        TEXT("9 km cirrus density at night relative to day."));
    TAutoConsoleVariable<float> CVarNightCirrusSH(TEXT("mcue.Clouds.NightCirrusSHStrength"), 0.12f,
        TEXT("Diffuse sky irradiance scattered by night cirrus."));
    TAutoConsoleVariable<float> CVarNightCloudSH(TEXT("mcue.Clouds.NightCloudSHStrength"), 0.48f,
        TEXT("Mix of directional sky irradiance at cloud tops and translucent edges."));
    TAutoConsoleVariable<float> CVarNightCloudSHCeiling(TEXT("mcue.Clouds.NightCloudSHLumaCeiling"), 0.70f,
        TEXT("Scene-linear diffuse radiance limit for cloud sky lighting."));
    TAutoConsoleVariable<float> CVarMoonHalo22(TEXT("mcue.Clouds.NightMoonHalo22Intensity"), 0.16f,
        TEXT("22 degree moon halo from ice crystals in the 9 km cirrus layer."));
    TAutoConsoleVariable<float> CVarCloudPearl(TEXT("mcue.Clouds.NightCloudIridescenceStrength"), 0.68f,
        TEXT("Pearlescent diffraction proxy on thin upper volume-cloud edges near the moon."));

    void SetCloudLight(UMaterialInstanceDynamic& Material, const FBridgeAuroraCloudLight& Light, float Strength)
    {
        Material.SetScalarParameterValue(TEXT("CloudSHStrength"), Light.bValid ? Strength : 0.0f);
        if (!Light.bValid)
            return;

        static const FName Names[] = {TEXT("CloudSH0"), TEXT("CloudSHX"), TEXT("CloudSHY"), TEXT("CloudSHZ")};
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(Names); ++Index)
        {
            const FVector3f& Band = Light.Bands[Index];
            Material.SetVectorParameterValue(Names[Index], FLinearColor(Band.X, Band.Y, Band.Z));
        }
        Material.SetScalarParameterValue(TEXT("CloudSHCeiling"), FMath::Clamp(CVarNightCloudSHCeiling.GetValueOnGameThread(), 0.01f, 8.0f));
    }

#if !UE_BUILD_SHIPPING
    TAutoConsoleVariable<int32> CVarNativeCloudPreview(TEXT("mcue.Clouds.PreviewNative"), 0,
        TEXT("Cloud material preview: 0 = production clouds, 1 = single-layer Epic fallback."));
    TAutoConsoleVariable<int32> CVarCloudFixture(TEXT("mcue.Clouds.Fixture"), 0,
        TEXT("Benchmark layer override: 0=normal, 1=clear sky, 2=cirrus only, 3=volume only, 4=cirrus and volume, 5=plane."));

    bool PollCloudSunOverride(TOptional<FVector>& Override, double& NextRead)
    {
        static const FString Path = []
        {
            FString Value;
            FParse::Value(FCommandLine::Get(), TEXT("BridgeCloudSunFile="), Value);
            return Value;
        }();
        const double Now = FPlatformTime::Seconds();
        if (Path.IsEmpty() || Now < NextRead)
        {
            return false;
        }
        NextRead = Now + 0.25;

        FString Text;
        const int64 Bytes = IFileManager::Get().FileSize(*Path);
        if (Bytes <= 0 || Bytes > 128 || !FFileHelper::LoadFileToString(Text, *Path))
        {
            return false;
        }
        Text.TrimStartAndEndInline();
        TOptional<FVector> Requested;
        if (!Text.Equals(TEXT("off"), ESearchCase::IgnoreCase))
        {
            TArray<FString> Words;
            Text.ParseIntoArrayWS(Words);
            double Elevation = 0.0;
            double Azimuth = -33.0;
            if (Words.IsEmpty() || Words.Num() > 2 ||
                !LexTryParseString(Elevation, *Words[0]) || !FMath::IsFinite(Elevation) ||
                FMath::Abs(Elevation) > 90.0 ||
                (Words.Num() == 2 && !LexTryParseString(Azimuth, *Words[1])) ||
                !FMath::IsFinite(Azimuth) || FMath::Abs(Azimuth) > 360.0)
            {
                return false;
            }
            Requested = FRotator(Elevation, Azimuth, 0.0).Vector();
        }
        if (Requested == Override)
        {
            return false;
        }
        Override = Requested;
        return true;
    }
#endif

    constexpr uint8 FaceSource = 0x40;
    constexpr uint8 FaceMask = 0x3f;
    constexpr uint8 CoveredFace = 0x80;
    constexpr int8 CenterSource = -1;
    const FIntVector FaceNormals[] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    constexpr int32 FaceCount = UE_ARRAY_COUNT(FaceNormals);

    TAutoConsoleVariable<int32> CVarWaterP1(TEXT("mc.Water.P1"), 1,
        TEXT("Enable face-aware water rendering. 0 selects the P0 material response."));
    TAutoConsoleVariable<int32> CVarWaterDebug(TEXT("mc.Water.Debug"), 0,
        TEXT("Water debug: 1 face, 2 flow, 3 shore distance, 4 height validity, 5 aeration, 6 shore wetness, 7 rain, 8 ripple height, 9 ripple foam, 10 WPO."));
    TAutoConsoleVariable<int32> CVarHeldLight(TEXT("mc.HeldLight"), 1,
        TEXT("Enable the local player's held-item light proxy."));
    TAutoConsoleVariable<int32> CVarWaterP3(TEXT("mc.Water.P3"), 1,
        TEXT("Enable interactive water ripples and allow surface particles."));
    TAutoConsoleVariable<int32> CVarWaterP3Wpo(TEXT("mc.Water.P3.WPO"), 1,
        TEXT("Enable shore-locked vertical water displacement on High and Ultra."));
    TAutoConsoleVariable<int32> CVarWaterFoam(TEXT("mc.Water.Foam"), 0,
        TEXT("Render foam at shores, wave crests, wakes, and waterfalls."));
#if !UE_BUILD_SHIPPING
    TAutoConsoleVariable<int32> CVarTerrainPuddleMotion(TEXT("mcue.TerrainPuddles.Motion"), 1,
        TEXT("Development comparison of terrain puddles with wind waves and footsteps (0 disables both)."));
#endif
    TAutoConsoleVariable<int32> CVarP2FlatInterface(TEXT("mc.Water.P2.FlatInterface"), 0,
        TEXT("Use the exact mesh normal for a flat-interface optics comparison."));
    TAutoConsoleVariable<int32> CVarWaterInterface(TEXT("mc.Water.UnderwaterInterface"), 1,
        TEXT("Water-to-air transmission and total internal reflection for visible free surfaces."));
    constexpr int32 PrecipGridSize = 256;
    constexpr int32 PrecipGridHalfChunks = 8; // 8 chunks = 128 blocks radius
    constexpr uint8 PrecipNone = 0;
    constexpr uint8 PrecipRain = 1;
    constexpr uint8 PrecipSnow = 2;

    bool TerrainPuddleMotionEnabled(int32 Tier)
    {
#if !UE_BUILD_SHIPPING
        if (CVarTerrainPuddleMotion.GetValueOnGameThread() == 0)
        {
            return false;
        }
#endif
        return BridgeQuality::RainWetnessMode() >= 2 && BridgeQuality::WaterP3Enabled(Tier) &&
            CVarWaterP3.GetValueOnGameThread() != 0;
    }

    float AuthoritativeSurfaceRain(const BridgeWire::FEnvironmentState& State)
    {
        using namespace BridgeWire;
        const bool bRain = (State.Flags & WeatherCapabilityKnown) != 0
            ? (State.Flags & (WeatherCapabilityAllowed | WeatherRaining)) == (WeatherCapabilityAllowed | WeatherRaining)
            : State.Dimension == EDimension::Overworld && State.GlobalRain > 0.2f;
        return bRain ? State.GlobalRain : 0.0f;
    }

    void UploadPrecipitationTexture(UTexture2D& Texture, TArray<FFloat16Color>&& Pixels)
    {
        if (!Texture.GetResource())
        {
            return;
        }
        struct FGridUpload
        {
            FUpdateTextureRegion2D Region{0, 0, 0, 0, PrecipGridSize, PrecipGridSize};
            TArray<FFloat16Color> Data;
        };
        FGridUpload* Upload = new FGridUpload;
        Upload->Data = MoveTemp(Pixels);
        Texture.UpdateTextureRegions(0, 1, &Upload->Region, PrecipGridSize * sizeof(FFloat16Color),
            sizeof(FFloat16Color), reinterpret_cast<uint8*>(Upload->Data.GetData()),
            [Upload](uint8*, const FUpdateTextureRegion2D*) { delete Upload; });
    }

    constexpr double BlockLightDistance = 80.0;
    constexpr float BlockLightFadeSeconds = FBridgeLightingLod::FadeSeconds;
    constexpr double MinBlockLightSelectionInterval = 0.065;
    constexpr int32 FallbackShadowBlends = 4;
    constexpr int32 FallbackShadowLights = 8;
    constexpr float MinBlockLightIntensity = 0.005f;

    float LocalShadowWeight(double Distance, int32 Range)
    {
        if (Range <= 0) return 1.0f;
        return float(1.0 - FMath::SmoothStep(FMath::Max(0.0, Range - 8.0), double(Range), Distance));
    }

    FIntVector SlotKey(const FIntVector& Block, int8 Slot)
    {
        // Height is bounded by the world message. X/Z retain the full world-border range.
        static_assert(8 + BridgeWire::MaxMaterialPatches <= 64);
        return FIntVector(Block.X, Block.Y * 64 + Slot + 1, Block.Z);
    }

    float Hash01(uint32 Seed)
    {
        Seed = (Seed ^ 61u) ^ (Seed >> 16);
        Seed *= 9u;
        Seed ^= Seed >> 4;
        Seed *= 0x27d4eb2du;
        Seed ^= Seed >> 15;
        return float(Seed & 0x00FFFFFFu) / float(0x01000000u);
    }

    UMaterialInstanceDynamic* LoadCloudVolume(UObject* Owner, const TCHAR* Path)
    {
        UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, Path);
        UMaterial* Base = Material ? Material->GetMaterial() : nullptr;
        if (!Base || Base->MaterialDomain != MD_Volume || !Base->GetUsageByFlag(MATUSAGE_VolumetricCloud))
        {
            return nullptr;
        }
        Material->EnsureIsComplete();
        return Material->IsComplete() ? UMaterialInstanceDynamic::Create(Material, Owner) : nullptr;
    }

    void SetOptionalCVarInt(const TCHAR* Name, int32 Value)
    {
        if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name))
        {
            static const FName Tag(TEXT("MinecraftBridgeAtmosphere"));
            Var->Set(Value, ECVF_SetByGameOverride, Tag);
        }
    }

    void SetOptionalCVarFloat(const TCHAR* Name, float Value)
    {
        if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name))
        {
            static const FName Tag(TEXT("MinecraftBridgeAtmosphere"));
            Var->Set(Value, ECVF_SetByGameOverride, Tag);
        }
    }
}

void ABridgeViewer::CreateEnvironmentComponents()
{
    TerrainSun = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("MinecraftSun"));
    TerrainMoon = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("MinecraftMoon"));
    EndKeyLight = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("EndKeyLight"));
    TerrainAtmosphere = CreateDefaultSubobject<USkyAtmosphereComponent>(TEXT("MinecraftAtmosphere"));
    TerrainSkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("MinecraftSkyLight"));
    TerrainClouds = CreateDefaultSubobject<UVolumetricCloudComponent>(TEXT("MinecraftClouds"));
    TerrainFog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("MinecraftHeightFog"));
    TerrainSkyDome = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("MinecraftSkyDome"));
    RainMesh = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("MinecraftRainMesh"));
    SnowMesh = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("MinecraftSnowMesh"));
    LightningMesh = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("MinecraftLightningMesh"));
    LightningLight = CreateDefaultSubobject<UPointLightComponent>(TEXT("MinecraftLightningLight"));

    USceneComponent* Components[] = {
        TerrainSun, TerrainMoon, EndKeyLight, TerrainAtmosphere, TerrainSkyLight, TerrainClouds, TerrainFog,
        TerrainSkyDome, RainMesh, SnowMesh, LightningMesh, LightningLight
    };
    for (USceneComponent* Component : Components)
    {
        Component->SetupAttachment(RootComponent);
        Component->SetMobility(EComponentMobility::Movable);
        Component->SetVisibility(false);
    }

    for (UDirectionalLightComponent* Light : {TerrainSun.Get(), TerrainMoon.Get()})
    {
        Light->SetCastShadows(true);
        Light->SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
        Light->SetAtmosphereSunLight(true);
        Light->bAllowMegaLights = false;
        Light->ContactShadowLengthInWS = true;
        Light->ContactShadowLength = 65.0f;
        Light->ContactShadowCastingIntensity = 0.72f;
        Light->ContactShadowNonCastingIntensity = 0.0f;
    }

    // Physical sunlight: keep color near neutral white so SkyAtmosphere drives authentic sunset reds/golds.
    TerrainSun->SetAtmosphereSunLightIndex(0);
    TerrainSun->SetLightSourceAngle(SunAngularDiameter);
    TerrainSun->SetLightColor(FLinearColor(1.0f, 0.985f, 0.96f));
    TerrainSun->SetAtmosphereSunDiskColorScale(FLinearColor(0.002f, 0.002f, 0.002f));
    TerrainSun->bCastCloudShadows = true;
    TerrainSun->CloudShadowOnSurfaceStrength = 0.68f;
    TerrainSun->CloudShadowOnAtmosphereStrength = 0.0f;
    TerrainSun->CloudShadowExtent = 12.0f;
    TerrainSun->SetVolumetricScatteringIntensity(1.65f);

    TerrainMoon->SetAtmosphereSunLightIndex(1);
    TerrainMoon->SetLightSourceAngle(0.55f);
    TerrainMoon->SetLightColor(FLinearColor(0.56f, 0.72f, 1.0f));
    // SkyDome renders the detailed cratered 8-phase moon disk; suppress the engine's harsh flat disk.
    TerrainMoon->SetAtmosphereSunDiskColorScale(FLinearColor::Black);
    TerrainMoon->SetVolumetricScatteringIntensity(0.18f);
    TerrainMoon->SetBloomScale(0.0f);
    TerrainMoon->SetBloomMaxBrightness(1.5f);
    TerrainMoon->SetBloomTint(FColor(198, 221, 255));

    // The Overworld light function masks receivers with packed Minecraft sky light.
    // End terrain has no sky-light channel.
    EndKeyLight->SetCastShadows(true);
    EndKeyLight->SetCastVolumetricShadow(true);
    EndKeyLight->SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
    EndKeyLight->SetAtmosphereSunLight(false);
    EndKeyLight->bAllowMegaLights = false;
    EndKeyLight->SetIntensity(EndKeyIlluminance);
    EndKeyLight->SetLightSourceAngle(2.0f);
    EndKeyLight->SetDynamicShadowCascades(4);
    EndKeyLight->SetDynamicShadowDistanceMovableLight(22000.0f);
    EndKeyLight->ContactShadowLengthInWS = true;
    EndKeyLight->ContactShadowLength = 65.0f;
    EndKeyLight->ContactShadowCastingIntensity = 0.72f;
    EndKeyLight->SetVolumetricScatteringIntensity(3.4f);

    // Physical Earth-scale atmosphere with enriched ozone absorption (deep cobalt zenith + burning amber sunsets).
    TerrainAtmosphere->TransformMode = ESkyAtmosphereTransformMode::PlanetTopAtComponentTransform;
    TerrainAtmosphere->SetRelativeLocation(GroundAtmosphereLocation);
    GroundAtmosphereAlbedo = TerrainAtmosphere->GroundAlbedo;
    TerrainAtmosphere->SetRayleighScatteringScale(0.037f);
    TerrainAtmosphere->SetRayleighScattering(FLinearColor(0.248f, 0.490f, 1.0f));
    TerrainAtmosphere->SetMieScatteringScale(ClearMieScale);
    TerrainAtmosphere->SetMieScattering(FLinearColor(1.0f, 0.90f, 0.62f));
    TerrainAtmosphere->SetMieAnisotropy(ClearMieAnisotropy);
    TerrainAtmosphere->SetMieExponentialDistribution(0.76f);
    TerrainAtmosphere->SetMieAbsorptionScale(0.00082f);
    TerrainAtmosphere->OtherTentDistribution.TipAltitude = 24.0f;
    TerrainAtmosphere->OtherTentDistribution.TipValue = 1.0f;
    TerrainAtmosphere->OtherTentDistribution.Width = 15.0f;
    TerrainAtmosphere->SetOtherAbsorptionScale(0.0038f);
    TerrainAtmosphere->SetOtherAbsorption(FLinearColor(0.145f, 1.0f, 0.022f));
    TerrainAtmosphere->SetHeightFogContribution(1.0f);
    TerrainAtmosphere->SetAerialPespectiveViewDistanceScale(ClearAerialDistanceScale);
    TerrainAtmosphere->SetSkyAndAerialPerspectiveLuminanceFactor(SkyAndAerialLuminance);

    // Real-time captured skylight with cloud AO so lakes mirror sunset clouds and overcast shifts accurately.
    TerrainSkyLight->SetRealTimeCapture(true);
    TerrainSkyLight->bCloudAmbientOcclusion = true;
    TerrainSkyLight->CloudAmbientOcclusionStrength = 0.48f;
    TerrainSkyLight->CloudAmbientOcclusionMapResolutionScale = 0.5f;
    TerrainSkyLight->bLowerHemisphereIsBlack = false;
    TerrainSkyLight->SetLowerHemisphereColor(OverworldSkyLowerColor);
    TerrainSkyLight->CubemapResolution = 256;

    TerrainFog->SetRelativeLocation(GroundFogLocation);
    TerrainFog->SetVolumetricFogDistance(20000.0f);
    TerrainFog->SetVolumetricFogScatteringDistribution(0.58f);

    TerrainClouds->SetLayerBottomAltitude(1.6f);
    TerrainClouds->SetLayerHeight(RealtimeCloudLayerHeightKm);
    TerrainClouds->SetTracingStartMaxDistance(85.0f);
    TerrainClouds->TracingMaxDistanceMode = EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
    TerrainClouds->SetTracingMaxDistance(VolumeCloudTraceDistanceKm);
    TerrainClouds->SetShadowTracingDistance(6.0f);
    TerrainClouds->SetStopTracingTransmittanceThreshold(0.003f);
    TerrainClouds->SetbUsePerSampleAtmosphericLightTransmittance(true);
    // These component scales leave both real-time presets capped by their renderer CVars.
    TerrainClouds->SetViewSampleCountScale(4.5f);
    TerrainClouds->SetShadowViewSampleCountScale(2.4f);
    TerrainClouds->SetVisibleInRealTimeSkyCaptures(false);
    TerrainClouds->SetGroundAlbedo(FColor(121, 113, 106));

    // SkyDome sphere (Material has IsSky=true, TwoSided=true). Bind in CDO so Shipping Cook always packages SM_SkySphere.
    static ConstructorHelpers::FObjectFinder<UStaticMesh> SkySphereMesh(TEXT("/Engine/EngineSky/SM_SkySphere.SM_SkySphere"));
    if (SkySphereMesh.Succeeded())
    {
        TerrainSkyDome->SetStaticMesh(SkySphereMesh.Object);
    }
    TerrainSkyDome->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    TerrainSkyDome->SetCastShadow(false);
    TerrainSkyDome->bAffectDistanceFieldLighting = false;
    TerrainSkyDome->bAffectDynamicIndirectLighting = false;
    if (const UStaticMesh* Sphere = TerrainSkyDome->GetStaticMesh())
    {
        constexpr double DomeRadiusCm = 1.0e8;
        TerrainSkyDome->SetRelativeScale3D(FVector(DomeRadiusCm / Sphere->GetBounds().SphereRadius));
    }

    for (UProceduralMeshComponent* EffectMesh : {RainMesh.Get(), SnowMesh.Get(), LightningMesh.Get()})
    {
        EffectMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        EffectMesh->SetCastShadow(false);
        EffectMesh->bAffectDistanceFieldLighting = false;
        EffectMesh->bAffectDynamicIndirectLighting = false;
        EffectMesh->bCastDynamicShadow = false;
    }

    LightningLight->SetIntensityUnits(ELightUnits::Lumens);
    LightningLight->SetLightColor(FLinearColor(0.68f, 0.82f, 1.0f));
    LightningLight->SetCastShadows(false);
    LightningLight->SetAttenuationRadius(18000.0f);
    LightningLight->SetSourceRadius(300.0f);
    LightningLight->SetVolumetricScatteringIntensity(3.5f);
}

void ABridgeViewer::ConfigureEnvironment()
{
    if (auto* SolarReceiver = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McSunCausticsLF.M_McSunCausticsLF")))
    {
        for (UDirectionalLightComponent* Light : {TerrainSun.Get(), TerrainMoon.Get()})
        {
            Light->SetLightFunctionMaterial(SolarReceiver);
            // The receiver mask must outlive the fade of the last shadow cascade.
            Light->SetLightFunctionFadeDistance(1.e9f);
            Light->SetLightFunctionDisabledBrightness(1.0f);
        }
    }
    RealtimeCloudMaterial = LoadCloudVolume(this, TEXT("/Game/CloudStudy/M_CloudStudy.M_CloudStudy"));
    CloudMaterial = LoadCloudVolume(this, TEXT("/Game/Bridge/MI_EpicCloudLayers.MI_EpicCloudLayers"));
    StockCloudMaterial = LoadCloudVolume(this, TEXT("/Game/Bridge/MI_McStockCloudVolume.MI_McStockCloudVolume"));
    SpaceRealtimeCloudMaterial = LoadCloudVolume(this, TEXT("/Game/CloudStudy/MI_McSpaceCloudStudy.MI_McSpaceCloudStudy"));
    SpaceWeatherCloudMaterial = LoadCloudVolume(this, TEXT("/Game/Bridge/MI_McSpaceEpicCloudLayers.MI_McSpaceEpicCloudLayers"));
    SpaceStockCloudMaterial = LoadCloudVolume(this, TEXT("/Game/Bridge/MI_McSpaceStockCloudVolume.MI_McSpaceStockCloudVolume"));
    for (UMaterialInstanceDynamic* Volume : {RealtimeCloudMaterial.Get(), CloudMaterial.Get(),
        SpaceRealtimeCloudMaterial.Get(), SpaceWeatherCloudMaterial.Get()})
    {
        if (Volume)
            Volume->SetScalarParameterValue(TEXT("CloudTraceDistanceKm"), VolumeCloudTraceDistanceKm);
    }
    TerrainClouds->SetMaterial(nullptr);

    if (UMaterialInterface* SkyBase = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McSkyDome.M_McSkyDome")))
    {
        SkyBase->EnsureIsComplete();
        SkyDomeMaterial = UMaterialInstanceDynamic::Create(SkyBase, this);
        SkyDomeMaterial->SetScalarParameterValue(TEXT("SunAngularDiameterDegrees"), SunAngularDiameter);
        TerrainSkyDome->SetMaterial(0, SkyDomeMaterial);
    }

    const auto LoadSkyVariant = [this](const TCHAR* Path) -> UMaterialInstanceDynamic*
    {
        UMaterialInterface* Asset = LoadObject<UMaterialInterface>(nullptr, Path);
        if (const UMaterial* Base = Asset ? Asset->GetMaterial() : nullptr; Base && Base->bIsSky)
        {
            Asset->EnsureIsComplete();
            if (Asset->IsComplete())
            {
                auto* Material = UMaterialInstanceDynamic::Create(Asset, this);
                Material->SetScalarParameterValue(TEXT("SunAngularDiameterDegrees"), SunAngularDiameter);
                return Material;
            }
        }
        return nullptr;
    };
    CirrusSkyMaterial = LoadSkyVariant(TEXT("/Game/CloudStudy/M_CirrusSky.M_CirrusSky"));
    SpaceSkyDomeMaterial = LoadSkyVariant(TEXT("/Game/Bridge/MI_McSpaceSkyDome.MI_McSpaceSkyDome"));
    SpaceCirrusSkyMaterial = LoadSkyVariant(TEXT("/Game/CloudStudy/MI_McSpaceCirrusSky.MI_McSpaceCirrusSky"));
    OrbitSkyDomeMaterial = LoadSkyVariant(TEXT("/Game/Bridge/MI_McOrbitSkyDome.MI_McOrbitSkyDome"));
    OrbitCirrusSkyMaterial = LoadSkyVariant(TEXT("/Game/CloudStudy/MI_McOrbitCirrusSky.MI_McOrbitCirrusSky"));
    const FVector GroundOriginKm = TerrainAtmosphere->GetComponentLocation() * 1.0e-5;
    for (UMaterialInstanceDynamic* Material : {CirrusSkyMaterial.Get(), SpaceCirrusSkyMaterial.Get()})
    {
        if (Material)
        {
            Material->SetVectorParameterValue(TEXT("PlanetGroundOriginKm"),
                FLinearColor(GroundOriginKm.X, GroundOriginKm.Y, GroundOriginKm.Z, 0.0f));
            Material->SetScalarParameterValue(TEXT("PlanetRadiusKm"), TerrainAtmosphere->BottomRadius);
        }
    }
    if (SkyDomeMaterial || CirrusSkyMaterial)
        Aurora = MakeUnique<FBridgeAurora>(GetWorld());

    UE_CLOG(!RealtimeCloudMaterial || !CirrusSkyMaterial, LogMinecraftBridgeEnvironment, Warning,
        TEXT("Could not load the complete real-time cumulus and cirrus materials."));
    UE_LOG(LogMinecraftBridgeEnvironment, Display, TEXT("BridgeCloudMaterials cumulus=%s cirrus=%s weather=%s"),
        *GetPathNameSafe(RealtimeCloudMaterial ? RealtimeCloudMaterial->GetMaterial() : nullptr),
        *GetPathNameSafe(CirrusSkyMaterial ? CirrusSkyMaterial->GetMaterial() : nullptr),
        *GetPathNameSafe(CloudMaterial ? CloudMaterial->GetMaterial() :
            (StockCloudMaterial ? StockCloudMaterial->GetMaterial() : nullptr)));

    if (UMaterialInterface* PrecipBase = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McPrecipitation.M_McPrecipitation")))
    {
        PrecipBase->EnsureIsComplete();
        RainMaterial = UMaterialInstanceDynamic::Create(PrecipBase, this);
        RainMaterial->SetScalarParameterValue(TEXT("PrecipMode"), 0.0f);
        RainMaterial->SetVectorParameterValue(TEXT("PrecipTint"), FLinearColor(0.76f, 0.84f, 0.94f, 0.52f));
        RainMesh->SetMaterial(0, RainMaterial);

        SnowMaterial = UMaterialInstanceDynamic::Create(PrecipBase, this);
        SnowMaterial->SetScalarParameterValue(TEXT("PrecipMode"), 1.0f);
        SnowMaterial->SetVectorParameterValue(TEXT("PrecipTint"), FLinearColor(0.94f, 0.97f, 1.0f, 0.82f));
        SnowMesh->SetMaterial(0, SnowMaterial);
    }

    if (UMaterialInterface* BoltBase = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McLightning.M_McLightning")))
    {
        BoltBase->EnsureIsComplete();
        LightningMaterial = UMaterialInstanceDynamic::Create(BoltBase, this);
        LightningMesh->SetMaterial(0, LightningMaterial);
    }

    // Create 256x256 FloatRGBA precipitation height + biome grid texture (512 KiB).
    PrecipGridTexture = UTexture2D::CreateTransient(PrecipGridSize, PrecipGridSize, PF_FloatRGBA);
    if (PrecipGridTexture)
    {
        PrecipGridTexture->SRGB = false;
        PrecipGridTexture->Filter = TF_Nearest;
        PrecipGridTexture->AddressX = TA_Clamp;
        PrecipGridTexture->AddressY = TA_Clamp;
        PrecipGridTexture->NeverStream = true;
        PrecipGridTexture->UpdateResource();
    }
    InitializeTerrainWetnessTextures(PrecipGridSize);

    // Build procedural 2D IES mask for single-face flush emitters (e.g. magma blocks in flat ground).
    CreateBlockLightProfiles();

    // Seed deterministic rain/snow particle pools around the camera.
    InitializeWaterGrid();

    constexpr int32 MaxRainPool = 2000;
    constexpr int32 MaxSnowPool = 1400;
    RainParticles.Reset(MaxRainPool);
    for (int32 I = 0; I < MaxRainPool; ++I)
    {
        const float Angle = Hash01(uint32(I * 3 + 11)) * 2.0f * UE_PI;
        const float Radius = FMath::Sqrt(Hash01(uint32(I * 3 + 17))) * 2600.0f; // 26m radius
        const float HeightZ = (Hash01(uint32(I * 3 + 23)) - 0.35f) * 2800.0f;
        RainParticles.Add({
            FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, HeightZ),
            0.82f + 0.38f * Hash01(uint32(I * 5 + 31)),
            Hash01(uint32(I * 7 + 43)) * 6.283185f
        });
    }
    SnowParticles.Reset(MaxSnowPool);
    for (int32 I = 0; I < MaxSnowPool; ++I)
    {
        const float Angle = Hash01(uint32(I * 3 + 101)) * 2.0f * UE_PI;
        const float Radius = FMath::Sqrt(Hash01(uint32(I * 3 + 107))) * 3000.0f; // 30m radius
        const float HeightZ = (Hash01(uint32(I * 3 + 113)) - 0.35f) * 2600.0f;
        SnowParticles.Add({
            FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, HeightZ),
            0.70f + 0.60f * Hash01(uint32(I * 5 + 127)),
            Hash01(uint32(I * 7 + 139)) * 6.283185f
        });
    }

    CreateExposureAssets();

    // Calibrated post-processing baseline: center-weighted metering, perceptual bias curve,
    // tight histogram precision, and bilateral local exposure for simultaneous highlight/shadow clarity.
    FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
    Post.bOverride_AutoExposureMethod = true;
    Post.AutoExposureMethod = EAutoExposureMethod::AEM_Histogram;
    Post.bOverride_HistogramLogMin = Post.bOverride_HistogramLogMax = true;
    Post.HistogramLogMin = -1.0f;
    Post.HistogramLogMax = 15.0f;
    Post.bOverride_AutoExposureLowPercent = Post.bOverride_AutoExposureHighPercent = true;
    Post.AutoExposureLowPercent = 45.0f;
    Post.AutoExposureHighPercent = 82.0f;
    Post.bOverride_AutoExposureMeterMask = ExposureMeterMask != nullptr;
    Post.AutoExposureMeterMask = ExposureMeterMask;
    Post.bOverride_AutoExposureBiasCurve = ExposureBiasCurve != nullptr;
    Post.AutoExposureBiasCurve = ExposureBiasCurve;
    Post.bOverride_AutoExposureMinBrightness = Post.bOverride_AutoExposureMaxBrightness = true;
    Post.AutoExposureMinBrightness = 2.0f;
    Post.AutoExposureMaxBrightness = 12.6f;
    Post.bOverride_AutoExposureBias = true;
    Post.AutoExposureBias = 0.0f;
    Post.bOverride_AutoExposureSpeedUp = Post.bOverride_AutoExposureSpeedDown = true;
    Post.AutoExposureSpeedUp = 4.0f;
    Post.AutoExposureSpeedDown = 2.5f;
    Post.bOverride_BloomIntensity = true;
    Post.BloomIntensity = 0.28f;
    Post.bOverride_BloomThreshold = true;
    Post.BloomThreshold = 1.35f;
    Post.bOverride_LocalExposureMethod = true;
    Post.LocalExposureMethod = ELocalExposureMethod::Bilateral;
    Post.bOverride_LocalExposureHighlightContrastScale = true;
    Post.bOverride_LocalExposureShadowContrastScale = true;
    Post.bOverride_LocalExposureDetailStrength = true;
    Post.LocalExposureDetailStrength = 1.0f;
    Post.bOverride_LocalExposureBlurredLuminanceBlend = true;
    Post.LocalExposureBlurredLuminanceBlend = 0.45f;
    Post.bOverride_LocalExposureBlurredLuminanceKernelSizePercent = true;
    Post.LocalExposureBlurredLuminanceKernelSizePercent = 40.0f;
    Post.bOverride_LocalExposureHighlightThreshold = true;
    Post.LocalExposureHighlightThreshold = 0.35f;
    Post.bOverride_LocalExposureShadowThreshold = true;
    Post.LocalExposureShadowThreshold = 0.35f;
    Post.bOverride_LumenFrontLayerTranslucencyReflections = true;
    Post.LumenFrontLayerTranslucencyReflections = true;
    RefreshEnvironmentQuality();
}

void ABridgeViewer::CreateExposureAssets()
{
    // Perceptual exposure compensation curve (EV100 -> EV bias):
    // Keeps nights and unlit caves naturally dark instead of over-boosting to grey,
    // keeps interiors/dusk clear, keeps bright days vibrant, and rolls off extreme glare.
    ExposureBiasCurve = NewObject<UCurveFloat>(this);
    if (ExposureBiasCurve)
    {
        FRichCurve& Curve = ExposureBiasCurve->FloatCurve;
        const auto AddKey = [&Curve](float EV, float Bias)
        {
            const FKeyHandle Handle = Curve.AddKey(EV, Bias);
            Curve.SetKeyInterpMode(Handle, RCIM_Cubic);
            Curve.SetKeyTangentMode(Handle, RCTM_Auto);
        };
        AddKey(-2.0f, -0.35f);
        AddKey( 1.5f, -0.025f);
        AddKey( 3.0f,  0.0f);
        AddKey( 4.8f,  0.05f);
        AddKey( 8.2f,  0.10f);
        AddKey(10.3f,  0.35f);
        AddKey(12.2f,  0.31f);
        AddKey(14.5f, -0.25f);
    }

    // Center-weighted metering mask slightly below horizon (u=0.50, v=0.56) so top-edge sky
    // and screen-border blocks/torches do not violently pump exposure as the player looks around.
    constexpr int32 MaskSize = 64;
    TArray<uint8> Pixels;
    Pixels.SetNumUninitialized(MaskSize * MaskSize * 4);
    for (int32 Y = 0; Y < MaskSize; ++Y)
    {
        const float V = (float(Y) + 0.5f) / float(MaskSize); // 0 = top (sky), 1 = bottom (ground)
        const float SkyDamp = FMath::Lerp(0.22f, 1.0f, FMath::SmoothStep(0.0f, 0.34f, V));
        for (int32 X = 0; X < MaskSize; ++X)
        {
            const float U = (float(X) + 0.5f) / float(MaskSize);
            const float Dx = (U - 0.50f) / 0.42f;
            const float Dy = (V - 0.56f) / 0.36f;
            const float CenterWeight = FMath::Exp(-0.5f * (Dx * Dx + Dy * Dy));
            const float Weight = FMath::Clamp(FMath::Lerp(0.22f, 1.0f, CenterWeight) * SkyDamp, 0.14f, 1.0f);
            const uint8 ByteVal = uint8(FMath::Clamp(FMath::RoundToInt(Weight * 255.0f), 0, 255));
            const int32 Idx = (Y * MaskSize + X) * 4;
            Pixels[Idx + 0] = ByteVal;
            Pixels[Idx + 1] = ByteVal;
            Pixels[Idx + 2] = ByteVal;
            Pixels[Idx + 3] = 255;
        }
    }
    ExposureMeterMask = UTexture2D::CreateTransient(MaskSize, MaskSize, PF_B8G8R8A8, NAME_None,
        TConstArrayView64<uint8>(Pixels.GetData(), Pixels.Num()));
    if (ExposureMeterMask)
    {
        ExposureMeterMask->SRGB = false;
        ExposureMeterMask->Filter = TF_Bilinear;
        ExposureMeterMask->AddressX = TA_Clamp;
        ExposureMeterMask->AddressY = TA_Clamp;
        ExposureMeterMask->NeverStream = true;
        ExposureMeterMask->UpdateResource();
    }
}

TOptional<ABridgeViewer::FRoofSample> ABridgeViewer::SampleRoofCoverage() const
{
    if (!bPrecipGridReady || ChunkPrecipData.IsEmpty())
    {
        return {};
    }

    // The tent reaches zero exactly where columns enter and leave the 4x4 footprint.
    const FVector2d Eye(CameraPositionMC.X - 0.5, CameraPositionMC.Z - 0.5);
    const FIntPoint Cell(FMath::FloorToInt32(Eye.X), FMath::FloorToInt32(Eye.Y));
    FRoofSample Roof;
    float WeightSum = 0.0f;
    for (int32 Dz = -1; Dz <= 2; ++Dz)
    {
        for (int32 Dx = -1; Dx <= 2; ++Dx)
        {
            const FIntPoint Column = Cell + FIntPoint(Dx, Dz);
            int32 TopY;
            uint8 BiomeType;
            if (!SamplePrecipColumn(Column.X, Column.Y, TopY, BiomeType))
            {
                continue;
            }
            const float Weight = (2.0f - float(FMath::Abs(Eye.X - Column.X))) *
                (2.0f - float(FMath::Abs(Eye.Y - Column.Y)));
            const float Overhead = float(TopY - CameraPositionMC.Y);
            WeightSum += Weight;
            Roof.Cover += Weight * FMath::SmoothStep(0.8f, 2.4f, Overhead);
            Roof.Depth += Weight * FMath::SmoothStep(4.0f, 20.0f, Overhead);
        }
    }
    // The complete filter weighs 16. Keep the prior target until the footprint is available.
    if (WeightSum < 16.0f - UE_KINDA_SMALL_NUMBER)
    {
        return {};
    }
    return FRoofSample{Roof.Cover / WeightSum, Roof.Depth / WeightSum};
}

float ABridgeViewer::UpdateCaveOutdoorLighting(float DeltaSeconds, bool bOverworldAir, const TOptional<FRoofSample>& Roof)
{
    float& OutdoorLighting = ExposureSim.CaveOutdoorLighting;
    if (DeltaSeconds <= 0.0f || CameraFrames == 0)
    {
        return OutdoorLighting;
    }
    if (!bOverworldAir)
    {
        OutdoorLighting = 1.0f;
        return OutdoorLighting;
    }

    const uint8 Flags = Environment->Flags;
    if (Roof && (Flags & BridgeWire::CameraSkyLightKnown) != 0)
    {
        const uint8 SkyBand = Flags >> BridgeWire::CameraSkyLightBandShift;
        const bool bHasSkyLight = (Flags & BridgeWire::CameraSkyLightZero) == 0;
        const float SkyVisibility = SkyBand != 0 ? FMath::SmoothStep(0.0f, 4.0f, float(SkyBand)) : float(bHasSkyLight);
        ExposureSim.CaveOutdoorTarget = FMath::Lerp(1.0f, SkyVisibility, Roof->Depth);
    }
    const float Target = ExposureSim.CaveOutdoorTarget;
    const float Alpha = 1.0f - FMath::Exp(-8.0f * DeltaSeconds);
    OutdoorLighting = ExposureSim.bResetExposureSmoothing ? Target : FMath::Lerp(OutdoorLighting, Target, Alpha);
    if (FMath::IsNearlyEqual(OutdoorLighting, Target, 1.0f / 4096.0f))
    {
        OutdoorLighting = Target;
    }
    return OutdoorLighting;
}

void ABridgeViewer::UpdateCaveHitLighting(float OutdoorLighting, bool bEnd, const TOptional<FRoofSample>& Roof)
{
    // Streamed terrain has no mesh cards. In lit caves, off-screen reflectors
    // need hit lighting when screen traces cannot see the lit faces.
    const bool bActive = BridgeQuality::CaveHitLightingActive();
    bool bUseHitLighting = false;
    const bool bCovered = bEnd ? Roof.IsSet() && Roof->Cover > (bActive ? 0.35f : 0.55f)
        : OutdoorLighting < (bActive ? 0.20f : 0.02f);
    if (bCovered && BridgeQuality::HardwareGiEnabled())
    {
        const double RadiusSq = FMath::Square(bEnd || bActive ? 16.0 : 14.0);
        for (const auto& Pair : ActivePointLights)
        {
            const FVector Offset = FVector(Pair.Value.Block) + FVector(0.5) - CameraPositionMC;
            if (Pair.Value.Admission > 0.01f && Offset.SizeSquared() < RadiusSq)
            {
                bUseHitLighting = true;
                break;
            }
        }
    }
    BridgeQuality::SetCaveHitLighting(bUseHitLighting);
}

float ABridgeViewer::SampleWaterSkyExposure() const
{
    constexpr uint32 KnownWater = (1u << 26) | (1u << 27);
    constexpr uint32 OpenSky = 1u << 28;
    constexpr uint32 SaturatedDepth = 1u << 31;
    const FVector2d EyeInCellCenters(CameraPositionMC.X - 0.5, CameraPositionMC.Z - 0.5);
    const FIntPoint Corner(FMath::FloorToInt32(EyeInCellCenters.X), FMath::FloorToInt32(EyeInCellCenters.Y));
    const auto Sample = [this](FIntPoint Position) -> float
    {
        const uint32 Cell = WaterColumn(Position);
        if ((Cell & KnownWater) == KnownWater)
        {
            const double Surface = MinY + double(Cell & 2047u) + double((Cell >> 11) & 63u) / 64.0;
            const double Floor = FMath::CeilToDouble(Surface) - double((Cell >> 17) & 31u);
            const double Depth = Surface - CameraPositionMC.Y;
            // Match the layer containing the eye. A higher, open pool cannot light a separate cave.
            if (Depth >= -0.65 && (CameraPositionMC.Y >= Floor || (Cell & SaturatedDepth) != 0))
            {
                return (Cell & OpenSky) != 0 ? float(FMath::Exp(-0.045 * FMath::Max(0.0, Depth))) : 0.0f;
            }
        }
        int32 RoofY = MinY;
        uint8 BiomeType = PrecipNone;
        return SamplePrecipColumn(Position.X, Position.Y, RoofY, BiomeType) &&
            double(RoofY) <= CameraPositionMC.Y + 1.6 ? 1.0f : 0.0f;
    };
    return FMath::BiLerp(Sample(Corner), Sample(Corner + FIntPoint(1, 0)),
        Sample(Corner + FIntPoint(0, 1)), Sample(Corner + FIntPoint(1, 1)),
        float(EyeInCellCenters.X - Corner.X), float(EyeInCellCenters.Y - Corner.Y));
}

void ABridgeViewer::UpdateExposureSettings(float DeltaSeconds, float EnvBaseEV, bool bOverworld, bool bAir, float WaterWeight)
{
    WeatherSim.EnvBaseEV = EnvBaseEV;
    if (!Camera || CameraFrames == 0 || DeltaSeconds <= 0.0f)
    {
        return;
    }

    const bool bReset = ExposureSim.bResetExposureSmoothing;
#if !UE_BUILD_SHIPPING
    static const bool bTraceExposure = FParse::Param(FCommandLine::Get(), TEXT("BridgeExposureTrace"));
    UE_CLOG(bReset && bTraceExposure, LogMinecraftBridgeEnvironment, Display,
        TEXT("ExposureSeed at=%.6f scene=%u eye=(%.2f,%.2f,%.2f)"), FPlatformTime::Seconds(), SceneSerial,
        CameraPositionMC.X, CameraPositionMC.Y, CameraPositionMC.Z);
#endif
    ExposureSim.bResetExposureSmoothing = false;
    ExposureSim.Dimension = Environment->Dimension;
    ExposureSim.PreviousEyeMC = CameraPositionMC;
    const bool bOverworldAir = bOverworld && bAir;
    const bool bEnd = Environment->Dimension == BridgeWire::EDimension::End;
    const float TargetRoof = bOverworldAir ? FMath::Lerp(ExposureSim.RoofTarget, 1.0f, WaterWeight) : 1.0f;
    const float Alpha = 1.0f - FMath::Exp(-DeltaSeconds / ExposureTimeConstant);
    ExposureSim.UnderRoofBlend = bReset ? TargetRoof : FMath::Lerp(ExposureSim.UnderRoofBlend, TargetRoof, Alpha);
    ExposureSim.SmoothedFixedEV = bReset ? EnvBaseEV : FMath::Lerp(ExposureSim.SmoothedFixedEV, EnvBaseEV, Alpha);

    const int32 Mode = BridgeQuality::ExposureMode(); // 0=Fixed, 1=Auto, 2=Gentle
    const float UserBiasEV = BridgeQuality::ExposureBias();
    const float NightExposure = bOverworldAir
        ? NightLightingWeight(WeatherSim.SunDirection.Z) * (1.0f - WaterWeight) : 0.0f;
    // Share the smoothed outdoor-light transition with the cave exposure.
    const float CaveExposure = bOverworldAir
        ? FMath::SmoothStep(0.45f, 0.95f, 1.0f - ExposureSim.CaveOutdoorLighting) * (1.0f - WaterWeight) : 0.0f;
    const float RequestedLocalAmt = BridgeQuality::LocalExposureStrength() * 0.01f;
    const float DayToNightLocalScale = FMath::Lerp(1.0f, 0.50f, NightExposure);
    const float LocalAmt = RequestedLocalAmt * (bEnd ? 0.55f : FMath::Lerp(DayToNightLocalScale, 0.50f, CaveExposure));

    FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
    // The default 60% strength gives the calibrated daylight scales, and 0% stays neutral.
    const float LocalScale = LocalAmt / 0.60f;
    Post.LocalExposureHighlightContrastScale = 1.0f - 0.08f * LocalScale;
    Post.LocalExposureShadowContrastScale = 1.0f - 0.26f * LocalScale;

    const bool bGentle = (Mode == 2);
    float MinEV = 2.0f;
    float MaxEV = 12.6f;
    if (bOverworld && bAir)
    {
        const float OutdoorMinEV = FMath::Max(2.0f, EnvBaseEV - (bGentle ? 1.5f : 2.6f));
        // A nearby roof alone can be foliage. A cave needs substantial roof depth and little sky light.
        MinEV = FMath::Max(2.0f, OutdoorMinEV - 0.8f * ExposureSim.RoofTarget);
        MaxEV = FMath::Clamp(EnvBaseEV + (bGentle ? 0.5f : 0.7f), bGentle ? 4.8f : 5.6f, 12.6f);
    }
    else if (bOverworld && !bAir)
    {
        MinEV = FMath::Max(2.0f, EnvBaseEV - (bGentle ? 1.4f : 2.2f));
        MaxEV = FMath::Clamp(EnvBaseEV + (bGentle ? 1.0f : 1.6f), 4.6f, 11.2f);
    }
    else if (bEnd)
    {
        MinEV = 1.8f;
        MaxEV = 4.2f;
    }
    else
    {
        // Protect Nether cavern visibility around lava lakes.
        MinEV = bGentle ? 2.6f : 2.2f;
        MaxEV = FMath::Clamp(EnvBaseEV + (bGentle ? 1.6f : 2.6f), 5.6f, 7.2f);
    }
    if (WaterWeight > 0.0f && bOverworld && bAir)
    {
        const float WaterMinEV = FMath::Max(2.0f, EnvBaseEV - (bGentle ? 1.4f : 2.2f));
        const float WaterMaxEV = FMath::Clamp(EnvBaseEV + (bGentle ? 1.0f : 1.6f), 4.6f, 11.2f);
        MinEV = FMath::Lerp(MinEV, WaterMinEV, WaterWeight);
        MaxEV = FMath::Lerp(MaxEV, WaterMaxEV, WaterWeight);
    }
    MinEV = FMath::Lerp(MinEV, bGentle ? 1.45f : 1.2f, NightExposure);
    MaxEV = FMath::Lerp(MaxEV, bGentle ? 3.5f : 3.8f, NightExposure);
    MinEV = FMath::Min(MinEV, MaxEV - 0.5f);
    MinEV = FMath::Lerp(MinEV, bGentle ? 1.50f : 1.35f, CaveExposure);
    MaxEV = FMath::Lerp(MaxEV, bGentle ? 2.30f : 2.45f, CaveExposure);

    // UE clamps the smoothed eye adaptation to these bounds every frame. Smooth the bounds
    // themselves, limiting their change even when a single sky-light sample changes abruptly.
    FVector2f& Bounds = ExposureSim.AutoBoundsEV;
    const float MaxStep = ExposureBoundsSpeed * DeltaSeconds;
    Bounds = bReset ? FVector2f(MinEV, MaxEV) : Bounds + FVector2f(
        FMath::Clamp((MinEV - Bounds.X) * Alpha, -MaxStep, MaxStep),
        FMath::Clamp((MaxEV - Bounds.Y) * Alpha, -MaxStep, MaxStep));

    // Move the lower percentile past the End's nearly black sky.
    Post.HistogramLogMax = bEnd ? 8.0f : FMath::Lerp(15.0f, 5.5f, CaveExposure);
    Post.AutoExposureLowPercent = bEnd ? 62.0f : FMath::Lerp(bGentle ? 44.0f : 35.0f, 28.0f, CaveExposure);
    Post.AutoExposureHighPercent = bEnd ? 88.0f : FMath::Lerp(bGentle ? 76.0f : 72.0f, 60.0f, CaveExposure);
    if (Mode == 0)
    {
        // Fixed scene-driven exposure: zero camera-angle pumping, smooth day/night/weather tracking.
        const float FixedEV = ExposureSim.SmoothedFixedEV;
        const float CurveBias = ExposureBiasCurve ? ExposureBiasCurve->GetFloatValue(FixedEV) : 0.0f;
        Post.AutoExposureMinBrightness = FixedEV;
        Post.AutoExposureMaxBrightness = FixedEV;
        Post.bOverride_AutoExposureBiasCurve = false;
        Post.AutoExposureBiasCurve = nullptr;
        Post.AutoExposureBias = CurveBias + UserBiasEV;
        Post.AutoExposureSpeedUp = 4.0f;
        Post.AutoExposureSpeedDown = 4.0f;
        return;
    }

    Post.AutoExposureMinBrightness = Bounds.X;
    Post.AutoExposureMaxBrightness = Bounds.Y;
    Post.bOverride_AutoExposureBiasCurve = ExposureBiasCurve != nullptr;
    Post.AutoExposureBiasCurve = ExposureBiasCurve;
    Post.AutoExposureBias = UserBiasEV;
    // Prevent lightning flashes and End supernova bursts from slamming auto-exposure down into black.
    const float BaseUp = bGentle ? 1.25f : 2.0f;
    const float BaseDown = bGentle ? 0.60f : 0.90f;
    const bool bEndSupernovaLock = bEnd && EndSky && EndSky->GetSupernova().bActive &&
        (EndSky->GetSupernova().Ignition + EndSky->GetSupernova().PeakFlash +
         EndSky->GetSupernova().ShellArrivalPulse) > 0.05f;
    const float FlashSpeedUp = bEndSupernovaLock ? 0.22f : (WeatherSim.SkyFlash > 0.08f ? 0.35f : BaseUp);
    Post.AutoExposureSpeedUp = FMath::Lerp(FlashSpeedUp, bGentle ? 1.0f : 1.5f, CaveExposure);
    Post.AutoExposureSpeedDown = FMath::Lerp(BaseDown, bGentle ? 0.9f : 1.25f, CaveExposure);
}

void ABridgeViewer::RefreshEnvironmentQuality()
{
    BridgeQuality::Tick();
    const uint32 Revision = BridgeQuality::Revision();
    if (AppliedQualityRevision == Revision)
    {
        return;
    }
    AppliedQualityRevision = Revision;
    const bool bOpaqueRayFoliage = BridgeQuality::OpaqueTerrainRayFoliage();
    const bool bRigidTerrainShadowCache = BridgeQuality::UsesRigidTerrainShadowCache();
    for (const auto& Region : TerrainRegions)
    {
        Region.Value->ApplyQualitySettings(bOpaqueRayFoliage, bRigidTerrainShadowCache);
    }
    if (const auto* Collection = LoadObject<UMaterialParameterCollection>(
        nullptr, TEXT("/Game/Bridge/MPC_McWaterOptics.MPC_McWaterOptics"), nullptr, LOAD_NoWarn))
    {
        if (auto* Instance = GetWorld()->GetParameterCollectionInstance(Collection))
        {
            const FVector2f Scale = BridgeQuality::WaterOpticalScale();
            Instance->SetVectorParameterValue(TEXT("WaterOpticalScale"), FLinearColor(Scale.X, Scale.Y, 0.0f, 0.0f));
        }
    }
    const bool bLumenGi = BridgeQuality::LumenGiEnabled();
    const bool bLumenReflections = BridgeQuality::LumenReflectionsEnabled();
    const int32 Tier = BridgeQuality::PresetTier(); // 0=Perf, 1=Balanced, 2=High, 3=Ultra, 4=Cinematic

    FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
    Post.bOverride_ReflectionMethod = !bLumenReflections;
    Post.ReflectionMethod = EReflectionMethod::ScreenSpace;
    Post.bOverride_DynamicGlobalIlluminationMethod = !bLumenGi;
    Post.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::None;
    Post.LumenFrontLayerTranslucencyReflections = BridgeQuality::TranslucencyReflectionsEnabled();

    // User visual post-process preferences (Bloom, Color grading, Vignette, Motion Blur).
    Post.bOverride_BloomIntensity = true;
    Post.BloomIntensity = 0.11f * BridgeQuality::BloomScale();
    Post.bOverride_BloomThreshold = true;
    Post.BloomThreshold = 0.90f;
    const float Sat = BridgeQuality::ColorSaturation();
    const float Con = BridgeQuality::ColorContrast();
    Post.bOverride_ColorSaturation = true;
    Post.ColorSaturation = FVector4(Sat, Sat, Sat, 1.0f);
    Post.bOverride_ColorContrast = true;
    Post.ColorContrast = FVector4(Con, Con, Con, 1.0f);
    Post.bOverride_WhiteTemp = true;
    Post.WhiteTemp = BridgeQuality::ColorTemp();
    Post.bOverride_VignetteIntensity = true;
    Post.VignetteIntensity = BridgeQuality::VignetteIntensity();
    const float BlurAmt = BridgeQuality::MotionBlurAmount();
    Post.bOverride_MotionBlurAmount = true;
    Post.MotionBlurAmount = BlurAmt;

    const auto ShadowMethod = BridgeQuality::DirectionalRayShadows() == 1 ?
        ECastRayTracedShadow::Enabled : ECastRayTracedShadow::Disabled;
    const int32 HighVisualCsmCascades = BridgeQuality::HighVisualCsmCascades();
    const int32 HighVisualCsmDistance = BridgeQuality::HighVisualCsmDistance();
    const auto* DefaultDirectional = GetDefault<UDirectionalLightComponent>();
    for (UDirectionalLightComponent* Light : {TerrainSun.Get(), TerrainMoon.Get()})
    {
        Light->SetCastRaytracedShadows(ShadowMethod);
        // The streamed terrain has no distance-field representation. Fade the CSM itself at its far edge.
        Light->SetUseRayTracedDistanceFieldShadows(HighVisualCsmCascades <= 0 && DefaultDirectional->bUseRayTracedDistanceFieldShadows);
        Light->SetShadowDistanceFadeoutFraction(HighVisualCsmDistance > 0 ? 0.25f :
            DefaultDirectional->ShadowDistanceFadeoutFraction);
        Light->SetDynamicShadowCascades(HighVisualCsmCascades > 0 ? HighVisualCsmCascades : DefaultDirectional->DynamicShadowCascades);
        Light->SetDynamicShadowDistanceMovableLight(HighVisualCsmDistance > 0 ? HighVisualCsmDistance * BridgeWire::BlockSize :
            DefaultDirectional->DynamicShadowDistanceMovableLight);
    }

    const float CloudSamples = BridgeQuality::CloudSamples();
    const bool bCloudShadows = BridgeQuality::CloudShadowsEnabled(Tier) && CloudSamples > 0.0f;
    if (TerrainSun->bCastCloudShadows != bCloudShadows)
    {
        TerrainSun->bCastCloudShadows = bCloudShadows;
        TerrainSun->MarkRenderStateDirty();
    }
    TerrainSkyLight->CubemapResolution = Tier >= 4 ? 512 : (Tier >= 2 ? 256 : 128);
    SetOptionalCVarFloat(TEXT("mcue.Shadows.LightAngleStep"), BridgeQuality::SunShadowSmooth(Tier) ? 0.0f : 0.125f);
    SetOptionalCVarInt(TEXT("r.VolumetricCloud.ShadowMap"), bCloudShadows ? 1 : 0);
    SetOptionalCVarInt(TEXT("r.VolumetricCloud.ShadowMap.MaxResolution"), Tier >= 4 ? 1024 : 512);
    SetOptionalCVarInt(TEXT("r.VolumetricCloud.SkyAO.MaxResolution"), Tier >= 2 ? 2048 : 256);
    SetOptionalCVarInt(TEXT("r.VolumetricFog.GridSizeZ"), Tier >= 2 ? 128 : 64);
    SetOptionalCVarInt(TEXT("r.SkyLight.RealTimeReflectionCapture.TimeSlice"), 1);

    NextPointLightUpdate = 0;
    if (!Environment)
    {
        UpdateTerrainLightingParameters();
    }
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("Bridge lighting: tier=%d lumenGi=%d hardGi=%d lumenRefl=%d hardRefl=%d MegaLights=%d CsmCascades=%d CsmDistanceBlocks=%.1f cloudSamples=%.2f expMode=%d expBias=%.1f localExp=%d."),
        Tier, bLumenGi, BridgeQuality::HardwareGiEnabled(), bLumenReflections, BridgeQuality::HardwareReflectionsEnabled(),
        BridgeQuality::MegaLights(),
        TerrainSun->DynamicShadowCascades, TerrainSun->DynamicShadowDistanceMovableLight / BridgeWire::BlockSize, CloudSamples,
        BridgeQuality::ExposureMode(), BridgeQuality::ExposureBias(), BridgeQuality::LocalExposureStrength());
}

bool ABridgeViewer::ApplyEnvironmentState(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != EnvironmentStateBytes)
    {
        return false;
    }
    FEnvironmentState Next;
    Next.Scene = Reader.U32();
    Next.Dimension = static_cast<EDimension>(Reader.Byte());
    Next.Medium = static_cast<ECameraMedium>(Reader.Byte());
    Next.MoonPhase = Reader.Byte();
    Next.Flags = Reader.Byte();
    Next.SunAngle = Reader.Float();
    Next.GlobalRain = Reader.Float();
    Next.Thunder = Reader.Float();
    Next.LocalRain = Reader.Float();
    Next.LocalSnow = Reader.Float();
    Next.SkyFlash = Reader.Float();
    const uint32 SkyRgb = Reader.U32();
    Next.SkyColor = FColor(uint8(SkyRgb >> 16), uint8(SkyRgb >> 8), uint8(SkyRgb));
    Next.FogRgb.X = Reader.Float();
    Next.FogRgb.Y = Reader.Float();
    Next.FogRgb.Z = Reader.Float();
    Next.GameTimeSec = Reader.Float();
    Next.NightVision = Reader.Float();
    Next.Blindness = Reader.Float();
    Next.Darkness = Reader.Float();
    Next.BossFog = Reader.Float();
    Next.HeldLightLevel = Reader.Byte();
    Next.HeldLightSide = Reader.Byte();
    Next.HeldLightKelvin = Reader.U16();

    const auto IsUnit = [](float Value) { return FMath::IsFinite(Value) && Value >= 0.0f && Value <= 1.0f; };
    const bool bValidHeldLight = Next.HeldLightLevel == 0 ? Next.HeldLightSide == 0 && Next.HeldLightKelvin == 0 :
        Next.HeldLightLevel <= 15 && Next.HeldLightSide >= 1 && Next.HeldLightSide <= 2 &&
        Next.HeldLightKelvin >= 1700 && Next.HeldLightKelvin <= 12000;
    if (Next.Dimension > EDimension::Other || Next.Medium > ECameraMedium::PowderSnow || Next.MoonPhase > 7 ||
        (SkyRgb >> 24) != 0 || !(Next.SunAngle >= 0.0f && Next.SunAngle <= 2.0f * UE_PI) ||
        !IsUnit(Next.GlobalRain) || !IsUnit(Next.Thunder) || !IsUnit(Next.LocalRain) ||
        !IsUnit(Next.LocalSnow) || !IsUnit(Next.SkyFlash) ||
        !IsUnit(Next.FogRgb.X) || !IsUnit(Next.FogRgb.Y) || !IsUnit(Next.FogRgb.Z) ||
        !FMath::IsFinite(Next.GameTimeSec) || Next.GameTimeSec < 0.0f ||
        !IsUnit(Next.NightVision) || !IsUnit(Next.Blindness) || !IsUnit(Next.Darkness) || !IsUnit(Next.BossFog) || !bValidHeldLight)
    {
        return false;
    }
    if (Next.Scene == SceneSerial && Height != 0)
    {
        PresentEnvironment(Next);
    }
    else if (Next.Scene > SceneSerial && (!PendingEnvironment || Next.Scene >= PendingEnvironment->Scene))
    {
        PendingEnvironment = Next;
    }
    return true;
}

bool ABridgeViewer::ApplyChunkPrecipitation(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != ChunkPrecipitationBytes)
    {
        return false;
    }
    const uint32 Scene = Reader.U32();
    const int32 ChunkX = Reader.I32();
    const int32 ChunkZ = Reader.I32();
    if (Scene != SceneSerial || Height == 0)
    {
        return true;
    }
    if (ChunkX < -MaxChunkCoordinate || ChunkX > MaxChunkCoordinate ||
        ChunkZ < -MaxChunkCoordinate || ChunkZ > MaxChunkCoordinate)
    {
        return false;
    }
    const FIntPoint Chunk(ChunkX, ChunkZ);
    TArray<uint16>& Cells = ChunkPrecipData.FindOrAdd(Chunk);
    Cells.SetNumUninitialized(256);
    for (int32 I = 0; I < 256; ++I)
    {
        const uint16 Cell = Reader.U16();
        Cells[I] = IsKnownPrecipColumn(Cell, Height) ? Cell : 0;
    }
    bTerrainWetHistoryDirty |= TerrainWetness.ReplaceChunk(Chunk, Cells);
    bPrecipGridDirty = true;
    if (LightingLod) LightingLod->RoofChanged();
    return true;
}

bool ABridgeViewer::ApplyLightningStrike(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != LightningStrikeBytes)
    {
        return false;
    }
    const uint32 Scene = Reader.U32();
    const uint32 EntityId = Reader.U32();
    const double X = Reader.Double();
    const double Y = Reader.Double();
    const double Z = Reader.Double();
    const uint32 Seed = Reader.U32();
    const float Remaining = Reader.Float();
    if (Scene != SceneSerial || Height == 0)
    {
        return true;
    }
    const FVector PositionMC(X, Y, Z);
    if (PositionMC.ContainsNaN() || PositionMC.GetAbsMax() > MaxBlockCoordinate ||
        !FMath::IsFinite(Remaining) || Remaining <= 0.0f || Remaining > 5.0f)
    {
        return false;
    }
    if (UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>())
    {
        if (!Weather->RecordLightning(Scene, EntityId, Seed, PositionMC, Remaining))
        {
            return true;
        }
        FMinecraftLightningEvent Event;
        if (FBridgeUdwWeather::IsRequested() && Weather->GetLastLightningEvent(Event))
        {
            if (PendingUdwLightning.Num() == 8)
            {
                PendingUdwLightning.RemoveAt(0, EAllowShrinking::No);
            }
            PendingUdwLightning.Add(Event);
        }
    }
    for (FLightningStrike& Existing : ActiveLightningStrikes)
    {
        if (Existing.EntityId == EntityId)
        {
            Existing.PositionMC = PositionMC;
            Existing.Seed = Seed;
            Existing.RemainingSeconds = Remaining;
            Existing.TotalSeconds = FMath::Max(0.12f, Remaining);
            Existing.bUdwVisual = false;
            return true;
        }
    }
    if (ActiveLightningStrikes.Num() >= 8)
    {
        ActiveLightningStrikes.RemoveAt(0);
    }
    ActiveLightningStrikes.Add({EntityId, PositionMC, Seed, Remaining, FMath::Max(0.12f, Remaining)});
    WeatherSim.SkyFlash = FMath::Max(WeatherSim.SkyFlash, 0.95f);
    return true;
}

void ABridgeViewer::PresentEnvironment(const BridgeWire::FEnvironmentState& State)
{
    if (Environment && Environment->Dimension != State.Dimension)
    {
        TerrainWetness.ResetMoisture();
        InvalidateTerrainWetHistory();
        ResetTerrainPuddleFootsteps();
    }
    const bool bFirstForScene = !WeatherSim.bInitialized || !Environment || Environment->Scene != State.Scene ||
        Environment->Dimension != State.Dimension;
    Environment = State;
    if (bFirstForScene)
    {
        WeatherSim.bInitialized = true;
        WeatherSim.Overcast = State.GlobalRain;
        WeatherSim.Thunder = State.Thunder;
        WeatherSim.LocalRain = State.LocalRain;
        WeatherSim.LocalSnow = State.LocalSnow;
        WeatherSim.WindStrength = FMath::Lerp(0.16f, 0.85f, FMath::Max(State.GlobalRain, State.Thunder));
        WeatherSim.SkyFlash = State.SkyFlash;
        WeatherSim.Clock = State.GameTimeSec;
        WeatherSim.LastGameTimeSec = State.GameTimeSec;
        WeatherSim.bClockNeedsResumeSample = false;
    }
    else
    {
        if (State.SkyFlash > WeatherSim.SkyFlash)
        {
            WeatherSim.SkyFlash = State.SkyFlash;
        }
    }
}

bool ABridgeViewer::IsEnvironmentClockPaused(uint32 Scene) const
{
    return Height != 0 && Scene == SceneSerial && bHasMcState && McState.WorldSerial == Scene &&
        (McState.Flags & BridgeShm::FlagIsPaused) != 0;
}

void ABridgeViewer::TickEnvironmentEffects(float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftEnvironment);
    const bool bRequestUds = FBridgeUdsCloud::IsRequested();
    if (!bRequestUds && UdsCloud)
    {
        UdsCloud.Reset();
        UE_LOG(LogMinecraftBridgeEnvironment, Display, TEXT("CloudBackend effective=0: default clouds."));
    }
    if (!Environment)
    {
        return;
    }
    const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
    const auto& State = *Environment;
    const bool bPaused = IsEnvironmentClockPaused(State.Scene);
    const float AnimationDt = bPaused ? 0.0f : Dt;
    // TCP snapshots can arrive before this frame polls control SHM. Only the normal tick accepts a clock sample.
    if (Dt > 0.0f)
    {
        if (bPaused)
        {
            WeatherSim.bClockNeedsResumeSample = true;
        }
        else
        {
            if (State.GameTimeSec != WeatherSim.LastGameTimeSec)
            {
                if (!WeatherSim.bClockNeedsResumeSample && FMath::Abs(State.GameTimeSec - WeatherSim.LastGameTimeSec) > 3.0f)
                {
                    WeatherSim.Clock = State.GameTimeSec;
                }
                WeatherSim.bClockNeedsResumeSample = false;
            }
            WeatherSim.Clock += AnimationDt;
        }
        WeatherSim.LastGameTimeSec = State.GameTimeSec;
    }
    SurfaceRainRate = AuthoritativeSurfaceRain(State);
    const bool bOverworld = State.Dimension == BridgeWire::EDimension::Overworld;
    const bool bEnd = State.Dimension == BridgeWire::EDimension::End;
    const bool bPowderSnow = State.Medium == BridgeWire::ECameraMedium::PowderSnow;
    const bool bBaseAir = State.Medium == BridgeWire::ECameraMedium::Other || bPowderSnow;
    TOptional<FRoofSample> Roof;
    if (Dt > 0.0f && CameraFrames > 0)
    {
        ExposureSim.bResetExposureSmoothing |= (!ExposureSim.Dimension || *ExposureSim.Dimension != State.Dimension);
        Roof = (bOverworld || bEnd) && bBaseAir ? SampleRoofCoverage() : TOptional<FRoofSample>();
        if (Roof && bOverworld)
        {
            ExposureSim.RoofTarget = Roof->Cover;
        }
    }
    const float OutdoorLighting = UpdateCaveOutdoorLighting(Dt, bOverworld && bBaseAir, Roof);
    UpdateCaveHitLighting(OutdoorLighting, bEnd, Roof);
    const bool bWater = State.Medium == BridgeWire::ECameraMedium::Underwater;
    const bool bP2 = WaterOptics && FBridgeWaterOptics::IsEnabled();
    const bool bAir = bBaseAir || (bP2 && bWater);
    const bool bHardware = BridgeQuality::HardwareLighting();
    const bool bLumenGi = BridgeQuality::LumenGiEnabled();
    const int32 Tier = BridgeQuality::PresetTier();
    const FVector CameraLocation = Camera ? Camera->GetActorLocation() : FVector::ZeroVector;
    const double PlayerY = CameraPositionMC.Y;
    const FSpaceEnvironmentFrame Space = bOverworld && Camera && (SpaceSkyDomeMaterial || SpaceCirrusSkyMaterial)
        ? EvaluateOverworldSpace(PlayerY) : FSpaceEnvironmentFrame{};
    SetNearTerrainHiddenForSpace(Space.bHideNearTerrain);

    if (Space.OffsetKm > 0.0)
    {
        const double BaseZ = RootComponent->GetComponentTransform().TransformPosition(GroundAtmosphereLocation).Z;
        const FVector AtmosphereLocation(CameraLocation.X, CameraLocation.Y, BaseZ - Space.OffsetKm * SpaceCmPerKm);
        if (TerrainAtmosphere->GetComponentLocation() != AtmosphereLocation)
            TerrainAtmosphere->SetWorldLocation(AtmosphereLocation);
    }
    else if (TerrainAtmosphere->GetRelativeLocation() != GroundAtmosphereLocation)
    {
        TerrainAtmosphere->SetRelativeLocation(GroundAtmosphereLocation);
    }
    if (Space.Factor > 0.0f || TerrainAtmosphere->GroundAlbedo != GroundAtmosphereAlbedo)
    {
        const FColor Albedo = Space.Factor > 0.0f
            ? (FLinearColor(GroundAtmosphereAlbedo) * (1.0f - Space.Factor)).ToFColorSRGB()
            : GroundAtmosphereAlbedo;
        if (TerrainAtmosphere->GroundAlbedo != Albedo)
            TerrainAtmosphere->SetGroundAlbedo(Albedo);
    }
    // The directional term in UE's height-fog shader can saturate at sky depth even
    // when FogMaxOpacity is low. Fade its atmosphere contribution as well.
    const float AtmosphereHeightFog = Space.FogFade * OutdoorLighting;
    if (TerrainAtmosphere->HeightFogContribution != AtmosphereHeightFog)
        TerrainAtmosphere->SetHeightFogContribution(AtmosphereHeightFog);
    const bool bSpaceSky = Space.OffsetKm > 0.0 || Space.Factor > 0.0f;
    const bool bFullOrbit = Space.Factor == 1.0f && Space.NightUnlock == 1.0f && Space.CloudFade == 0.0f;
    UMaterialInstanceDynamic* ActiveCirrus = bSpaceSky ? SpaceCirrusSkyMaterial.Get() : CirrusSkyMaterial.Get();
    UMaterialInstanceDynamic* ActiveDome = bSpaceSky ? SpaceSkyDomeMaterial.Get() : SkyDomeMaterial.Get();
    if (bFullOrbit)
    {
        if (OrbitCirrusSkyMaterial)
            ActiveCirrus = OrbitCirrusSkyMaterial.Get();
        if (OrbitSkyDomeMaterial)
            ActiveDome = OrbitSkyDomeMaterial.Get();
    }
    if (bSpaceSky)
    {
        const double RadiusKm = TerrainAtmosphere->BottomRadius;
        const FVector AtmosphereLocation = TerrainAtmosphere->GetComponentLocation();
        const FVector EyeToCenterKm = (AtmosphereLocation - CameraLocation) / SpaceCmPerKm - FVector(0.0, 0.0, RadiusKm);
        const FVector Scroll = CameraLocation / (RadiusKm * SpaceCmPerKm);
        const FLinearColor Optics(
            FMath::Clamp(CVarSpaceSunCoronaIntensity.GetValueOnGameThread(), 0.0f, 8.0f),
            FMath::Clamp(CVarSpaceSunCoronaScale.GetValueOnGameThread(), 0.1f, 4.0f),
            FMath::Clamp(CVarSpaceMoonLuminance.GetValueOnGameThread(), 0.0f, 16.0f),
            FMath::Clamp(CVarSpaceMoonAngularScale.GetValueOnGameThread(), 0.1f, 8.0f));
        for (UMaterialInstanceDynamic* Sky : {ActiveDome, ActiveCirrus})
        {
            if (!Sky)
                continue;
            Sky->SetVectorParameterValue(TEXT("SpaceParams"), FLinearColor(Space.Factor, Space.NightUnlock, Space.OffsetKm, PlayerY));
            Sky->SetVectorParameterValue(TEXT("PlanetCenterRelKm"),
                FLinearColor(EyeToCenterKm.X, EyeToCenterKm.Y, EyeToCenterKm.Z, RadiusKm));
            Sky->SetVectorParameterValue(TEXT("PlanetScrollRad"), FLinearColor(Scroll.X, Scroll.Y, 0.0f, 0.0f));
            Sky->SetScalarParameterValue(TEXT("SpaceCloudFade"), Space.CloudFade);
            Sky->SetVectorParameterValue(TEXT("SpaceOptics"), Optics);
        }
    }

    // Smooth global overcast/thunder & local biome rain/snow transitions (no abrupt pop across desert/snow borders!).
    const float TargetOvercast = bOverworld ? State.GlobalRain : 0.0f;
    const float TargetThunder = bOverworld ? State.Thunder : 0.0f;
    const float TargetLocalRain = bOverworld ? State.LocalRain : 0.0f;
    const float TargetLocalSnow = bOverworld ? State.LocalSnow : 0.0f;

    if (AnimationDt > 0.0f)
    {
        WeatherSim.Overcast = FMath::FInterpTo(WeatherSim.Overcast, TargetOvercast, AnimationDt, 0.55f);
        WeatherSim.Thunder = FMath::FInterpTo(WeatherSim.Thunder, TargetThunder, AnimationDt, 0.55f);
        WeatherSim.LocalRain = FMath::FInterpTo(WeatherSim.LocalRain, TargetLocalRain, AnimationDt, 1.35f);
        WeatherSim.LocalSnow = FMath::FInterpTo(WeatherSim.LocalSnow, TargetLocalSnow, AnimationDt, 1.35f);

        const float TargetWind = FMath::Lerp(0.16f, 0.78f, WeatherSim.Overcast) + WeatherSim.Thunder * 0.22f;
        WeatherSim.WindStrength = FMath::FInterpTo(WeatherSim.WindStrength, FMath::Clamp(TargetWind, 0.0f, 1.0f), AnimationDt, 0.6f);

        // Decay sky flash smoothly
        WeatherSim.SkyFlash = FMath::Max(State.SkyFlash, FMath::Max(0.0f, WeatherSim.SkyFlash - AnimationDt * 4.5f));
    }

    if (bEnd && !FBridgeEndSky::IsFlashEnabled())
    {
        WeatherSim.SkyFlash = 0.0f;
    }

    FVector TowardSun(0.0, FMath::Sin(double(State.SunAngle)), FMath::Cos(double(State.SunAngle)));
    bool bGameSun = true;
#if !UE_BUILD_SHIPPING
    const bool bSunOverrideChanged = bOverworld && PollCloudSunOverride(CloudSunOverride, NextCloudSunFileRead);
    if (bOverworld && CloudSunOverride)
    {
        TowardSun = *CloudSunOverride;
        bGameSun = false;
    }
#endif
    const double Altitude = TowardSun.Z;
    const FVector TowardMoon = -TowardSun;
    WeatherSim.SunDirection = FVector3f(TowardSun.GetSafeNormal());
    WeatherSim.MoonDirection = FVector3f(TowardMoon.GetSafeNormal());

    const float Overcast = WeatherSim.Overcast;
    const float Thunder = WeatherSim.Thunder;
    const float Storm = FMath::Max(Overcast, Thunder);
    const int32 CloudLayers = BridgeQuality::CloudLayers();
    const bool bStockPreview =
#if !UE_BUILD_SHIPPING
        CVarNativeCloudPreview.GetValueOnGameThread() != 0 && StockCloudMaterial;
#else
        false;
#endif
    const int32 CloudFixture =
#if !UE_BUILD_SHIPPING
        CVarCloudFixture.GetValueOnGameThread();
#else
        0;
#endif
    const bool bVolumeFixture = CloudFixture == 0 || CloudFixture == 3 || CloudFixture == 4;
    const bool bVolumeQuality = BridgeQuality::CloudSamples() > 0.0f;
    const bool bCanUseUds = bOverworld && bRequestUds && bVolumeFixture && bVolumeQuality && CameraFrames > 0;
    if (bCanUseUds && !UdsCloud)
    {
        UdsCloud = MakeUnique<FBridgeUdsCloud>(*this);
    }
    const bool bUseUds = bCanUseUds && UdsCloud && UdsCloud->IsReady();
    // The weather material retains authored storm breakup, adjustable coverage and middle banks.
    const bool bForcedWeather = !RealtimeCloudMaterial || CloudLayers == 2 ||
        !FMath::IsNearlyEqual(CVarCloudCoverage.GetValueOnGameThread(), 0.5f);
    const bool bUseWeatherClouds = CloudMaterial && (Storm >= 0.12f || bForcedWeather);
    const bool bUseRealtimeVolume = RealtimeCloudMaterial && !bUseWeatherClouds && !bStockPreview;
    UMaterialInstanceDynamic* SelectedVolume = StockCloudMaterial;
    if (bUseRealtimeVolume)
    {
        SelectedVolume = RealtimeCloudMaterial;
    }
    else if (CloudMaterial && !bStockPreview)
    {
        SelectedVolume = CloudMaterial;
    }
    const bool bVolumeAvailable = bOverworld && SelectedVolume && bVolumeQuality;
    const bool bShowVolClouds = !bUseUds && bVolumeAvailable && Space.CloudFade > 0.0f && bVolumeFixture;
    const bool bWeatherVolume = SelectedVolume && SelectedVolume == CloudMaterial.Get();
    const bool bStockVolume = SelectedVolume == StockCloudMaterial.Get();
    if (bShowVolClouds && Space.CloudFade < 1.0f)
    {
        UMaterialInstanceDynamic* FadingVolume = bUseRealtimeVolume ? SpaceRealtimeCloudMaterial.Get() :
            (bWeatherVolume ? SpaceWeatherCloudMaterial.Get() : SpaceStockCloudMaterial.Get());
        if (FadingVolume)
        {
            SelectedVolume = FadingVolume;
            FadingVolume->SetScalarParameterValue(TEXT("SpaceCloudFade"), Space.CloudFade);
        }
    }
    const float WeatherMix = bWeatherVolume && !bForcedWeather ? FMath::SmoothStep(0.12f, 0.24f, Storm) : 1.0f;
    const float LayerHeightKm = bUseRealtimeVolume ? RealtimeCloudLayerHeightKm :
        (bWeatherVolume ? FMath::Lerp(RealtimeCloudLayerHeightKm, WeatherCloudLayerHeightKm, WeatherMix) : StockCloudLayerHeightKm);
    if (bShowVolClouds && TerrainClouds->GetMaterial() != SelectedVolume)
    {
        SelectedVolume->EnsureIsComplete();
        TerrainClouds->TracingMaxDistanceMode = bStockVolume
            ? EVolumetricCloudTracingMaxDistanceMode::DistanceFromCloudLayerEntryPoint
            : EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
        TerrainClouds->SetTracingMaxDistance(bStockVolume ? StockCloudTraceDistanceKm : VolumeCloudTraceDistanceKm);
        TerrainClouds->SetMaterial(SelectedVolume);
        TerrainClouds->SetVisibleInRealTimeSkyCaptures(!bUseRealtimeVolume);
        TerrainSun->CloudShadowOnAtmosphereStrength = bUseRealtimeVolume ? 0.0f : 0.55f;
        TerrainSun->MarkRenderStateDirty();
        UE_LOG(LogMinecraftBridgeEnvironment, Display,
            TEXT("BridgeCloudVolume material=%s heightKm=%.2f traceMaxKm=%.1f traceMode=%s startMaxKm=%.1f ")
            TEXT("viewScale=%.2f shadowViewScale=%.2f shadowTraceKm=%.1f stopTransmittance=%.3f"),
            *GetPathNameSafe(SelectedVolume->GetMaterial()), LayerHeightKm, TerrainClouds->TracingMaxDistance,
            bStockVolume ? TEXT("LayerEntry") : TEXT("Camera"), TerrainClouds->TracingStartMaxDistance,
            TerrainClouds->ViewSampleCountScale, TerrainClouds->ShadowViewSampleCountScale,
            TerrainClouds->ShadowTracingDistance, TerrainClouds->StopTracingTransmittanceThreshold);
    }
    if (bShowVolClouds)
    {
        if (!FMath::IsNearlyEqual(TerrainClouds->LayerHeight, LayerHeightKm, 0.005f))
            TerrainClouds->SetLayerHeight(LayerHeightKm);
        if (bWeatherVolume)
        {
            SelectedVolume->SetScalarParameterValue(TEXT("WeatherVolumeMix"), WeatherMix);
            SelectedVolume->SetScalarParameterValue(TEXT("WeatherHeightFraction"), TerrainClouds->LayerHeight / WeatherCloudLayerHeightKm);
        }
    }

    const bool bUseCirrusSky = ActiveCirrus && (!bStockPreview || !ActiveDome);
    UMaterialInstanceDynamic* ActiveSky = bUseCirrusSky ? ActiveCirrus : ActiveDome;
    const float NightWeight = bOverworld ? NightLightingWeight(float(Altitude)) : 0.0f;
    bDrawCloudPlane = !bUseUds && Space.CloudFade > 0.0f &&
        (CloudFixture == 5 || (CloudFixture == 0 && !bVolumeAvailable));
    if (bUseCirrusSky)
    {
        const float Daylight = FMath::SmoothStep(0.035f, 0.075f, float(Altitude));
        const float Fair = 1.0f - FMath::SmoothStep(0.12f, 0.35f, Storm);
        const float CirrusScale = FMath::Clamp(CVarCirrusAmount.GetValueOnGameThread(), 0.0f, 4.0f);
        const bool bCirrus = !bUseUds && bOverworld &&
            ((CloudFixture == 0 && CloudLayers >= 3) || CloudFixture == 2 || CloudFixture == 4);
        const float NightAmount = FMath::Clamp(CVarNightCirrusAmount.GetValueOnGameThread(), 0.0f, 2.0f);
        const float CurrentAmount = bCirrus ? CirrusScale * Fair * FMath::Lerp(1.0f, NightAmount, NightWeight) * Space.CloudFade : 0.0f;
        // Preserve the capture's clear-sky lighting branch when only its cirrus contribution is disabled.
        const bool bLegacyCirrusSky = bVolumeAvailable && !bStockPreview &&
            (!ActiveDome || (Altitude >= 0.035 && Storm <= 0.35f));
        const float LegacyAmount = !bUseUds && CloudLayers >= 3 ? CirrusScale * Daylight * Fair * Space.CloudFade : 0.0f;
        if (bSpaceSky && Space.CloudFade > 0.0f)
        {
            const FVector GroundKm = TerrainAtmosphere->GetComponentLocation() / SpaceCmPerKm;
            ActiveCirrus->SetVectorParameterValue(TEXT("PlanetGroundOriginKm"),
                FLinearColor(GroundKm.X, GroundKm.Y, GroundKm.Z, 0.0f));
        }
        ActiveCirrus->SetVectorParameterValue(TEXT("CirrusControls"),
            FLinearColor(CurrentAmount, LegacyAmount, Daylight * Fair, bLegacyCirrusSky ? 1.0f : 0.0f));
    }
    UMaterialInstanceDynamic* EndMaterial = nullptr;
    if (bEnd && Camera)
    {
        if (!EndSky)
            EndSky.Emplace(this);
        FVector FocusMC = CameraPositionMC;
        if (LocalPlayerView == BridgeWire::ELocalPlayerView::FirstPerson) FocusMC += PlayerEyeOffsetMC;
        else if (LocalPlayerView == BridgeWire::ELocalPlayerView::World) FocusMC = PlayerFeetMC;
        const int32 EffectiveViewDistance = ViewDistance > 0 ? ViewDistance : 12;
        const bool bSavedEnd = HasOfflineEndTerrain();
        if (bSavedEnd && EndShellLod) EndShellLod->Hide();
        const auto EndFrame = EndShellLod && CameraFrames > 0 && !bSavedEnd
            ? EndShellLod->Present(FocusMC, EffectiveViewDistance, Dt)
            : BridgeEndSkyContract::FShellFrame{BridgeEndSkyContract::ToWorldCm(FocusMC)};
        const double LiveRadiusCm = EffectiveViewDistance * 16.0 * BridgeWire::BlockSize;
        EndSky->Update(*Camera->GetCameraComponent(), WeatherSim.Clock, AnimationDt, State.SkyFlash, EndFrame, LiveRadiusCm);
        EndMaterial = EndSky->GetMaterial();
        if (EndMaterial)
            ActiveSky = EndMaterial;
        EndKeyLight->SetWorldRotation((-EndSky->GetKeyLightDirection()).Rotation());
        const FLinearColor KeyTint = FBridgeEndSky::IsEnabled()
            ? EndSky->GetOptics().DiskKeyColor
            : FLinearColor(0.78f, 0.74f, 1.0f);
        const float KeyPulse = FBridgeEndSky::IsEnabled() ? EndSky->GetOptics().PulseStrength : 1.0f;
        // UE stores lamp colour in an 8-bit sRGB FColor. Move its HDR peak into lux first.
        const float Peak = FMath::Max(UE_SMALL_NUMBER, FMath::Max3(KeyTint.R, KeyTint.G, KeyTint.B));
        EndKeyLight->SetLightColor(KeyTint / Peak);
        EndKeyLight->SetIntensity(EndKeyIlluminance * Peak * KeyPulse);
        if (EndShellLod)
            EndShellLod->UpdateLighting(*EndKeyLight, EndSky->GetOptics().WorldDiskNormal,
                FBridgeEndSky::IsEnabled() ? EndSky->GetOptics().EffectiveRsBlocks : 0.0f);
    }
    else
    {
        FBridgeEndSky::DiscardPendingManualTriggerIfNotInEnd();
        if (EndSky)
        {
            if (EndShellLod) EndShellLod->Hide();
            if (!ActiveSky)
                TerrainSkyDome->SetMaterial(0, nullptr);
            EndSky.Reset();
        }
    }
    if (ActiveSky && TerrainSkyDome->GetMaterial(0) != ActiveSky)
    {
        TerrainSkyDome->SetMaterial(0, ActiveSky);
        UE_LOG(LogMinecraftBridgeEnvironment, Display, TEXT("BridgeSkyDome material=%s space=%d instance=%s"),
            *GetPathNameSafe(ActiveSky->GetMaterial()), int32(bSpaceSky), *GetPathNameSafe(ActiveSky->Parent));
        if (EndMaterial && EndSky)
        {
            const FBridgeEndSkyOptics& Optics = EndSky->GetOptics();
            UE_LOG(LogMinecraftBridgeEnvironment, Display,
                TEXT("BridgeEndSkyOptics anchorCm=%s bearing=%s brightLimb=%s keyColor=%s pulse=%.3f baseEV=%.2f"),
                *Optics.WorldPosition.ToString(), *EndSky->GetBlackHoleDirection().ToString(),
                *Optics.BrightLimbDirection.ToString(), *Optics.DiskKeyColor.ToString(),
                Optics.PulseStrength, BridgeEndSkyContract::BaseEV);
        }
    }
    TerrainAtmosphere->SetVisibility(bOverworld);
    TerrainSkyDome->SetVisibility((bOverworld && ActiveSky != nullptr) || EndMaterial != nullptr);
    if (Camera && (bOverworld || EndMaterial))
    {
        TerrainSkyDome->SetWorldLocation(CameraLocation);
    }
    if (TerrainSkyLight->bLowerHemisphereIsBlack != bEnd)
    {
        TerrainSkyLight->bLowerHemisphereIsBlack = bEnd;
        TerrainSkyLight->SetLowerHemisphereColor(bEnd ? EndSkyLowerColor : OverworldSkyLowerColor);
        TerrainSkyLight->MarkRenderStateDirty();
    }
    if (bEnd)
    {
        float SkyLightBoost = 1.0f;
        if (EndSky && EndSky->GetSupernova().bActive)
        {
            const FBridgeEndSupernovaState& Sn = EndSky->GetSupernova();
            const float LightScale = FMath::Clamp(Sn.MasterIntensity, 0.0f, 2.5f);
            SkyLightBoost += LightScale * (0.40f * Sn.Ignition + 1.45f * Sn.PeakFlash +
                1.10f * Sn.ShellArrivalPulse + 0.55f * Sn.Afterglow);
        }
        TerrainSkyLight->SetIntensity(0.24f * SkyLightBoost);
    }
    TerrainSkyLight->SetVisibility((bOverworld || (bEnd && EndMaterial)) && bLumenGi);
    EndKeyLight->SetVisibility(bEnd);
    TerrainClouds->SetVisibility(bShowVolClouds);
    if (bUseUds)
    {
        // Virtual orbital altitude moves the atmosphere down. Fade before the cloud ray reaches its 50 km limit.
        const float AltitudeFade = 1.0f - FMath::SmoothStep(CloudFadeStartY, CloudFadeEndY, float(PlayerY));
        const float HeightKm = float((CameraLocation.Z - TerrainAtmosphere->GetComponentLocation().Z) / SpaceCmPerKm);
        const float TraceFade = 1.0f - FMath::SmoothStep(12.0f, 40.0f, HeightKm);
        const float Fade = FMath::Min(AltitudeFade, TraceFade);
        const float ClearCoverage = FMath::Clamp(CVarCloudCoverage.GetValueOnGameThread(), 0.0f, 1.0f);
        const float Coverage = FMath::Lerp(ClearCoverage, 1.0f, Storm);
        UdsCloud->Update(Fade, Coverage, Overcast, Thunder, State.SunAngle,
            FMath::Lerp(0.018f, 0.068f, WeatherSim.WindStrength), AnimationDt);
    }
    else if (UdsCloud)
    {
        UdsCloud->SetVisible(false);
    }
    TerrainSun->SetVisibility(bOverworld && (Altitude > -0.16 || Space.NightUnlock > 0.0f));
    const float MoonLitFraction = MoonIlluminatedFraction(float(State.MoonPhase));
    TerrainMoon->SetVisibility(bOverworld && Altitude < 0.14 && MoonLitFraction > 0.0f);
    const float MoonOptics = MoonLitFraction > 0.0f ? NightWeight * FMath::SmoothStep(0.0f, 0.15f, -float(Altitude)) : 0.0f;
    const float ClearMoonWeight = bOverworld && bAir && !bWater
        ? MoonOptics * (1.0f - 0.88f * Overcast) * (1.0f - Space.NightUnlock) : 0.0f;
    const float ShaftBloom = CVarMoonShaftBloom.GetValueOnGameThread() != 0 && ClearMoonWeight > 0.0f && Camera
        ? ClearMoonWeight * FMath::Pow(MoonLitFraction, 0.35f) * MoonShaftScreenWeight(*Camera, TowardMoon) *
            FMath::Clamp(CVarMoonShaftScale.GetValueOnGameThread(), 0.0f, 0.25f) : 0.0f;
    TerrainMoon->SetEnableLightShaftBloom(ShaftBloom > UE_SMALL_NUMBER);
    TerrainMoon->SetBloomScale(ShaftBloom);
    if (ShaftBloom > UE_SMALL_NUMBER)
    {
        TerrainMoon->SetBloomThreshold(FMath::Max(0.0f, CVarMoonShaftThreshold.GetValueOnGameThread()));
    }
    const float MoonVolumeWeight = CVarMoonVolumetricShaft.GetValueOnGameThread() != 0 ? ClearMoonWeight : 0.0f;
    const float MoonwardView = Camera ? FMath::SmoothStep(0.05f, 0.80f,
        float(FVector::DotProduct(Camera->GetActorForwardVector(), TowardMoon))) : 0.0f;
    const float PeakMoonScatter = FMath::Clamp(CVarMoonVolumetricIntensity.GetValueOnGameThread(), 0.18f, 1.5f);
    // Keep the 4B scatter calibration outside the moonward view cone.
    const float MoonScatter = FMath::Lerp(FMath::Min(0.55f, PeakMoonScatter), PeakMoonScatter, MoonwardView);
    TerrainMoon->SetVolumetricScatteringIntensity(FMath::Lerp(0.18f, MoonScatter, MoonVolumeWeight) * OutdoorLighting);
    if (bShowVolClouds)
    {
        // A faint starlight floor for the volume, blended with the directional SH in the material.
        const float Night = 1.0f - FMath::SmoothStep(-0.20f, -0.06f, float(Altitude));
        const float Ambient = bStockVolume ? 0.0f :
            MoonlessCloudAmbient * Night * (1.0f - MoonLitFraction) * FMath::Lerp(1.0f, 0.56f, Overcast);
        SelectedVolume->SetScalarParameterValue(TEXT("NightCloudAmbient"), Ambient);
        SelectedVolume->SetVectorParameterValue(TEXT("CloudMoon"),
            FLinearColor(TowardMoon.X, TowardMoon.Y, TowardMoon.Z,
                MoonOptics * MoonLitFraction * FMath::Clamp(CVarCloudPearl.GetValueOnGameThread(), 0.0f, 1.0f)));
    }
    if (bUseCirrusSky)
    {
        ActiveCirrus->SetVectorParameterValue(TEXT("CirrusMoon"),
            FLinearColor(TowardMoon.X, TowardMoon.Y, TowardMoon.Z, MoonOptics));
        ActiveCirrus->SetScalarParameterValue(TEXT("NightMoonHalo22Intensity"),
            FMath::Clamp(CVarMoonHalo22.GetValueOnGameThread(), 0.0f, 2.0f));
    }

    if (bOverworld)
    {
        const float ContactLength = FMath::Max(0.0f, CVarContactShadowLength.GetValueOnGameThread());
        const float ContactIntensity = FMath::Clamp(CVarContactShadowIntensity.GetValueOnGameThread(), 0.0f, 1.0f);
        for (UDirectionalLightComponent* Light : {TerrainSun.Get(), TerrainMoon.Get()})
        {
            if (!FMath::IsNearlyEqual(Light->ContactShadowLength, ContactLength)
                || !FMath::IsNearlyEqual(Light->ContactShadowCastingIntensity, ContactIntensity))
            {
                Light->ContactShadowLength = ContactLength;
                Light->ContactShadowCastingIntensity = ContactIntensity;
                Light->MarkRenderStateDirty();
            }
        }
        FVector LightDirection = TowardSun;
        const float Step = FMath::Clamp(CVarVsmLightAngleStep.GetValueOnGameThread(), 0.0f, 0.5f);
        if (bGameSun && Step > 0.0f && BridgeQuality::DirectionalRayShadows() != 1)
        {
            // Rotating a directional light invalidates its entire VSM clipmap. Use a finer
            // grid near the horizon where tall casters have long, visibly moving shadows.
            const float Degrees = FMath::Abs(Altitude) < 0.25 ? Step * 0.25f : Step;
            const double Angle = FMath::GridSnap(double(State.SunAngle), FMath::DegreesToRadians(double(Degrees)));
            LightDirection = FVector(0.0, FMath::Sin(Angle), FMath::Cos(Angle));
        }
        TerrainSun->SetRelativeRotation((-LightDirection).Rotation());
        TerrainMoon->SetRelativeRotation(LightDirection.Rotation());
        TerrainSun->SetIndirectLightingIntensity(OutdoorLighting);
        TerrainMoon->SetIndirectLightingIntensity(OutdoorLighting);

        // Calibrated physical sunlight (~6000 lux noon -> EV 11.3): compresses the day/night/interior
        // dynamic range to ~9 stops so exteriors, interiors, torches and nights stay balanced without blowouts.
        const float SunElevCurve = FMath::SmoothStep(-0.14f, 0.14f, float(Altitude));
        const float SunWeatherAtten = FMath::Lerp(1.0f, 0.22f, Overcast) * FMath::Lerp(1.0f, 0.65f, Thunder);
        TerrainSun->SetIntensity(6000.0f * FMath::Lerp(SunElevCurve, 1.0f, Space.NightUnlock) *
            FMath::Lerp(SunWeatherAtten, 1.0f, Space.NightUnlock));

        // Warm low-angle Rayleigh glow amplification for vivid golden-hour cloud rims & lake reflections.
        const float SunsetFactor = FMath::Exp(-FMath::Square(float(Altitude) - 0.07f) * 42.0f) * (1.0f - Overcast * 0.75f);
        TerrainSun->SetLightColor(FMath::Lerp(FLinearColor(1.0f, 0.985f, 0.96f), FLinearColor(1.0f, 0.72f, 0.44f),
            SunsetFactor * 0.58f * (1.0f - Space.NightUnlock)));

        // Slightly boost volumetric god-ray scattering around golden hour and broken clouds.
        // A closed cave also rejects this outdoor light input to the existing fog.
        const float GoldenHour = FMath::Exp(-FMath::Square(float(Altitude) - 0.10f) * 32.0f);
        TerrainSun->SetVolumetricScatteringIntensity(
            FMath::Lerp(1.35f, 2.75f, GoldenHour) * FMath::Lerp(1.0f, 0.40f, Overcast) * OutdoorLighting);

        // This light also drives the native atmosphere's forward scattering at the moon position.
        // Keep the calibrated full-moon peak, with no directional or atmospheric floor at new moon.
        const float MoonElevCurve = FMath::SmoothStep(-0.10f, 0.22f, -float(Altitude));
        TerrainMoon->SetIntensity(7.5f * MoonLitFraction * MoonElevCurve * FMath::Lerp(1.0f, 0.52f, Overcast));

        // Physical atmosphere parameters react naturally to humidity/rain without fighting SkyAtmosphere!
        const float NightLight = NightLightingWeight(float(Altitude));
        TerrainAtmosphere->SetMultiScatteringFactor(FMath::Lerp(1.0f, 0.35f, NightLight));
        TerrainAtmosphere->SetMieScatteringScale(FMath::Lerp(ClearMieScale, 0.0145f, Overcast) + Thunder * 0.0035f);
        TerrainAtmosphere->SetMieAnisotropy(FMath::Lerp(ClearMieAnisotropy, 0.68f, Overcast));
        TerrainAtmosphere->SetAerialPespectiveViewDistanceScale(FMath::Lerp(ClearAerialDistanceScale, 1.75f, Overcast) *
            OutdoorLighting);

        const FLinearColor BiomeSky = FLinearColor::FromSRGBColor(State.SkyColor);
        const FLinearColor SubtleTint = FMath::Lerp(FLinearColor::White, BiomeSky, 0.08f * Overcast);
        const float SkyWeatherDim = FMath::Lerp(1.0f, 0.62f, Overcast) * FMath::Lerp(1.0f, 0.72f, Thunder);
        const float FlashBoost = 1.0f + WeatherSim.SkyFlash * 0.85f;
        const FLinearColor TwilightTint = FMath::Lerp(FLinearColor::White, NightSkyLuminance, NightLight);
        TerrainAtmosphere->SetSkyLuminanceFactor(TwilightTint * SubtleTint * (SkyWeatherDim * FlashBoost));

        // Keep SkyLight cloud AO strong when fair/broken clouds are overhead, softened under solid overcast.
        TerrainSkyLight->SetIntensity(FMath::Lerp(FMath::Lerp(1.0f, 0.85f, NightLight), 0.08f, Space.Factor) * OutdoorLighting);
        TerrainSkyLight->CloudAmbientOcclusionStrength = FMath::Lerp(0.48f, 0.30f, Overcast);
    }

    // Physically coupled ExponentialHeightFog + VolumetricFog:
    // Let SkyAtmosphere paint the overworld fog (warm sunward, cool anti-solar, deep night) instead of flat white!
    UpdatePrecipGridTexture();
    UpdateTerrainWetHistory(Dt, float(Altitude));
    UpdateTerrainPuddleFootsteps(Dt, TerrainPuddleMotionEnabled(Tier));
    UpdateWaterGrid();
    if (WaterOptics && Camera && CameraFrames > 0)
    {
        const FIntPoint Column(FMath::FloorToInt32(CameraPositionMC.X), FMath::FloorToInt32(CameraPositionMC.Z));
        const float Daylight = bOverworld ? FMath::SmoothStep(-0.18f, 0.65f, float(Altitude)) : 0.0f;
        const float Sky = bOverworld ? SampleWaterSkyExposure() : 0.0f;
        const float WaterAmbient = 0.34f + (6.0f + 180.0f * Daylight) * Sky * FMath::Lerp(1.0f, 0.34f, Overcast);
        const FVector3f Ambient = FVector3f(0.56f, 0.82f, 1.0f) * WaterAmbient;
        WaterOptics->UpdateCamera(Camera->GetActorLocation(), bWater, WaterColumn(Column), MinY,
            Dt, Ambient, WeatherSim.Clock, Tier);
        FBridgeWaterSunInputs Sun;
        Sun.Eye = Camera->GetActorLocation();
        Sun.GridOrigin = BridgeWire::ToUnreal(WaterGridOrigin.X, MinY, WaterGridOrigin.Y) * BridgeWire::BlockSize;
        Sun.GridRevision = WaterGridRevision;
        Sun.Direction = WeatherSim.SunDirection;
        const FLinearColor SunColor = TerrainSun->GetLightColor();
        Sun.Radiance = FVector3f(SunColor.R, SunColor.G, SunColor.B) * (TerrainSun->Intensity * 0.145f);
        Sun.GridTexture = bWaterGridReady ? WaterGridTexture.Get() : nullptr;
        Sun.Grid = Sun.GridTexture ? Sun.GridTexture->GetResource() : nullptr;
        Sun.CausticTexture = WaterSim ? WaterSim->GetCausticTexture() : nullptr;
        Sun.CausticPattern = Sun.CausticTexture ? Sun.CausticTexture->GetResource() : nullptr;
        Sun.Light = bOverworld ? TerrainSun.Get() : nullptr;
        Sun.Tier = Tier;
        Sun.bNearWater = WaterOptics->IsEyeWet();
        if (bWaterGridReady && !Sun.bNearWater && Tier > 0)
        {
            for (int32 Z = -4; Z <= 4 && !Sun.bNearWater; ++Z)
            {
                for (int32 X = -4; X <= 4; ++X)
                {
                    if ((WaterColumn(Column + FIntPoint(X, Z) * 4) & (3u << 26)) == (3u << 26))
                    {
                        Sun.bNearWater = true;
                        break;
                    }
                }
            }
        }
        if (Tier > 0 && WaterOptics->IsEyeWet())
        {
            struct FCandidate { FBridgeWaterLocalLight Optical; float Distance; };
            TArray<FCandidate, TInlineAllocator<4>> Nearby;
            for (const auto& Pair : ActivePointLights)
            {
                const ULocalLightComponent* Light = PointLightPool[Pair.Value.Slot];
                const FVector Location = Light->GetComponentLocation();
                const float Squared = FVector::DistSquared(Location, Sun.Eye);
                if (Squared >= FMath::Square(FMath::Min(1400.0f, Light->AttenuationRadius)) ||
                    (Nearby.Num() == 4 && Squared >= Nearby.Last().Distance)) continue;
                const FLinearColor Color = Light->GetLightColor();
                const float Power = FMath::Min(240.0f, Light->Intensity * 0.45f);
                Nearby.Add({{Location, FVector3f(Color.R, Color.G, Color.B) * Power,
                    Light->AttenuationRadius * 0.01f}, Squared});
                Nearby.Sort([](const FCandidate& A, const FCandidate& B) { return A.Distance < B.Distance; });
                if (Nearby.Num() > 4) Nearby.Pop(EAllowShrinking::No);
            }
            for (const FCandidate& Candidate : Nearby) Sun.LocalLights.Add(Candidate.Optical);
        }
        WaterOptics->UpdateLighting(Sun);
        if (WaterParticles)
        {
            WaterParticles->Tick(Dt, Sun.Eye, WaterOptics->IsEyeWet(), Tier, [this](const FVector& P)
            {
                const uint32 Sample = WaterColumn(FIntPoint(FMath::FloorToInt32(-P.Y * 0.01), FMath::FloorToInt32(P.X * 0.01)));
                if ((Sample & (3u << 26)) != (3u << 26)) return false;
                const float Top = float(MinY + int32(Sample & 2047u)) + ((Sample >> 11) & 63u) / 64.0f;
                const float Bottom = (Sample & (1u << 31)) != 0 ? float(MinY) : FMath::CeilToFloat(Top) - float((Sample >> 17) & 31u);
                const float HeightM = P.Z * 0.01;
                return HeightM > Bottom + 0.32f && HeightM < Top - 0.38f;
            });
        }
    }
    const float WaterWeight = bP2 ? WaterOptics->GetExposureWeight() : 0.0f;
    const FLinearColor McFogColor(State.FogRgb.X, State.FogRgb.Y, State.FogRgb.Z);
    const bool bEndAir = bEnd && bBaseAir;
    if (bOverworld && bAir)
    {
        const float EffectiveViewCm = float(FMath::Max(6, int32(ViewDistance))) * 1600.0f;
        const float ClearStart = FMath::Clamp(EffectiveViewCm * 0.24f, 2400.0f, 11000.0f);
        const float RainStart = FMath::Clamp(EffectiveViewCm * 0.08f, 900.0f, 2600.0f);
        const float AirFogStart = FMath::Lerp(ClearStart, RainStart, Overcast);

        // The analytic height-fog colors and the atmosphere term share the cave fade.
        TerrainFog->SetFogInscatteringColor(FLinearColor(0.0006f, 0.0009f, 0.0014f) * OutdoorLighting);
        const float GoldenHalo = FMath::SmoothStep(-0.10f, 0.08f, float(Altitude)) *
            (1.0f - FMath::SmoothStep(0.18f, 0.55f, float(Altitude))) * (1.0f - Overcast * 0.85f);
        TerrainFog->SetDirectionalInscatteringColor(FLinearColor(0.28f, 0.12f, 0.045f) *
            (GoldenHalo * AtmosphereHeightFog));
        TerrainFog->SetDirectionalInscatteringExponent(5.5f);
        TerrainFog->SetDirectionalInscatteringStartDistance(AirFogStart * 0.8f);

        const float FogMul = BridgeQuality::FogDensityScale();
        const float ClearDensity = FMath::Clamp(0.0019f * (12.0f / FMath::Max(6.0f, float(ViewDistance))), 0.0010f, 0.0030f);
        const float RainDensity = 0.0125f + Thunder * 0.0042f;
        TerrainFog->SetFogDensity(FMath::Lerp(ClearDensity, RainDensity, Overcast) * FogMul * Space.FogFade);
        TerrainFog->SetFogHeightFalloff(FMath::Lerp(0.088f, 0.036f, Overcast));
        TerrainFog->SetStartDistance(AirFogStart);
        TerrainFog->SetFogMaxOpacity(FMath::Lerp(0.75f, 0.90f, Overcast) * FMath::Clamp(FogMul, 0.0f, 1.0f) * Space.FogFade);

        static const IConsoleVariable* VolumetricFog = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricFog"));
        const bool bLocalMist = BridgeQuality::WaterP3Enabled(Tier) && CVarWaterP3.GetValueOnGameThread() != 0 && !NearbyWaterfalls.IsEmpty();
        const bool bUseVolFog = Space.FogFade > 0.0f && (bHardware || bLumenGi || bLocalMist) && VolumetricFog && VolumetricFog->GetBool();
        TerrainFog->SetVolumetricFog(bUseVolFog);
        TerrainFog->SetVolumetricFogDistance(FMath::Lerp(22000.0f, 15000.0f, Overcast));
        TerrainFog->SetVolumetricFogExtinctionScale((FMath::Lerp(0.38f, 1.25f, Overcast) + Thunder * 0.25f) * FogMul * Space.FogFade);
        const float WeatherPhase = FMath::Lerp(0.62f, 0.34f, Overcast);
        TerrainFog->SetVolumetricFogScatteringDistribution(FMath::Lerp(WeatherPhase,
            FMath::Clamp(CVarMoonFogPhase.GetValueOnGameThread(), 0.0f, 0.85f), MoonVolumeWeight * MoonLitFraction));
    }
    else if (bEndAir)
    {
        TerrainFog->SetFogDensity(0.0f);
        TerrainFog->SetVolumetricFog(false);
    }
    else
    {
        const float Daylight = bOverworld ? FMath::Max(0.0f, float(Altitude)) : 0.0f;
        float FogScale = 1.2f;
        if (!bAir)
        {
            // Scale underwater fog with surface daylight so diving/surfacing never causes an 8-stop blackout or flashbang.
            FogScale = bWater
                ? FMath::Lerp(2.2f, 180.0f, FMath::Pow(Daylight, 0.75f)) * FMath::Lerp(1.0f, 0.40f, Overcast)
                : 26.0f;
        }
        else if (State.Dimension == BridgeWire::EDimension::Nether)
        {
            FogScale = 1.4f;
        }
        const float DimFogMul = bAir ? FMath::Clamp(BridgeQuality::FogDensityScale(), 0.15f, 2.0f) : 1.0f;
        TerrainFog->SetFogInscatteringColor(McFogColor * FogScale);
        TerrainFog->SetDirectionalInscatteringColor(FLinearColor::Black);
        TerrainFog->SetFogDensity((bAir ? 0.045f : bWater ? 0.78f : 7.0f) * DimFogMul);
        TerrainFog->SetFogHeightFalloff(0.001f);
        TerrainFog->SetStartDistance(bAir ? 470.0f : 0.0f);
        TerrainFog->SetFogMaxOpacity(1.0f);
        TerrainFog->SetVolumetricFog(false);
    }
    TerrainFog->SetVisibility(!bEndAir);

    // Compute analytic environment baseline EV100 (calibrated to actual SkyAtmosphere + terrain luminance)
    // to anchor auto-exposure bounds and drive fixed exposure mode seamlessly.
    float EnvBaseEV = 3.8f;
    if (bOverworld)
    {
        const float DayCurve = FMath::SmoothStep(-0.14f, 0.16f, float(Altitude));
        const float HighSunBoost = FMath::SmoothStep(0.15f, 0.75f, float(Altitude));
        const float ClearEV = FMath::Lerp(3.0f, 8.5f, DayCurve) + 1.8f * HighSunBoost;
        const float WeatherDrop = Overcast * 1.5f * DayCurve + Thunder * 0.45f * DayCurve
            + Overcast * 0.45f * (1.0f - DayCurve);
        EnvBaseEV = ClearEV - WeatherDrop;
        if (bP2) EnvBaseEV = FMath::Lerp(EnvBaseEV, FMath::Max(2.5f, EnvBaseEV - 1.7f * DayCurve), WaterWeight);
        if (!bAir)
        {
            EnvBaseEV = bWater ? FMath::Max(2.5f, EnvBaseEV - 1.7f * DayCurve) : 6.4f;
        }
        // The lit hemisphere remains sunlit even when the local Minecraft sky is dark.
        EnvBaseEV = FMath::Lerp(EnvBaseEV, 10.15f, Space.Factor);
    }
    else if (State.Dimension == BridgeWire::EDimension::Nether)
    {
        EnvBaseEV = bAir ? 4.0f : 6.4f;
    }
    else if (bEnd)
    {
        EnvBaseEV = bBaseAir ? BridgeEndSkyContract::BaseEV : 6.4f;
    }
    else
    {
        EnvBaseEV = 3.8f;
    }

    FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
    Post.bOverride_SceneColorTint = !bAir;
    Post.SceneColorTint = bWater ? FLinearColor(0.74f, 0.92f, 1.0f) : FLinearColor(1.0f, 0.62f, 0.31f);
    // Give the End black hole's incandescent accretion core a soft cinema-grade optical bloom
    // without disturbing Overworld daylight bloom calibration.
    float SupernovaBloomBoost = 0.0f;
    if (bEnd && EndSky && EndSky->GetSupernova().bActive)
    {
        const FBridgeEndSupernovaState& Sn = EndSky->GetSupernova();
        const float BloomScale = FMath::Clamp(Sn.MasterIntensity, 0.0f, 2.0f);
        SupernovaBloomBoost = BloomScale * (0.035f * Sn.Ignition + 0.085f * Sn.PeakFlash + 0.025f * Sn.Afterglow);
    }
    Post.bOverride_BloomIntensity = true;
    Post.BloomIntensity = ((bEnd ? 0.20f : 0.11f) + SupernovaBloomBoost) * BridgeQuality::BloomScale();
    Post.bOverride_BloomThreshold = true;
    Post.BloomThreshold = bEnd ? 1.25f : 0.90f;

    UpdateExposureSettings(Dt, EnvBaseEV, bOverworld, bAir, WaterWeight);
    if (CaveGlow)
    {
        const bool bCaveGlowAvailable = bOverworld && State.Medium == BridgeWire::ECameraMedium::Other &&
            CameraFrames > 0 && !bSpaceTerrainHidden;
        CaveGlow->Update(bCaveGlowAvailable ? BridgeQuality::CaveBrightnessScale() : 0.0f, TerrainRegions);
    }
    if (WaterOptics)
    {
        const float Range = ViewDistance > 0 ? float(ViewDistance) * 16.0f : 128.0f;
        WaterOptics->SetGameplayViewEffects(FVector4f(State.NightVision, State.Blindness, State.Darkness, State.BossFog),
            bPowderSnow, bWater, FMath::Max(16.0f, Range), Dt);
    }
    const bool bShadowTint = CVarNightShadowTint.GetValueOnGameThread() != 0;
    const bool bHighlightRolloff = CVarNightHighlightRolloff.GetValueOnGameThread() != 0;
    const bool bSoftBloom = CVarNightSoftBloom.GetValueOnGameThread() != 0;
    const bool bNightPost = bOverworld && State.Medium == BridgeWire::ECameraMedium::Other &&
        NightWeight > 0.0f && (bShadowTint || bHighlightRolloff || bSoftBloom) &&
        ExposureSim.UnderRoofBlend < 0.22f && ExposureSim.CaveOutdoorLighting > 0.78f &&
        ExposureSim.RoofTarget < 0.22f;
    if (bNightPost && !NightPostInstance)
    {
        UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McNightPost.M_McNightPost"));
        if (Material)
        {
            NightPostInstance = UMaterialInstanceDynamic::Create(Material, this);
        }
    }
    if (bNightPost && NightPostInstance)
    {
        const float Weight = NightWeight * (1.0f - FMath::SmoothStep(0.0f, 0.22f, ExposureSim.UnderRoofBlend));
        NightPostInstance->SetVectorParameterValue(TEXT("NightPostWeights"), FLinearColor(
            bShadowTint ? Weight : 0.0f, bHighlightRolloff ? Weight : 0.0f, bSoftBloom ? Weight : 0.0f, 0.0f));
        if (!bNightPostBound)
        {
            Post.WeightedBlendables.Array.Emplace(1.0f, NightPostInstance.Get());
            bNightPostBound = true;
        }
    }
    else if (bNightPostBound)
    {
        Post.WeightedBlendables.Array.RemoveAll([this](const FWeightedBlendable& Blendable)
        {
            return Blendable.Object == NightPostInstance;
        });
        bNightPostBound = false;
    }
#if !UE_BUILD_SHIPPING
    if (bSunOverrideChanged)
    {
        const FRotator ActualSun = (-TerrainSun->GetDirection()).Rotation();
        UE_LOG(LogMinecraftBridgeEnvironment, Display,
            TEXT("BridgeCloudSun source=%s elevation=%.3f azimuth=%.3f envEV=%.2f exposureMin=%.2f exposureMax=%.2f exposureBias=%.2f"),
            bGameSun ? TEXT("minecraft") : TEXT("override"), ActualSun.Pitch, ActualSun.Yaw, EnvBaseEV,
            Post.AutoExposureMinBrightness, Post.AutoExposureMaxBrightness, Post.AutoExposureBias);
    }
#endif
    const bool bUdwPrecipitation = TickUdwWeather(bPaused);
    TickLightning(Dt);
    TickPrecipitation(Dt, bUdwPrecipitation);
    UpdateTerrainLightingParameters();
    PushEnvironmentMaterialParameters(AnimationDt);
}

void ABridgeViewer::UpdatePrecipGridTexture()
{
    if (!PrecipGridTexture || CameraFrames == 0)
    {
        return;
    }
    if (ChunkPrecipData.IsEmpty())
    {
        InvalidatePrecipGrid();
        return;
    }
    const int32 CenterChunkX = FMath::FloorToInt(CameraPositionMC.X / 16.0);
    const int32 CenterChunkZ = FMath::FloorToInt(CameraPositionMC.Z / 16.0);
    const FIntPoint DesiredOrigin(CenterChunkX - PrecipGridHalfChunks, CenterChunkZ - PrecipGridHalfChunks);
    if (!bPrecipGridDirty && DesiredOrigin == PrecipGridOriginChunk)
    {
        return;
    }
    bTerrainWetHistoryDirty |= !bPrecipGridReady || DesiredOrigin != PrecipGridOriginChunk;
    PrecipGridOriginChunk = DesiredOrigin;
    bPrecipGridDirty = false;
    bPrecipGridReady = true;

    TArray<FFloat16Color> Pixels;
    Pixels.SetNumZeroed(PrecipGridSize * PrecipGridSize);
    FFloat16Color* Dest = Pixels.GetData();

    for (int32 CzOff = 0; CzOff < PrecipGridHalfChunks * 2; ++CzOff)
    {
        const int32 ChunkZ = DesiredOrigin.Y + CzOff;
        for (int32 CxOff = 0; CxOff < PrecipGridHalfChunks * 2; ++CxOff)
        {
            const int32 ChunkX = DesiredOrigin.X + CxOff;
            const TArray<uint16>* Cells = ChunkPrecipData.Find(FIntPoint(ChunkX, ChunkZ));
            if (!Cells || Cells->Num() != 256)
            {
                continue;
            }
            const uint16* Src = Cells->GetData();
            for (int32 Lz = 0; Lz < 16; ++Lz)
            {
                const int32 Py = CzOff * 16 + Lz;
                FFloat16Color* Row = Dest + Py * PrecipGridSize + CxOff * 16;
                for (int32 Lx = 0; Lx < 16; ++Lx)
                {
                    const uint16 Cell = Src[Lz * 16 + Lx];
                    if (Cell == 0)
                    {
                        continue;
                    }
                    const int32 RelY = int32(Cell & BridgeWire::PrecipHeightMask);
                    const uint8 Type = BridgeWire::PrecipType(Cell);
                    const float TopZCm = float(MinY + RelY) * float(BridgeWire::BlockSize);
                    if (FMath::Abs(TopZCm) <= 65504.0f)
                    {
                        Row[Lx] = FFloat16Color(FLinearColor(TopZCm, 0.5f * float(Type), 1.0f, 1.0f));
                    }
                }
            }
        }
    }

    UploadPrecipitationTexture(*PrecipGridTexture, MoveTemp(Pixels));
}

void ABridgeViewer::InvalidatePrecipGrid()
{
    if (bPrecipGridReady && PrecipGridTexture)
    {
        // Existing material instances may retain the texture, so clear the old columns as well as invalidating its metadata.
        TArray<FFloat16Color> Pixels;
        Pixels.SetNumZeroed(PrecipGridSize * PrecipGridSize);
        UploadPrecipitationTexture(*PrecipGridTexture, MoveTemp(Pixels));
    }
    InvalidateTerrainWetHistory();
    PrecipGridOriginChunk = FIntPoint(INT32_MIN, INT32_MIN);
    bPrecipGridDirty = false;
    bPrecipGridReady = false;
}

void ABridgeViewer::DropPrecipitationChunk(FIntPoint Chunk)
{
    bTerrainWetHistoryDirty |= TerrainWetness.DropChunk(Chunk);
    if (ChunkPrecipData.Remove(Chunk))
    {
        if (LightingLod) LightingLod->RoofChanged();
        if (ChunkPrecipData.IsEmpty())
        {
            InvalidatePrecipGrid();
        }
        else
        {
            bPrecipGridDirty = true;
        }
    }
}

uint16 ABridgeViewer::GetPrecipColumnCode(int32 BlockX, int32 BlockZ) const
{
    const FIntPoint Chunk(BlockX >> 4, BlockZ >> 4);
    const TArray<uint16>* Cells = ChunkPrecipData.Find(Chunk);
    return Cells ? (*Cells)[(BlockZ & 15) * 16 + (BlockX & 15)] : 0;
}

bool ABridgeViewer::SamplePrecipColumn(int32 BlockX, int32 BlockZ, int32& OutTopY, uint8& OutType) const
{
    const uint16 Cell = GetPrecipColumnCode(BlockX, BlockZ);
    if (Cell == 0)
    {
        return false;
    }
    OutTopY = MinY + int32(Cell & BridgeWire::PrecipHeightMask);
    OutType = BridgeWire::PrecipType(Cell);
    return true;
}

void ABridgeViewer::TickPrecipitation(float DeltaSeconds, bool bUdwPrecipitation)
{
    if (bUdwPrecipitation || !Environment || Environment->Dimension != BridgeWire::EDimension::Overworld ||
        Environment->Medium != BridgeWire::ECameraMedium::Other || CameraFrames == 0 || !Camera)
    {
        RainMesh->SetVisibility(false);
        SnowMesh->SetVisibility(false);
        return;
    }

    // Drive precipitation from global rain when grid data exists so biome boundaries are visible from a distance!
    const float GlobalPrecip = WeatherSim.Overcast;
    const bool bHasGrid = bPrecipGridReady && !ChunkPrecipData.IsEmpty();
    const bool bWantRain = (bHasGrid ? GlobalPrecip > 0.04f : WeatherSim.LocalRain > 0.04f) && RainMaterial != nullptr;
    const bool bWantSnow = (bHasGrid ? GlobalPrecip > 0.04f : WeatherSim.LocalSnow > 0.04f) && SnowMaterial != nullptr;
    if (!bWantRain && !bWantSnow)
    {
        RainMesh->SetVisibility(false);
        SnowMesh->SetVisibility(false);
        return;
    }

    const float PrecipScale = BridgeQuality::PrecipDensityScale();
    if (PrecipScale <= 0.001f)
    {
        RainMesh->SetVisibility(false);
        SnowMesh->SetVisibility(false);
        return;
    }
    const int32 Tier = BridgeQuality::PresetTier();
    static constexpr int32 TierRainCounts[] = {360, 750, 1950, 1950, 2000};
    static constexpr int32 TierSnowCounts[] = {240, 520, 1350, 1350, 1400};
    const int32 MaxRain = FMath::Min(RainParticles.Num(), FMath::RoundToInt(TierRainCounts[FMath::Clamp(Tier, 0, 4)] * PrecipScale));
    const int32 MaxSnow = FMath::Min(SnowParticles.Num(), FMath::RoundToInt(TierSnowCounts[FMath::Clamp(Tier, 0, 4)] * PrecipScale));

    const FVector CamUE = Camera->GetActorLocation();
    const FVector CamFwd = Camera->GetActorForwardVector();
    const FVector CamRight = Camera->GetActorRightVector();
    const FVector CamUp = Camera->GetActorUpVector();
    const double SunDay = FMath::Clamp(FMath::Cos(double(Environment->SunAngle)), 0.0, 1.0);
    // Match precipitation emissive luminance to current sky EV so streaks stay bright silver in day storms
    // and softly moonlit at night (UProceduralMeshComponent clamps vertex color to [0,1], so luminance is a material scalar).
    const float PrecipLum = FMath::Lerp(2.4f, 180.0f, FMath::Pow(float(SunDay), 0.72f) * FMath::Lerp(1.0f, 0.42f, WeatherSim.Overcast))
        * (1.0f + WeatherSim.SkyFlash * 1.25f);
    if (RainMaterial)
    {
        RainMaterial->SetScalarParameterValue(TEXT("PrecipLuminance"), PrecipLum * 0.85f);
    }
    if (SnowMaterial)
    {
        SnowMaterial->SetScalarParameterValue(TEXT("PrecipLuminance"), PrecipLum * 1.15f);
    }
    const float LightMul = 1.0f;

    const auto WrapBox = [](FVector& Offset, float XYRadius, float ZMin, float ZMax)
    {
        const float SpanZ = ZMax - ZMin;
        while (Offset.Z < ZMin) Offset.Z += SpanZ;
        while (Offset.Z > ZMax) Offset.Z -= SpanZ;
        if (Offset.X * Offset.X + Offset.Y * Offset.Y > XYRadius * XYRadius)
        {
            Offset.X = -Offset.X * 0.92;
            Offset.Y = -Offset.Y * 0.92;
        }
    };

    // --- Build roof-occluded, biome-aware Rain Streaks ---
    if (bWantRain)
    {
        const float Intensity = bHasGrid ? GlobalPrecip : WeatherSim.LocalRain;
        const int32 ActiveCount = FMath::Clamp(FMath::RoundToInt(MaxRain * Intensity), 0, MaxRain);
        const FVector WindDriftUE(180.0 * WeatherSim.WindStrength, 90.0 * WeatherSim.WindStrength, -2100.0);
        TArray<FVector> Verts;
        TArray<int32> Tris;
        TArray<FVector2D> UVs;
        TArray<FLinearColor> Colors;
        Verts.Reserve(ActiveCount * 4);
        Tris.Reserve(ActiveCount * 6);
        UVs.Reserve(ActiveCount * 4);
        Colors.Reserve(ActiveCount * 4);

        for (int32 I = 0; I < ActiveCount; ++I)
        {
            FPrecipParticle& P = RainParticles[I];
            P.OffsetUE += WindDriftUE * (P.SpeedScale * DeltaSeconds);
            WrapBox(P.OffsetUE, 2600.0f, -900.0f, 1900.0f);

            const FVector WorldPos = CamUE + P.OffsetUE;
            // Frustum cull behind camera for fast CPU generation
            if (FVector::DotProduct(P.OffsetUE, CamFwd) < -150.0)
            {
                continue;
            }
            const int32 McX = FMath::FloorToInt(-WorldPos.Y * 0.01);
            const int32 McZ = FMath::FloorToInt(WorldPos.X * 0.01);
            int32 TopY = MinY;
            uint8 BiomeType = WeatherSim.LocalRain > 0.04f ? PrecipRain : PrecipNone;
            if (SamplePrecipColumn(McX, McZ, TopY, BiomeType))
            {
                if (BiomeType != PrecipRain)
                {
                    continue; // Dry in deserts, snowing in snow biomes!
                }
                const double RoofZ = double(TopY) * BridgeWire::BlockSize;
                if (WorldPos.Z < RoofZ + 30.0)
                {
                    continue; // Stopped by roofs, glass ceilings, eaves & trees!
                }
            }
            else if (WeatherSim.LocalRain <= 0.04f)
            {
                continue;
            }

            const FVector Local = P.OffsetUE;
            const double Dist = Local.Size();
            const FVector StreakDir = WindDriftUE.GetSafeNormal();
            const FVector Side = FVector::CrossProduct(StreakDir, (WorldPos - CamUE).GetSafeNormal()).GetSafeNormal(0.001, CamRight);
            // Distance-compensated streak thickness keeps rain crisp under TSR without subpixel dropout.
            const double HalfW = FMath::Clamp(1.35 + Dist * 0.0009, 1.35, 3.2);
            const double HalfL = 56.0 * P.SpeedScale;
            const int32 Base = Verts.Num();
            Verts.Append({
                Local - Side * HalfW - StreakDir * HalfL,
                Local + Side * HalfW - StreakDir * HalfL,
                Local + Side * HalfW + StreakDir * HalfL,
                Local - Side * HalfW + StreakDir * HalfL
            });
            UVs.Append({FVector2D(0, 0), FVector2D(1, 0), FVector2D(1, 1), FVector2D(0, 1)});
            const float DistFade = 1.0f - FMath::SmoothStep(1500.0f, 2600.0f, float(Dist));
            const float StreakBright = 0.95f * LightMul;
            const FLinearColor Col(0.80f * StreakBright, 0.88f * StreakBright, 0.98f * StreakBright, 0.62f * Intensity * DistFade);
            Colors.Append({Col, Col, Col, Col});
            Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
        }
        if (Verts.Num() > 0)
        {
            RainMesh->SetWorldLocation(CamUE);
            RainMesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, UVs, Colors, {}, false);
            RainMesh->SetVisibility(true);
        }
        else
        {
            RainMesh->SetVisibility(false);
        }
    }
    else
    {
        RainMesh->SetVisibility(false);
    }

    // --- Build roof-occluded, biome-aware Drifting Snowflakes ---
    if (bWantSnow)
    {
        const float Intensity = bHasGrid ? GlobalPrecip : WeatherSim.LocalSnow;
        const int32 ActiveCount = FMath::Clamp(FMath::RoundToInt(MaxSnow * Intensity), 0, MaxSnow);
        TArray<FVector> Verts;
        TArray<int32> Tris;
        TArray<FVector2D> UVs;
        TArray<FLinearColor> Colors;
        Verts.Reserve(ActiveCount * 4);
        Tris.Reserve(ActiveCount * 6);
        UVs.Reserve(ActiveCount * 4);
        Colors.Reserve(ActiveCount * 4);

        for (int32 I = 0; I < ActiveCount; ++I)
        {
            FPrecipParticle& P = SnowParticles[I];
            const float FlutterX = FMath::Sin(WeatherSim.Clock * 1.4f + P.Phase) * 55.0f;
            const float FlutterY = FMath::Cos(WeatherSim.Clock * 1.1f + P.Phase * 1.3f) * 55.0f;
            P.OffsetUE += FVector(FlutterX + 65.0 * WeatherSim.WindStrength, FlutterY + 35.0 * WeatherSim.WindStrength, -175.0 * P.SpeedScale) * DeltaSeconds;
            WrapBox(P.OffsetUE, 3000.0f, -850.0f, 1750.0f);

            const FVector WorldPos = CamUE + P.OffsetUE;
            if (FVector::DotProduct(P.OffsetUE, CamFwd) < -150.0)
            {
                continue;
            }
            const int32 McX = FMath::FloorToInt(-WorldPos.Y * 0.01);
            const int32 McZ = FMath::FloorToInt(WorldPos.X * 0.01);
            int32 TopY = MinY;
            uint8 BiomeType = WeatherSim.LocalSnow > 0.04f ? PrecipSnow : PrecipNone;
            if (SamplePrecipColumn(McX, McZ, TopY, BiomeType))
            {
                if (BiomeType != PrecipSnow)
                {
                    continue;
                }
                const double RoofZ = double(TopY) * BridgeWire::BlockSize;
                if (WorldPos.Z < RoofZ + 8.0)
                {
                    continue;
                }
            }
            else if (WeatherSim.LocalSnow <= 0.04f)
            {
                continue;
            }

            const FVector Local = P.OffsetUE;
            const double HalfS = 3.6 + 2.4 * P.SpeedScale;
            const int32 Base = Verts.Num();
            Verts.Append({
                Local - CamRight * HalfS - CamUp * HalfS,
                Local + CamRight * HalfS - CamUp * HalfS,
                Local + CamRight * HalfS + CamUp * HalfS,
                Local - CamRight * HalfS + CamUp * HalfS
            });
            UVs.Append({FVector2D(0, 0), FVector2D(1, 0), FVector2D(1, 1), FVector2D(0, 1)});
            const float DistFade = 1.0f - FMath::SmoothStep(1800.0f, 3000.0f, float(P.OffsetUE.Size()));
            const FLinearColor Col(0.95f * LightMul, 0.97f * LightMul, 1.0f * LightMul, 0.85f * Intensity * DistFade);
            Colors.Append({Col, Col, Col, Col});
            Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
        }
        if (Verts.Num() > 0)
        {
            SnowMesh->SetWorldLocation(CamUE);
            SnowMesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, UVs, Colors, {}, false);
            SnowMesh->SetVisibility(true);
        }
        else
        {
            SnowMesh->SetVisibility(false);
        }
    }
    else
    {
        SnowMesh->SetVisibility(false);
    }
}

void ABridgeViewer::TickLightning(float DeltaSeconds)
{
    if (ActiveLightningStrikes.IsEmpty() || !Camera)
    {
        LightningMesh->SetVisibility(false);
        LightningLight->SetVisibility(false);
        WeatherSim.LightningPosIntensity = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    for (int32 I = ActiveLightningStrikes.Num() - 1; I >= 0; --I)
    {
        ActiveLightningStrikes[I].RemainingSeconds -= DeltaSeconds;
        if (ActiveLightningStrikes[I].RemainingSeconds <= 0.0f)
        {
            ActiveLightningStrikes.RemoveAtSwap(I);
        }
    }
    if (ActiveLightningStrikes.IsEmpty())
    {
        LightningMesh->SetVisibility(false);
        LightningLight->SetVisibility(false);
        WeatherSim.LightningPosIntensity = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const FVector CamUE = Camera->GetActorLocation();
    TArray<FVector> Verts;
    TArray<int32> Tris;
    TArray<FVector2D> UVs;
    TArray<FLinearColor> Colors;
    FVector AnchorUE = BridgeWire::ToUnreal(ActiveLightningStrikes[0].PositionMC.X,
        ActiveLightningStrikes[0].PositionMC.Y, ActiveLightningStrikes[0].PositionMC.Z) * BridgeWire::BlockSize;

    auto EmitRibbon = [&](const TArray<FVector>& Points, float HalfWidthCm, float Alpha)
    {
        for (int32 S = 0; S + 1 < Points.Num(); ++S)
        {
            const FVector A = Points[S];
            const FVector B = Points[S + 1];
            const FVector Seg = (B - A).GetSafeNormal();
            const FVector ToCam = (CamUE - (AnchorUE + (A + B) * 0.5)).GetSafeNormal();
            const FVector Side = FVector::CrossProduct(Seg, ToCam).GetSafeNormal(0.001, FVector::RightVector);
            const float T0 = float(S) / float(Points.Num() - 1);
            const float T1 = float(S + 1) / float(Points.Num() - 1);
            const float W0 = HalfWidthCm * FMath::Lerp(0.75f, 1.35f, T0);
            const float W1 = HalfWidthCm * FMath::Lerp(0.75f, 1.35f, T1);
            const int32 Base = Verts.Num();
            Verts.Append({A - Side * W0, A + Side * W0, B + Side * W1, B - Side * W1});
            UVs.Append({FVector2D(0, T0), FVector2D(1, T0), FVector2D(1, T1), FVector2D(0, T1)});
            const FLinearColor C(1.0f, 1.0f, 1.0f, Alpha);
            Colors.Append({C, C, C, C});
            Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
        }
    };

    float StrongestFlash = 0.0f;
    FVector StrongestPosUE = AnchorUE;
    float StrongestNativeFlash = 0.0f;
    FVector StrongestNativePosUE = AnchorUE;
    const bool bUdwActive = UdwWeather && UdwWeather->IsReady();

    for (const BridgeWire::FLightningStrike& Strike : ActiveLightningStrikes)
    {
        const FVector StrikeUE = BridgeWire::ToUnreal(Strike.PositionMC.X, Strike.PositionMC.Y, Strike.PositionMC.Z) * BridgeWire::BlockSize;
        const float LifeFrac = FMath::Clamp(Strike.RemainingSeconds / FMath::Max(0.05f, Strike.TotalSeconds), 0.0f, 1.0f);
        // High-frequency realistic double-flicker envelope
        const float Flicker = 0.65f + 0.35f * FMath::Sin(LifeFrac * 38.0f + float(Strike.Seed & 15u));
        const float Alpha = FMath::Pow(LifeFrac, 0.55f) * Flicker;
        if (Alpha > StrongestFlash)
        {
            StrongestFlash = Alpha;
            StrongestPosUE = StrikeUE;
        }
        if ((bUdwActive && Strike.bUdwVisual) || !LightningMaterial)
        {
            continue;
        }
        if (Alpha > StrongestNativeFlash)
        {
            StrongestNativeFlash = Alpha;
            StrongestNativePosUE = StrikeUE;
        }

        // Main jagged bolt from ground impact up into cloud base (1400m ceiling)
        constexpr int32 Segments = 18;
        const FVector RelBase = StrikeUE - AnchorUE;
        TArray<FVector> MainPath;
        MainPath.Reserve(Segments + 1);
        FVector Drift = FVector::ZeroVector;
        for (int32 K = 0; K <= Segments; ++K)
        {
            const float Frac = float(K) / float(Segments);
            const float Z = Frac * 145000.0f; // 1.45 km up to cloud base
            if (K > 0 && K < Segments)
            {
                const float Jitter = 1600.0f * FMath::Sin(Frac * UE_PI);
                Drift.X += (Hash01(Strike.Seed ^ uint32(K * 73 + 1)) - 0.5f) * Jitter;
                Drift.Y += (Hash01(Strike.Seed ^ uint32(K * 97 + 3)) - 0.5f) * Jitter;
            }
            MainPath.Add(RelBase + FVector(Drift.X, Drift.Y, Z));
        }
        const float DistToCamCm = float(FVector::Dist(StrikeUE, CamUE));
        const float MainHalfW = FMath::Clamp(DistToCamCm * 0.0085f, 75.0f, 240.0f);
        EmitRibbon(MainPath, MainHalfW, Alpha);

        // 5 jagged descending branches off the upper/mid trunk
        for (int32 B = 0; B < 5; ++B)
        {
            const int32 StartIdx = 3 + int32(Hash01(Strike.Seed ^ uint32(B * 211 + 19)) * 10.0f);
            TArray<FVector> Branch;
            FVector Cur = MainPath[FMath::Clamp(StartIdx, 2, Segments - 2)];
            Branch.Add(Cur);
            const float DirAngle = Hash01(Strike.Seed ^ uint32(B * 307 + 7)) * UE_TWO_PI;
            const FVector OutDir(FMath::Cos(DirAngle), FMath::Sin(DirAngle), -0.82f);
            for (int32 Step = 1; Step <= 7; ++Step)
            {
                Cur += OutDir * (4400.0f + 1800.0f * Hash01(Strike.Seed ^ uint32(B * 401 + Step * 17)));
                Cur.X += (Hash01(Strike.Seed ^ uint32(B * 509 + Step * 31)) - 0.5f) * 1600.0f;
                Cur.Y += (Hash01(Strike.Seed ^ uint32(B * 613 + Step * 47)) - 0.5f) * 1600.0f;
                Branch.Add(Cur);
            }
            EmitRibbon(Branch, MainHalfW * 0.42f, Alpha * 0.72f);
        }
    }

    const float EnvLumScale = FMath::Exp2(FMath::Clamp(WeatherSim.EnvBaseEV, 2.0f, 12.0f) - 9.0f);
    if (!Verts.IsEmpty())
    {
        LightningMesh->SetWorldLocation(AnchorUE);
        LightningMesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, UVs, Colors, {}, false);
        LightningMaterial->SetScalarParameterValue(TEXT("LightningIntensity"),
            StrongestNativeFlash * FMath::Clamp(EnvLumScale * 1.6f, 0.25f, 3.0f));
        LightningLight->SetWorldLocation(StrongestNativePosUE + FVector(0.0, 0.0, 1800.0));
        LightningLight->SetIntensity(2400000.0f * FMath::Clamp(EnvLumScale, 0.15f, 2.5f) * StrongestNativeFlash);
    }
    LightningMesh->SetVisibility(!Verts.IsEmpty());
    LightningLight->SetVisibility(StrongestNativeFlash > 0.05f);
    WeatherSim.LightningPosIntensity = FVector4f(float(StrongestPosUE.X), float(StrongestPosUE.Y), float(StrongestPosUE.Z), StrongestFlash);
}

void ABridgeViewer::PushEnvironmentMaterialParameters(float DeltaSeconds)
{
    const bool bMinecraftWet = Environment && Environment->Medium == BridgeWire::ECameraMedium::Underwater;
    const bool bWaterEye = CVarWaterInterface.GetValueOnGameThread() != 0 &&
        (FBridgeWaterOptics::IsInterfaceEnabled() && WaterOptics ? WaterOptics->IsEyeWet() : bMinecraftWet);
    const float QualityTier = float(BridgeQuality::PresetTier());
    const float WindSpeed = FMath::Lerp(0.018f, 0.068f, WeatherSim.WindStrength);
    const FLinearColor WindVec(WindSpeed, WindSpeed * 0.42f, WeatherSim.WindStrength, 0.0f);
    const FVector2f WindDirection = FVector2f(WindVec.R, WindVec.G).GetSafeNormal();
    const bool bPuddleMotion = TerrainPuddleMotionEnabled(int32(QualityTier));
    const bool bPuddleWindWaves = bPuddleMotion && BridgeQuality::WaterWavesEnabled() &&
        CVarWaterP3Wpo.GetValueOnGameThread() != 0;
    const FLinearColor SunDirParam(WeatherSim.SunDirection.X, WeatherSim.SunDirection.Y, WeatherSim.SunDirection.Z,
        FMath::Max(0.0f, WeatherSim.SunDirection.Z));
    const FLinearColor MoonDirParam(WeatherSim.MoonDirection.X, WeatherSim.MoonDirection.Y, WeatherSim.MoonDirection.Z,
        FMath::Max(0.0f, WeatherSim.MoonDirection.Z));
    const FIntPoint GridOrigin = bPrecipGridReady ? PrecipGridOriginChunk * 16 : FIntPoint::ZeroValue;
    const FLinearColor GridOriginParam(
        float(GridOrigin.X),
        float(GridOrigin.Y),
        float(PrecipGridSize),
        float(MinY));
    const float GridValid = bPrecipGridReady ? 1.0f : 0.0f;
    const FLinearColor WaterGridParam(float(WaterGridOrigin.X), float(WaterGridOrigin.Y), float(MinY),
        bWaterGridReady ? 1.0f : 0.0f);
    const float MoonPhase = Environment ? float(Environment->MoonPhase) : 0.0f;

    const float EnvMiddleGrey = 0.18f * FMath::Exp2(FMath::Clamp(WeatherSim.EnvBaseEV, 2.0f, 12.6f));
    const float CloudFlashScale = FMath::Clamp(EnvMiddleGrey * 0.28f, 1.5f, 60.0f);
    const float CloudFallbackLum = FMath::Clamp(EnvMiddleGrey * 1.35f, 1.4f, 650.0f);
    const float SkyFlashLum = FMath::Clamp(EnvMiddleGrey * 1.6f, 2.5f, 450.0f);

    auto* ActiveCloud = Cast<UMaterialInstanceDynamic>(TerrainClouds->GetMaterial());
    if (ActiveCloud && (ActiveCloud == CloudMaterial.Get() || ActiveCloud == SpaceWeatherCloudMaterial.Get()))
    {
        ActiveCloud->SetScalarParameterValue(TEXT("EnvClock"), WeatherSim.Clock);
        ActiveCloud->SetScalarParameterValue(TEXT("CloudWeather"), WeatherSim.Overcast);
        ActiveCloud->SetScalarParameterValue(TEXT("StormClouds"),
            FMath::Clamp(WeatherSim.Overcast * 0.35f + WeatherSim.Thunder * 0.65f, 0.0f, 1.0f));
        const int32 CloudLayers = BridgeQuality::CloudLayers();
        const float EffectiveCloudTier = CloudLayers <= 1 ? 0.0f : (CloudLayers == 2 ? 1.0f : FMath::Max(2.0f, QualityTier));
        ActiveCloud->SetScalarParameterValue(TEXT("CloudQualityTier"), EffectiveCloudTier);
        const float Flash = FMath::Clamp(FMath::Max(WeatherSim.SkyFlash, WeatherSim.LightningPosIntensity.W), 0.0f, 1.0f);
        ActiveCloud->SetVectorParameterValue(TEXT("Storm_LightningColor"),
            FLinearColor(2.0f, 1.8f, 2.0f, Flash * CloudFlashScale));
        ActiveCloud->SetScalarParameterValue(TEXT("CloudCoverage"),
            FMath::Clamp(CVarCloudCoverage.GetValueOnGameThread(), 0.0f, 1.0f));
        ActiveCloud->SetScalarParameterValue(TEXT("MidCloudAmount"),
            FMath::Clamp(CVarMidCloudAmount.GetValueOnGameThread(), 0.0f, 2.0f));
        ActiveCloud->SetScalarParameterValue(TEXT("CirrusAmount"),
            FMath::Clamp(CVarCirrusAmount.GetValueOnGameThread(), 0.0f, 4.0f));
        ActiveCloud->SetVectorParameterValue(TEXT("WindVector"), WindVec);
    }
    else if (ActiveCloud && (ActiveCloud == StockCloudMaterial.Get() || ActiveCloud == SpaceStockCloudMaterial.Get()))
    {
        ActiveCloud->SetScalarParameterValue(TEXT("EnvClock"), WeatherSim.Clock);
    }

    auto* ActiveSky = Cast<UMaterialInstanceDynamic>(TerrainSkyDome->GetMaterial(0));
    const bool bP3Overworld = Environment && Environment->Dimension == BridgeWire::EDimension::Overworld &&
        BridgeQuality::WaterP3Enabled(int32(QualityTier)) && CVarWaterP3.GetValueOnGameThread() != 0;
    const bool bWaterFallback = bP3Overworld && !TerrainSkyLight->IsVisible();
    const bool bNightSpecular = bP3Overworld && (bWaterFallback
        ? CVarWaterNightSky.GetValueOnGameThread() != 0
        : CVarWaterSkyLightNightSpecular.GetValueOnGameThread() != 0);
    const float NightWeight = NightLightingWeight(SunDirParam.B);
    auto* Water = bNightSpecular && NightWeight > 0.001f && TerrainMaterials.IsValidIndex(McTerrain::Water)
        ? TerrainMaterials[McTerrain::Water].Get() : nullptr;
    if (ActiveSky && Environment && Environment->Dimension == BridgeWire::EDimension::Overworld)
    {
        ActiveSky->SetScalarParameterValue(TEXT("EnvClock"), WeatherSim.Clock);
        ActiveSky->SetScalarParameterValue(TEXT("CloudWeather"), WeatherSim.Overcast);
        ActiveSky->SetScalarParameterValue(TEXT("SunDiskLuminanceScale"),
            FMath::Clamp(CVarSunDiskLuminanceScale.GetValueOnGameThread(), 0.0f, 16.0f));
        ActiveSky->SetScalarParameterValue(TEXT("MoonPhase"), MoonPhase);
        ActiveSky->SetScalarParameterValue(TEXT("SkyFlash"), WeatherSim.SkyFlash);
        const float FallbackTier = bDrawCloudPlane ? 0.0f : FMath::Max(1.0f, QualityTier);
        ActiveSky->SetScalarParameterValue(TEXT("CloudQualityTier"), FallbackTier);
        UpdateNightSkyParameters(*ActiveSky, int32(QualityTier), WeatherSim.Clock);
        ActiveSky->SetScalarParameterValue(TEXT("CloudFallbackLum"), CloudFallbackLum);
        ActiveSky->SetScalarParameterValue(TEXT("SkyFlashLum"), SkyFlashLum);
        ActiveSky->SetVectorParameterValue(TEXT("SunDirection"), SunDirParam);
        ActiveSky->SetVectorParameterValue(TEXT("MoonDirection"), MoonDirParam);
        ActiveSky->SetScalarParameterValue(TEXT("NightMoonShaftSeed"), TerrainMoon->bEnableLightShaftBloom ? 1.0f : 0.0f);
        ActiveSky->SetVectorParameterValue(TEXT("WindVector"), WindVec);
        if (Aurora)
        {
            Aurora->Update(*ActiveSky, WeatherSim.Clock, NightWeight, WeatherSim.SunDirection,
                WeatherSim.MoonDirection, MoonPhase, WeatherSim.Overcast,
                int32(QualityTier), TerrainAtmosphere->BottomRadius, TerrainAtmosphere->AtmosphereHeight, Water);
            const FBridgeAuroraCloudLight& Light = Aurora->UpdateCloudLight(DeltaSeconds);
            const float CloudSH = NightWeight * FMath::Clamp(CVarNightCloudSH.GetValueOnGameThread(), 0.0f, 2.0f);
            SetCloudLight(*ActiveSky, Light, CloudSH);
            if (ActiveSky == CirrusSkyMaterial.Get() || ActiveSky == SpaceCirrusSkyMaterial.Get())
            {
                ActiveSky->SetScalarParameterValue(TEXT("NightCirrusSHStrength"), Light.bValid ?
                    NightWeight * FMath::Clamp(CVarNightCirrusSH.GetValueOnGameThread(), 0.0f, 2.0f) : 0.0f);
            }
            if (auto* Volume = Cast<UMaterialInstanceDynamic>(TerrainClouds->GetMaterial()); Volume && TerrainClouds->IsVisible())
            {
                const FVector AnchorCm = TerrainAtmosphere->GetComponentLocation() + FVector(0.0, 0.0, 200000.0);
                Volume->SetVectorParameterValue(TEXT("CloudSHAnchor"), FLinearColor(AnchorCm.X, AnchorCm.Y, AnchorCm.Z));
                const float VolumeSHScale = (Volume == StockCloudMaterial.Get() || Volume == SpaceStockCloudMaterial.Get()) ? 1.0f :
                    FMath::Lerp(MoonlessCloudSHScale, 1.0f, MoonIlluminatedFraction(MoonPhase));
                SetCloudLight(*Volume, Light, CloudSH * VolumeSHScale);
            }
        }
    }
    else if (Aurora)
    {
        Aurora->Reset();
    }

    for (int32 Layer = 0; Layer < TerrainMaterials.Num(); ++Layer)
    {
        UMaterialInstanceDynamic* Mat = TerrainMaterials[Layer];
        if (!Mat)
        {
            continue;
        }
        Mat->SetScalarParameterValue(TEXT("EnvClock"), WeatherSim.Clock);
        Mat->SetScalarParameterValue(TEXT("WaterP1"), CVarWaterP1.GetValueOnGameThread() != 0 ? 1.0f : 0.0f);
        Mat->SetScalarParameterValue(TEXT("WaterDebug"), float(CVarWaterDebug.GetValueOnGameThread()));
        Mat->SetScalarParameterValue(TEXT("LocalRain"), WeatherSim.LocalRain);
        Mat->SetScalarParameterValue(TEXT("LocalSnow"), WeatherSim.LocalSnow);
        Mat->SetScalarParameterValue(TEXT("PrecipGridValid"), GridValid);
        Mat->SetVectorParameterValue(TEXT("PrecipGridOrigin"), GridOriginParam);
        if (PrecipGridTexture)
        {
            Mat->SetTextureParameterValue(TEXT("PrecipGrid"), PrecipGridTexture);
        }
        if (Layer == McTerrain::Water)
        {
            Mat->SetScalarParameterValue(TEXT("WindStrength"), WeatherSim.WindStrength);
            Mat->SetScalarParameterValue(TEXT("WaterFoamEnabled"), CVarWaterFoam.GetValueOnGameThread() != 0 ? 1.0f : 0.0f);
            Mat->SetScalarParameterValue(TEXT("WaterEyeInWater"), bWaterEye ? 1.0f : 0.0f);
            Mat->SetScalarParameterValue(TEXT("WaterP2FlatInterface"), CVarP2FlatInterface.GetValueOnGameThread() != 0 ? 1.0f : 0.0f);
            Mat->SetScalarParameterValue(TEXT("WaterP2"), FBridgeWaterOptics::IsEnabled() ? 1.0f : 0.0f);
            Mat->SetScalarParameterValue(TEXT("UseSceneCaustics"), WaterOptics && WaterOptics->UseSceneCaustics() ? 1.0f : 0.0f);
            Mat->SetVectorParameterValue(TEXT("WaterGridInfo"), WaterGridParam);
            Mat->SetScalarParameterValue(TEXT("GlobalWaterRain"), WeatherSim.Overcast);
            const bool bP3 = BridgeQuality::WaterP3Enabled(int32(QualityTier)) && CVarWaterP3.GetValueOnGameThread() != 0;
            Mat->SetScalarParameterValue(TEXT("WaterP3Enabled"), bP3 ? 1.0f : 0.0f);
            Mat->SetScalarParameterValue(TEXT("WaterWpoEnabled"), bP3 && BridgeQuality::WaterWavesEnabled() && CVarWaterP3Wpo.GetValueOnGameThread() != 0 ? 1.0f : 0.0f);
            Mat->SetScalarParameterValue(TEXT("WaterReflectionHaze"), bP3Overworld && !bWaterEye && TerrainFog->IsVisible()
                ? FMath::Min(1.0f, BridgeQuality::FogDensityScale()) : 0.0f);
            Mat->SetScalarParameterValue(TEXT("WaterSkyFallback"),
                bWaterFallback ? 1.0f : 0.0f);
            Mat->SetScalarParameterValue(TEXT("WaterNightReflectionEnabled"), Water && ActiveSky && Aurora ? 1.0f : 0.0f);
            float MoonReflectionGain = 0.0f;
            if (ActiveSky && !bWaterEye && Environment->Dimension == BridgeWire::EDimension::Overworld &&
                MoonPhase != 4.0f && MoonDirParam.B > -0.05f && SunDirParam.B < 0.08f)
            {
                const float NightFade = 1.0f - FMath::SmoothStep(-0.14f, 0.08f, SunDirParam.B);
                const float UserScale = FMath::Clamp(CVarWaterMoonReflection.GetValueOnGameThread(), 0.0f, 0.25f) /
                    DefaultWaterMoonReflectionScale;
                MoonReflectionGain = UserScale * NightFade * (1.0f - 0.85f * WeatherSim.Overcast) *
                    ActiveSky->K2_GetScalarParameterValue(TEXT("MoonLuminance"));
                Mat->SetVectorParameterValue(TEXT("WaterNightMoon"), FLinearColor(
                    MoonDirParam.R, MoonDirParam.G, MoonDirParam.B, MoonPhase));
                Mat->SetScalarParameterValue(TEXT("MoonAngularDiameterDegrees"),
                    ActiveSky->K2_GetScalarParameterValue(TEXT("MoonAngularDiameterDegrees")));
            }
            Mat->SetScalarParameterValue(TEXT("WaterNightMoonGlintScale"), MoonReflectionGain);
            const float WaterFlash = Environment && Environment->Dimension == BridgeWire::EDimension::End
                ? (EndSky && EndSky->GetSupernova().bActive
                    ? FMath::Clamp(EndSky->GetSupernova().PeakFlash + 0.55f * EndSky->GetSupernova().ShellArrivalPulse, 0.0f, 1.0f)
                    : 0.0f)
                : WeatherSim.SkyFlash;
            Mat->SetVectorParameterValue(TEXT("WaterSkyFlash"), FLinearColor(
                WaterFlash, FMath::Clamp(EnvMiddleGrey * 1.6f, 1.0f, 320.0f), 0.0f, 0.0f));
            FVector Strike = FVector::ZeroVector;
            const float StrikePower = WeatherSim.LightningPosIntensity.W;
            if (StrikePower > 0.0f && Camera)
            {
                Strike = (LightningLight->GetComponentLocation() - Camera->GetActorLocation()) * 0.01;
            }
            Mat->SetVectorParameterValue(TEXT("WaterStrike"), FLinearColor(float(Strike.X), float(Strike.Y), float(Strike.Z), StrikePower));
            if (WaterGridTexture) Mat->SetTextureParameterValue(TEXT("WaterGrid"), WaterGridTexture);
            if (WaterFieldTexture) Mat->SetTextureParameterValue(TEXT("WaterField"), WaterFieldTexture);
            if (WaterSurfaceTexture) Mat->SetTextureParameterValue(TEXT("WaterSurface"), WaterSurfaceTexture);
            if (WaterSim)
            {
                const bool bOverworld = Environment->Dimension == BridgeWire::EDimension::Overworld;
                const float SunPower = bOverworld
                    ? FMath::SmoothStep(0.02f, 0.60f, float(WeatherSim.SunDirection.Z)) * (1.0f - 0.92f * WeatherSim.Overcast)
                    : 0.0f;
                WaterSim->Update(*Mat, WeatherSim.Clock, DeltaSeconds, FVector2f(WindVec.R, WindVec.G),
                    WeatherSim.WindStrength,
                    CVarWaterP1.GetValueOnGameThread() ? WeatherSim.Overcast : WeatherSim.LocalRain,
                    FVector3f(WeatherSim.SunDirection), SunPower);
                UpdateWaterInteractions(*Mat, DeltaSeconds, bP3 ? int32(QualityTier) : -1,
                    Environment->Dimension == BridgeWire::EDimension::Overworld ? WeatherSim.Overcast : 0.0f);
            }
        }
        else
        {
            const int32 WetMode = BridgeQuality::RainWetnessMode();
            const auto Moisture = TerrainWetness.GetLegacyMoisture();
            Mat->SetScalarParameterValue(TEXT("SurfaceWetness"), WetMode >= 1 ? Moisture.Wetness : 0.0f);
            Mat->SetScalarParameterValue(TEXT("PuddleLevel"), WetMode >= 2 ? Moisture.Puddles : 0.0f);
            if (Layer == McTerrain::Solid)
            {
                Mat->SetScalarParameterValue(TEXT("TerrainWetHistoryValid"), WetMode >= 1 && bTerrainWetHistoryReady ? 1.0f : 0.0f);
                Mat->SetScalarParameterValue(TEXT("TerrainWetPuddlesEnabled"), WetMode >= 2 ? 1.0f : 0.0f);
                Mat->SetScalarParameterValue(TEXT("TerrainPuddleDepression"), BridgeQuality::PuddleDepressionsEnabled() ? 1.0f : 0.0f);
                Mat->SetVectorParameterValue(TEXT("TerrainPuddleWind"), FLinearColor(WindDirection.X, WindDirection.Y,
                    bPuddleWindWaves ? WeatherSim.WindStrength : 0.0f, 0.0f));
                Mat->SetScalarParameterValue(TEXT("SurfaceRainRate"), SurfaceRainRate);
                Mat->SetScalarParameterValue(TEXT("TerrainPuddleClock"), float(TerrainPuddleSeconds));
                const int32 FootstepCount = bPuddleMotion && TerrainPuddleFootstepTexture &&
                    TerrainFootstepOriginChunk == PrecipGridOriginChunk && bTerrainWetHistoryReady ? TerrainPuddleImpacts.Num() : 0;
                Mat->SetScalarParameterValue(TEXT("TerrainPuddleFootstepCount"), float(FootstepCount));
                Mat->SetScalarParameterValue(TEXT("TerrainPuddleFootstepsEnabled"), FootstepCount > 0 ? 1.0f : 0.0f);
                if (TerrainWetHistoryTexture) Mat->SetTextureParameterValue(TEXT("TerrainWetHistory"), TerrainWetHistoryTexture);
                if (TerrainPuddleFootstepTexture) Mat->SetTextureParameterValue(TEXT("TerrainPuddleFootsteps"), TerrainPuddleFootstepTexture);
            }
        }
    }
}

void ABridgeViewer::UpdateHeldLight()
{
    using namespace BridgeWire;
    if (CVarHeldLight.GetValueOnGameThread() == 0 || !Environment || Environment->HeldLightLevel == 0 || CameraFrames == 0 ||
        LocalPlayerView == ELocalPlayerView::None || !Camera)
    {
        if (HeldLight && HeldLight->IsVisible()) HeldLight->SetVisibility(false);
        return;
    }

    if (!HeldLight)
    {
        HeldLight = NewObject<UPointLightComponent>(this);
        HeldLight->SetupAttachment(RootComponent);
        HeldLight->SetMobility(EComponentMobility::Movable);
        HeldLight->SetIntensityUnits(ELightUnits::Unitless);
        // Bound the near-field brightness as the light retracts past the viewmodel or beside a wall.
        HeldLight->SetUseInverseSquaredFalloff(false);
        HeldLight->SetLightFalloffExponent(12.0f);
        HeldLight->bUseTemperature = true;
        // Use deterministic direct lighting, including on the viewmodel. The local player's hidden
        // world shadow and the stochastic MegaLights path are both independent of this light.
        HeldLight->SetCastShadows(false);
        HeldLight->SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
        HeldLight->bAllowMegaLights = false;
        HeldLight->SetSourceRadius(12.0f);
        HeldLight->SetIndirectLightingIntensity(0.0f);
        HeldLight->SetVolumetricScatteringIntensity(0.0f);
        HeldLight->SetVisibility(false);
        HeldLight->RegisterComponent();
    }

    const auto& State = *Environment;
    const bool bFirstPerson = LocalPlayerView == ELocalPlayerView::FirstPerson;
    const FTransform& View = Camera->GetCameraComponent()->GetComponentTransform();
    const double Side = State.HeldLightSide == 1 ? 1.0 : -1.0;
    const FVector Anchor = bFirstPerson ? View.GetLocation() :
        LocalPlayerRoot->GetComponentLocation() + FVector::UpVector * (1.24 * BlockSize);
    const FVector Offset = bFirstPerson ? View.TransformVectorNoScale(FVector(0.16, Side * 0.12, -0.07) * BlockSize) :
        FRotator(0.0, View.Rotator().Yaw, 0.0).RotateVector(FVector(0.16, Side * 0.12, 0.0) * BlockSize);
    const FVector Location = ClipHeldLightOffset(Anchor, Offset);
    HeldLight->SetWorldLocation(Location);
    HeldLight->SetTemperature(float(State.HeldLightKelvin));
    HeldLight->SetAttenuationRadius((1.5f + 0.5f * State.HeldLightLevel) * BlockSize);
    HeldLight->SetIntensity(100.0f * FMath::Pow(State.HeldLightLevel / 15.0f, 1.25f) * BridgeQuality::BlockLightScale());
    if (!HeldLight->IsVisible()) HeldLight->SetVisibility(true);
    UE_CLOG(bTrace, LogMinecraftBridgeEnvironment, VeryVerbose,
        TEXT("HeldLight level=%u anchor=%s offset=%s actual=%s intensity=%.2f."), State.HeldLightLevel,
        *Anchor.ToString(), *Offset.ToString(), *(Location - Anchor).ToString(), HeldLight->Intensity);
}

void ABridgeViewer::ResetEnvironment()
{
    if (EndSky)
    {
        TerrainSkyDome->SetMaterial(0, SkyDomeMaterial);
        EndSky.Reset();
    }
    if (UdsCloud)
    {
        UdsCloud->SetVisible(false);
    }
    UdwWeather.Reset();
    PendingUdwLightning.Reset();
    if (Aurora)
    {
        Aurora->Reset();
    }
    Environment.Reset();
    if (CaveGlow)
    {
        CaveGlow->Update(0.0f, TerrainRegions);
    }
    BridgeQuality::SetCaveHitLighting(false);
    SectionLights.Reset();
    if (LightingLod) LightingLod->Reset(*this);
    ChunkPrecipData.Reset();
    TerrainWetness.Reset();
    SurfaceRainRate = 0.0f;
    ResetTerrainPuddleFootsteps();
    InvalidatePrecipGrid();
    if (UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>())
    {
        Weather->ResetMinecraftWorld(Height != 0);
    }
    ResetWaterGrid();
    ResetWaterInteractions();
    ActiveLightningStrikes.Reset();
    WeatherSim = {};
    // An in-place atlas/mesh rebuild also sends World. Retain exposure across that refresh.
    if (Height == 0)
    {
        ExposureSim = {};
    }
    if (WaterSim)
    {
        WaterSim->Reset();
    }

    USceneComponent* Components[] = {
        TerrainSun, TerrainMoon, EndKeyLight, TerrainAtmosphere, TerrainSkyLight, TerrainClouds, TerrainFog,
        TerrainSkyDome, RainMesh, SnowMesh, LightningMesh, LightningLight, HeldLight
    };
    for (USceneComponent* Component : Components)
    {
        if (Component)
        {
            Component->SetVisibility(false);
        }
    }
    for (const auto& Pair : ActivePointLights)
    {
        RecyclePointLight(Pair.Value.Slot);
        if (Pair.Value.AlternateSlot != INDEX_NONE) RecyclePointLight(Pair.Value.AlternateSlot);
    }
    ActivePointLights.Reset();
    ActiveShadowBlends = 0;
    PointLightFadeStart = 0;
    LastPointLightUpdate = 0.0;
    NextPointLightUpdate = 0.0;
    if (Camera)
    {
        FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
        Post.bOverride_SceneColorTint = false;
        if (bNightPostBound)
        {
            Post.WeightedBlendables.Array.RemoveAll([this](const FWeightedBlendable& Blendable)
            {
                return Blendable.Object == NightPostInstance;
            });
            bNightPostBound = false;
        }
    }
}

void ABridgeViewer::UpdateTerrainLightingParameters()
{
    const bool bOverworld = !Environment || Environment->Dimension == BridgeWire::EDimension::Overworld;
    const bool bEnd = Environment && Environment->Dimension == BridgeWire::EDimension::End;
    bHardwareSceneLighting = (bOverworld && BridgeQuality::LumenGiEnabled()) ||
        (bEnd && BridgeQuality::HardwareGiEnabled());
    const float Daylight = (Environment && bOverworld) ? FMath::Max(0.0f, FMath::Cos(Environment->SunAngle)) : 0.0f;
    const float Weather = bOverworld ? WeatherSim.Overcast : 0.0f;
    const float AmbientBoost = FMath::Pow(2.0f, FMath::Max(0.0f, BridgeQuality::ExposureBias()) * 0.55f);
    const float LightScale = BridgeQuality::BlockLightScale();

    if (bOverworld)
    {
        AmbientFloorColor = FLinearColor(0.032f, 0.038f, 0.052f) * AmbientBoost;
    }
    else if (Environment->Dimension == BridgeWire::EDimension::Nether)
    {
        AmbientFloorColor = FLinearColor(0.42f, 0.17f, 0.10f) * AmbientBoost;
    }
    else if (bEnd)
    {
        FLinearColor EndFloor = bHardwareSceneLighting ? FLinearColor(0.008f, 0.008f, 0.019f)
            : FLinearColor(0.018f, 0.015f, 0.036f);
        if (EndSky && EndSky->GetSupernova().bActive)
        {
            const FBridgeEndSupernovaState& Sn = EndSky->GetSupernova();
            const float SupernovaLightScale = FMath::Clamp(Sn.MasterIntensity, 0.0f, 2.5f);
            const float FillEnergy = SupernovaLightScale * (0.28f * Sn.Ignition + 1.05f * Sn.PeakFlash +
                0.85f * Sn.ShellArrivalPulse + 0.32f * Sn.Afterglow);
            EndFloor += FLinearColor(0.016f, 0.022f, 0.038f) * FillEnergy;
        }
        AmbientFloorColor = EndFloor * AmbientBoost;
    }
    else
    {
        AmbientFloorColor = FLinearColor(0.24f, 0.24f, 0.28f) * AmbientBoost;
    }

    // Keep emissive blocks clean and textured at night/in caves/Nether (48 cd/m^2) while gently boosting
    // sun-exposed emissives outdoors so lava/glowstone/lanterns remain visibly radiant in bright daylight.
    EmissiveBaseLuminance = 48.0f * LightScale;
    EmissiveDayBoostLuminance = bOverworld
        ? FMath::Lerp(0.0f, 220.0f, FMath::Pow(Daylight, 0.75f) * FMath::Lerp(1.0f, 0.35f, Weather)) * LightScale
        : 0.0f;

    FallbackBlockFill = bOverworld ? 6.5f : 5.5f;
    const float SkyLuminance = bOverworld
        ? FMath::Lerp(2.2f, 210.0f, FMath::Pow(Daylight, 0.72f)) * FMath::Lerp(1.0f, 0.45f, Weather)
        : 0.0f;
    FallbackSkyFill = FLinearColor(0.56f * SkyLuminance, 0.74f * SkyLuminance, SkyLuminance);
    for (UMaterialInstanceDynamic* Material : TerrainMaterials)
    {
        const bool bFixture = Material == TerrainMaterials[McTerrain::SmallEmitter];
        Material->SetScalarParameterValue(TEXT("OverworldSkyOcclusion"), bOverworld && !bFixture ? 1.0f : 0.0f);
        ApplyLightFallback(*Material, bFixture);
        if (bFixture)
        {
            // The housing sees a little light from its wick. The atlas mask retains a much brighter flame.
            Material->SetVectorParameterValue(TEXT("AmbientFloor"), AmbientFloorColor + FLinearColor::White * (0.035f * EmissiveBaseLuminance));
            Material->SetScalarParameterValue(TEXT("EmissiveBase"), 0.22f * EmissiveBaseLuminance);
        }
    }
    UpdateDynamicLighting();
}

void ABridgeViewer::CreateBlockLightProfiles()
{
    constexpr int32 Size = 256;

    const auto CreateProfile = [this](TFunctionRef<float(float, float)> Mask) -> UTextureLightProfile*
    {
        UTextureLightProfile* Profile = NewObject<UTextureLightProfile>(this, NAME_None, RF_Transient);
        if (!Profile) return nullptr;
        Profile->Brightness = -1.0f;
        Profile->SRGB = false;
        Profile->Filter = TF_Bilinear;
        Profile->AddressX = TA_Clamp;
        Profile->AddressY = TA_Wrap;
        Profile->NeverStream = true;
        Profile->LODGroup = TEXTUREGROUP_IESLightProfile;
        Profile->bNotOfflineProcessed = true;

        FTexturePlatformData* PlatformData = new FTexturePlatformData();
        PlatformData->SizeX = Size;
        PlatformData->SizeY = Size;
        PlatformData->SetNumSlices(1);
        PlatformData->PixelFormat = PF_R16F;
        FTexture2DMipMap* Mip = new FTexture2DMipMap(Size, Size, 1);
        PlatformData->Mips.Add(Mip);
        Mip->BulkData.Lock(LOCK_READ_WRITE);
        FFloat16* Dest = reinterpret_cast<FFloat16*>(Mip->BulkData.Realloc(Size * Size * sizeof(FFloat16)));
        double TotalWeight = 0.0;
        double WeightedIntensity = 0.0;
        for (int32 Y = 0; Y < Size; ++Y)
        {
            const float Phi = ((float(Y) + 0.5f) / float(Size) - 0.5f) * UE_TWO_PI;
            FFloat16* Row = Dest + Y * Size;
            for (int32 X = 0; X < Size; ++X)
            {
                const float Angle = ((float(X) + 0.5f) / float(Size) - 0.5f) * UE_PI;
                const float Weight = FMath::Cos(Angle);
                const float Value = Mask(Angle, Phi);
                TotalWeight += Weight;
                WeightedIntensity += Weight * Value;
                Row[X] = FFloat16(Value);
            }
        }
        Mip->BulkData.Unlock();
        Profile->TextureMultiplier = float(TotalWeight / WeightedIntensity);
        Profile->SetPlatformData(PlatformData);
        Profile->UpdateResource();
        return Profile;
    };
    // The axial lobe has a mean of 1 over the sphere. It directs light out and down at the same total flux.
    SmallEmitterIesProfile = CreateProfile([](float Angle, float) { return 1.0f - 0.9f * FMath::Sin(Angle); });
}

void ABridgeViewer::ApplyLightFallback(UMaterialInstanceDynamic& Material, bool bUsesPackedLighting) const
{
    const bool bUsePackedLight = bUsesPackedLighting || !bHardwareSceneLighting;
    Material.SetScalarParameterValue(TEXT("FallbackBlockFill"), bUsePackedLight ? FallbackBlockFill : 0.0f);
    Material.SetVectorParameterValue(TEXT("FallbackSkyFill"), bUsePackedLight ? FallbackSkyFill : FLinearColor::Black);
    Material.SetVectorParameterValue(TEXT("AmbientFloor"), AmbientFloorColor);
    Material.SetScalarParameterValue(TEXT("EmissiveBase"), EmissiveBaseLuminance);
    Material.SetScalarParameterValue(TEXT("EmissiveDayBoost"), EmissiveDayBoostLuminance);
}

void ABridgeViewer::RecyclePointLight(int32 Slot)
{
    ULocalLightComponent* Light = PointLightPool[Slot];
    GlassLighting.Forget(*Light);
    Light->SetVisibility(false);
    if (Light->IsA<URectLightComponent>())
    {
        FreeFaceLights.Add(Slot);
    }
    else if (Light->IESTexture != nullptr)
    {
        FreeProfiledLights.Add(Slot);
    }
    else
    {
        FreePointLights.Add(Slot);
    }
}

namespace
{
    // The terrain atlas keeps its mips resident for filter changes. AtlasPatch has already applied
    // Minecraft's real frame (including interpolation) to these bytes on the game thread.
    struct FEmissionAtlasSampler
    {
        UTexture2D* Albedo;
        UTexture2D* Pbr;
        FTexture2DMipMap* ColorMip = nullptr;
        FTexture2DMipMap* MaskMip = nullptr;
        const FColor* Colors = nullptr;
        const FColor* Masks = nullptr;
        TMap<BridgeWire::FEmitterFootprint, FLinearColor> SharedSamples;

        FEmissionAtlasSampler(UTexture2D* A, UTexture2D* P) : Albedo(A), Pbr(P) {}
        ~FEmissionAtlasSampler()
        {
            if (ColorMip) ColorMip->BulkData.Unlock();
            if (MaskMip) MaskMip->BulkData.Unlock();
        }
        bool Open()
        {
            if (ColorMip) return Colors && Masks;
            auto* A = Albedo ? Albedo->GetPlatformData() : nullptr;
            auto* P = Pbr ? Pbr->GetPlatformData() : nullptr;
            if (!A || !P || A->Mips.IsEmpty() || P->Mips.IsEmpty()) return false;
            auto& C = A->Mips[0];
            auto& M = P->Mips[0];
            if (C.SizeX != M.SizeX || C.SizeY != M.SizeY || C.BulkData.GetBulkDataSize() != int64(C.SizeX)*C.SizeY*4 ||
                M.BulkData.GetBulkDataSize() != C.BulkData.GetBulkDataSize() || !C.BulkData.IsBulkDataLoaded() || !M.BulkData.IsBulkDataLoaded()) return false;
            ColorMip = &C;
            MaskMip = &M;
            Colors = static_cast<const FColor*>(C.BulkData.LockReadOnly());
            Masks = static_cast<const FColor*>(M.BulkData.LockReadOnly());
            return Colors && Masks;
        }
        FLinearColor Read(const BridgeWire::FEmitterFootprint& Key)
        {
            if (const auto* Cached = SharedSamples.Find(Key)) return *Cached;
            FVector2f UV[4];
            for (int32 I=0; I<4; ++I)
                UV[I] = FVector2f(Key.UV[I] >> 16, Key.UV[I] & 65535) / 65535.f;
            FLinearColor Sum(0,0,0,0);
            constexpr int Edge = 8;
            for (int Y=0; Y<Edge; ++Y) for (int X=0; X<Edge; ++X)
            {
                const float S = (X+.5f)/Edge, T = (Y+.5f)/Edge;
                const FVector2f At = UV[0]*(1-FMath::Max(S,T)) + UV[2]*FMath::Min(S,T) +
                    (S>T ? UV[1]*(S-T) : UV[3]*(T-S));
                const int32 Index = FMath::Clamp(int32(At.Y*ColorMip->SizeY),0,ColorMip->SizeY-1)*ColorMip->SizeX +
                    FMath::Clamp(int32(At.X*ColorMip->SizeX),0,ColorMip->SizeX-1);
                const FLinearColor RGB = FLinearColor::FromSRGBColor(Colors[Index]);
                float Mask = Key.Mode == 3 ? 1.f : Masks[Index].B / 255.f;
                if (Key.Mode >= 2)
                {
                    const float YLinear = .2126f*RGB.R + .7152f*RGB.G + .0722f*RGB.B;
                    const float Value = .5f*(FMath::Max3(RGB.R,RGB.G,RGB.B) + YLinear);
                    if (Key.Mode == 4)
                    {
                        const float Reference = FMath::Max(1.f / 255, (1.f-Mask)/.75f);
                        const float Ring = FMath::SmoothStep(.89f,1.005f,YLinear / Reference);
                        Mask = .018f + FMath::Min(1.f,4.f*Mask) * .30f * Ring * Ring;
                    }
                    else if (Key.Mode == 3)
                    {
                        Mask = FMath::SmoothStep(.032f,.74f,Value);
                    }
                    else
                    {
                        Mask *= .035f + .965f * FMath::SmoothStep(.015f,.80f,Value);
                    }
                }
                Sum += RGB * (Mask * RGB.A);
            }
            return SharedSamples.Add(Key,Sum / float(Edge*Edge));
        }
    };
}

void ABridgeViewer::UpdatePointLights()
{
    RefreshEnvironmentQuality();
    if (BridgeQuality::IsTraceRequested())
    {
        // Staged edits still display the previous complete terrain and can be captured.
        BridgeQuality::TraceFrame(Environment.IsSet() && CameraFrames > 0 && LoadedSections > 0 &&
            PendingSections.IsEmpty() && DecodeJobs.IsEmpty() && GlassLighting.PendingHandoffCount() == 0, SceneSerial,
            Camera ? Camera->GetActorTransform() : FTransform::Identity,
            ActivePointLights.Num() + (LightingLod ? LightingLod->ActiveClusterCount() : 0));
    }
    const double Now = FPlatformTime::Seconds();
    if (!Environment || CameraFrames == 0 || Now < NextPointLightUpdate ||
        Now - LastPointLightUpdate < MinBlockLightSelectionInterval ||
        (SectionLights.IsEmpty() && ActivePointLights.IsEmpty()))
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftUpdatePointLights);
    // Section packets can arrive on consecutive frames. Coalesce ranking work while fades tick every frame.
    LastPointLightUpdate = Now;
    NextPointLightUpdate = Now + 0.14;
    ++PointLightRevision;
    const bool bMegaLights = BridgeQuality::MegaLights();
    const bool bLod = LightingLod && LightingLod->IsEnabled();
    const int32 LocalShadowRange = BridgeQuality::HighVisualLocalShadowRange();
    const int32 Budget = bMegaLights ? FMath::Clamp(CVarPointLightBudget.GetValueOnGameThread(), 0, 2048)
        : FMath::Clamp(CVarFallbackLightBudget.GetValueOnGameThread(), 0, 128);
    const float RawFaceSpecular = CVarFaceLightSpecularScale.GetValueOnGameThread();
    const float FaceSpecularScale = RawFaceSpecular >= 0.0f
        ? FMath::Clamp(RawFaceSpecular, 0.0f, 1.0f)
        : (BridgeQuality::LumenReflectionsEnabled() ? 0.18f : 0.55f);

    enum class ELightProxyKind : uint8
    {
        Point,
        ProfiledPoint,
        Rect
    };
    const auto LightKindOf = [](const ULocalLightComponent* Light) -> ELightProxyKind
    {
        if (Light->IsA<URectLightComponent>())
        {
            return ELightProxyKind::Rect;
        }
        return Light->IESTexture != nullptr ? ELightProxyKind::ProfiledPoint : ELightProxyKind::Point;
    };

    struct FCandidate
    {
        const BridgeWire::FSectionLight* Source;
        FIntVector Key;
        double Score;
        int8 Face;
        FLinearColor Color;
        float FluxShare;
    };
    const auto Better = [](const FCandidate& A, const FCandidate& B)
    {
        if (A.Score != B.Score) return A.Score < B.Score;
        if (A.Key.X != B.Key.X) return A.Key.X < B.Key.X;
        if (A.Key.Y != B.Key.Y) return A.Key.Y < B.Key.Y;
        return A.Key.Z < B.Key.Z;
    };
    const auto Worse = [&Better](const FCandidate& A, const FCandidate& B) { return Better(B, A); };
    TArray<FCandidate> Candidates;
    Candidates.Reserve(Budget);
    FEmissionAtlasSampler Sampler(TerrainAtlases[int32(BridgeWire::ETerrainAtlas::Albedo)].Texture.Get(),
        TerrainAtlases[int32(BridgeWire::ETerrainAtlas::Pbr)].Texture.Get());
    const bool bHasCameraForward = !CameraForwardMC.IsNearlyZero();
    const FVector CamFwdDir = bHasCameraForward ? CameraForwardMC.GetSafeNormal() : FVector::ZeroVector;
    if (Budget > 0)
    {
        const double Range = bLod ? LightingLod->NearDistance() : bMegaLights && LocalShadowRange > 0
            ? FMath::Min(double(LocalShadowRange), BlockLightDistance) : BlockLightDistance;
        const double RangeSq = FMath::Square(Range);
        constexpr double RearPenaltyRangeSq = FMath::Square(8.0);
        for (const auto& Pair : SectionLights)
        {
            const FVector SectionCenter = FVector(Pair.Key) * 16.0 + FVector(8.0);
            const FVector Delta = (SectionCenter - CameraPositionMC).GetAbs();
            const FVector DistanceToBounds = (Delta - FVector(8.0)).ComponentMax(FVector::ZeroVector);
            if (DistanceToBounds.SizeSquared() > RangeSq)
            {
                continue;
            }
            for (const BridgeWire::FSectionLight& Source : Pair.Value)
            {
                const FVector ToBlock = (FVector(Source.Block) + FVector(0.5)) - CameraPositionMC;
                const double DistanceSq = ToBlock.SizeSquared();
                const bool bOutsideShadows = !bLod && LocalShadowRange > 0 && DistanceSq >= FMath::Square(double(LocalShadowRange));
                if (DistanceSq > RangeSq ||
                    (bOutsideShadows && (bMegaLights || (Source.Patches.Num() == 1 && Source.Patches[0].IsCenteredPoint()))))
                {
                    continue;
                }
                double ViewPenalty = 1.0;
                if (bHasCameraForward && DistanceSq > RearPenaltyRangeSq)
                {
                    const double Cosine = FVector::DotProduct(ToBlock, CamFwdDir) * FMath::InvSqrt(DistanceSq);
                    ViewPenalty += 0.35 * (1.0 - FMath::SmoothStep(-0.25, -0.05, Cosine));
                }
                const double Score = ((DistanceSq + 1.0) * ViewPenalty) / FMath::Square(double(Source.Level));
                const auto Offer = [&](int8 Face, double Priority, float FluxShare, FLinearColor Color = FLinearColor::White)
                {
                    const bool bCentered = Face >= FaceCount && Source.Patches[Face - FaceCount].IsCenteredPoint();
                    if (bCentered && bOutsideShadows) return;
                    const FIntVector Key = SlotKey(Source.Block, bCentered ? 6 + BridgeWire::MaxMaterialPatches : Face);
                    const FActiveBlockLight* Active = ActivePointLights.Find(Key);
                    const double Hysteresis = Active && Active->bSelected ? 0.89 : 1.0;
                    const FCandidate Candidate{&Source, Key, Score * Hysteresis * Priority, Face, Color, FluxShare};
                    if (Candidates.Num() < Budget)
                    {
                        Candidates.HeapPush(Candidate, Worse);
                    }
                    else if (Better(Candidate, Candidates.HeapTop()))
                    {
                        Candidates.HeapPopDiscard(Worse, EAllowShrinking::No);
                        Candidates.HeapPush(Candidate, Worse);
                    }
                };
                if (Source.bMaterial)
                {
                    struct FPatchSample { FLinearColor Color; float Power; };
                    TArray<FPatchSample, TInlineAllocator<BridgeWire::MaxMaterialPatches>> Samples;
                    float TotalPower = 0.0f;
                    const bool bCoveredEmitter = (Source.Flags & CoveredFace) != 0;
                    bool bCanCombineFaces = !bMegaLights && !bCoveredEmitter && Source.Patches.Num() > 1;
                    bool bHasDifferentFaces = false;
                    FVector3f FirstFaceNormal = FVector3f::ZeroVector;
                    for (int32 I = 0; I < Source.Patches.Num(); ++I)
                    {
                        const auto& Patch = Source.Patches[I];
                        float Power = Patch.Power;
                        FLinearColor Color = FLinearColor::FromSRGBColor(Patch.Color);
                        if (Patch.SampleArea > 0 && Sampler.Open())
                        {
                            Color = Sampler.Read(Patch.Footprint) * FLinearColor::FromSRGBColor(Patch.SampleTint);
                            const float Peak = FMath::Max3(Color.R,Color.G,Color.B);
                            Power = Peak * Patch.SampleArea;
                            if (Power >= 1.e-8f)
                            {
                                Color /= Peak;
                                Color.A = 1.f;
                            }
                            else
                            {
                                Power = 0.0f;
                            }
                        }
                        Samples.Add({Color, Power});
                        TotalPower += Power;
                        if (bCanCombineFaces && Power > 0.0f)
                        {
                            if (Patch.Width <= 0.0f)
                            {
                                bCanCombineFaces = false;
                            }
                            else if (FirstFaceNormal.IsNearlyZero())
                            {
                                FirstFaceNormal = Patch.Normal;
                            }
                            else if (!Patch.Normal.Equals(FirstFaceNormal))
                            {
                                bHasDifferentFaces = true;
                            }
                        }
                    }
                    const bool bCombineCovered = bMegaLights && bCoveredEmitter;
                    if (TotalPower > 0.0f && (bCombineCovered || (bCanCombineFaces && bHasDifferentFaces)))
                    {
                        FLinearColor Combined = FLinearColor::Black;
                        for (const auto& Sample : Samples)
                        {
                            Combined += Sample.Color * (Sample.Power / TotalPower);
                        }
                        Combined.A = 1.0f;
                        const int8 Face = bCombineCovered
                            ? int8(FMath::CountTrailingZeros(uint32(Source.Flags & FaceMask)))
                            : CenterSource;
                        Offer(Face, 1.0, 1.0f, Combined);
                        continue;
                    }
                    // Partition the block's lumens before budget selection. Losing a slot cannot brighten its siblings.
                    for (int32 I = 0; I < Samples.Num(); ++I)
                    {
                        if (Samples[I].Power <= 0.0f) continue;
                        const float Share = Samples[I].Power / TotalPower;
                        Offer(6 + I, 1.0 / FMath::Max(0.01f, 4.0f * Share), Share, Samples[I].Color);
                    }
                    continue;
                }
                if (Source.Flags == 0 || (!bMegaLights && !(Source.Flags & CoveredFace) &&
                    FMath::CountBits(uint32(Source.Flags & FaceMask)) > 1))
                {
                    Offer(CenterSource, 1.0, 1.0f);
                    continue;
                }
                const float Share = 1.0f / float(FMath::CountBits(uint32(Source.Flags & FaceMask)));
                double Priority = 1.0;
                for (int8 Face : {1, 2, 3, 4, 5, 0})
                {
                    if (Source.Flags & (1u << Face))
                    {
                        Offer(Face, Priority, Share);
                        Priority = 1.65;
                    }
                }
            }
        }
    }
    Candidates.Sort(Better);
    if (LightingLod) LightingLod->SetNearDemand(Budget, Candidates.Num());
    const int32 NearBudget = FMath::Max(0, Budget - (LightingLod ? LightingLod->ActiveClusterCount() : 0));

    int32 ShadowLights = 0;
    for (auto& Pair : ActivePointLights)
    {
        FActiveBlockLight& Active = Pair.Value;
        ShadowLights += PointLightPool[Active.Slot]->CastShadows || Active.AlternateSlot != INDEX_NONE;
        Active.bSelected = false;
        Active.bKeepShadowBlend = false;
    }

    // Main lights have first claim on the budget. Retiring main lights keep their slots until dark.
    const int32 Spare = FMath::Max(0, NearBudget - Candidates.Num());
    const int32 BlendLimit = bMegaLights || GlassLighting.NeedsUpdate() ? 0 : FMath::Min(Spare, FallbackShadowBlends);
    int32 ReservedBlends = 0;
    int32 AdmissionsLeft = bMegaLights ? 16 : 8;
    int32 BlendStartsLeft = 1;

    constexpr float FaceRectSizeBlocks = 10.0f / 16.0f;
    constexpr float CoveredRectSizeBlocks = 0.20f;
    constexpr double CoveredSourceDepthBlocks = 0.0145;
    constexpr float CoveredRayEndBiasCm = 5.0f;
    constexpr double SurfaceOffsetBlocks = 0.005;
    constexpr double SourceInsetBlocks = 0.0015;
    const float BaseLumens = FBridgeLightingLod::Level15Lumens * BridgeQuality::BlockLightScale();
    const auto Acquire = [&](ELightProxyKind Kind, bool bShadows, bool& bRegister) -> int32
    {
        bRegister = false;
        TArray<int32>& Free = Kind == ELightProxyKind::Rect
            ? FreeFaceLights : (Kind == ELightProxyKind::ProfiledPoint ? FreeProfiledLights : FreePointLights);
        if (!Free.IsEmpty())
        {
            const int32 Slot = Free.Pop(EAllowShrinking::No);
            ULocalLightComponent* Light = PointLightPool[Slot];
            Light->SetIntensity(0.0f);
            Light->SetCastShadows(bShadows);
            return Slot;
        }
        ULocalLightComponent* Light;
        if (Kind == ELightProxyKind::Rect)
        {
            auto* RectLight = NewObject<URectLightComponent>(this);
            RectLight->SetBarnDoorAngle(88.0f);
            RectLight->SetBarnDoorLength(0.1f);
            // Stop just before the emitting surface. The ray still crosses the neighboring trapdoor.
            RectLight->bOverrideRayEndBias = true;
            RectLight->RayEndBias = 1.0f;
            Light = RectLight;
        }
        else
        {
            Light = NewObject<UPointLightComponent>(this);
        }
        Light->SetupAttachment(RootComponent);
        Light->SetMobility(EComponentMobility::Movable);
        Light->SetIntensityUnits(ELightUnits::Lumens);
        Light->SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
        Light->MegaLightsShadowMethod = EMegaLightsShadowMethod::RayTracing;
        Light->SetIntensity(0.0f);
        Light->SetCastShadows(bShadows);
        bRegister = true;
        return PointLightPool.Add(Light);
    };

    for (int32 Rank = 0; Rank < Candidates.Num(); ++Rank)
    {
        const FCandidate& Candidate = Candidates[Rank];
        const auto& Source = *Candidate.Source;
        const int8 Face = Candidate.Face;
        const BridgeWire::FEmitterPatch* Patch = Face >= FaceCount ? &Source.Patches[Face - FaceCount] : nullptr;
        const bool bFaceLight = Patch ? Patch->Width > 0 : Face != CenterSource;
        const bool bCovered = bMegaLights && bFaceLight && (Source.Flags & CoveredFace);
        // A centered wick can share a block with independently emissive cake surfaces.
        const bool bCentered = Patch && Patch->IsCenteredPoint();
        const bool bSmallIes = Patch && !bFaceLight && FMath::Abs(Patch->Normal.Y) < 0.01f && SmallEmitterIesProfile != nullptr;
        const ELightProxyKind Kind = bSmallIes ? ELightProxyKind::ProfiledPoint :
            (bFaceLight ? ELightProxyKind::Rect : ELightProxyKind::Point);

        const bool bEligible = bMegaLights || Rank < FallbackShadowLights;
        const double Distance = FVector::Dist(FVector(Source.Block) + FVector(0.5), CameraPositionMC);
        const float DesiredShadow = bEligible ? (bLod ? 1.0f : LocalShadowWeight(Distance, LocalShadowRange)) : 0.0f;
        const bool bShadowOnly = bMegaLights || bCentered || (bLod && (Source.Flags & CoveredFace));
        FActiveBlockLight* Active = ActivePointLights.Find(Candidate.Key);
        // Keep one shadow caster through the range fade. An unshadowed copy can illuminate a sealed room.
        if (bShadowOnly && (DesiredShadow <= 0 || (!Active && !bMegaLights && ShadowLights >= FallbackShadowLights)))
        {
            continue;
        }
        bool bRegister = false;
        if (Active && LightKindOf(PointLightPool[Active->Slot]) != Kind)
        {
            // A different face representation must wait for the previous contribution to fade.
            continue;
        }
        if (!Active)
        {
            if (ActivePointLights.Num() + ActiveShadowBlends >= NearBudget) continue;
            if (AdmissionsLeft <= 0)
            {
                NextPointLightUpdate = Now + MinBlockLightSelectionInterval;
                continue;
            }
            --AdmissionsLeft;
            const bool bShadows = bShadowOnly || (DesiredShadow >= 0.5f && ShadowLights < FallbackShadowLights);
            const int32 Slot = Acquire(Kind, bShadows, bRegister);
            if (Slot == INDEX_NONE) continue;
            ShadowLights += bShadows;
            Active = &ActivePointLights.Add(Candidate.Key);
            Active->Slot = Slot;
            Active->Block = Source.Block;
            Active->ShadowMix = bShadows ? 1.0f : 0.0f;
        }
        Active->bSelected = true;
        Active->bShadowEligible = bEligible;

        ULocalLightComponent* Main = PointLightPool[Active->Slot];
        bool bRegisterAlternate = false;
        if (bMegaLights)
        {
            // A quality change can bring in a pair or an unshadowed proxy from the fallback path.
            if (Active->AlternateSlot != INDEX_NONE)
            {
                if (!Main->CastShadows)
                {
                    Swap(Active->Slot, Active->AlternateSlot);
                    Main = PointLightPool[Active->Slot];
                }
                RecyclePointLight(Active->AlternateSlot);
                Active->AlternateSlot = INDEX_NONE;
                --ActiveShadowBlends;
            }
            if (!Main->CastShadows) Main->SetCastShadows(true);
            Active->ShadowMix = 1.0f;
        }
        // The same distance/energy rank that selected the visible sources gives them first
        // claim on the shadow slots. Revoke a lower-ranked pair through its complementary fade.
        else if (!bShadowOnly && ReservedBlends < BlendLimit &&
            !FMath::IsNearlyEqual(DesiredShadow, Main->CastShadows ? 1.0f : 0.0f) &&
            (Active->AlternateSlot != INDEX_NONE || Main->CastShadows || ShadowLights < FallbackShadowLights))
        {
            ++ReservedBlends;
            if (Active->AlternateSlot == INDEX_NONE && BlendStartsLeft > 0 &&
                ActivePointLights.Num() + ActiveShadowBlends < NearBudget && ActiveShadowBlends < BlendLimit)
            {
                Active->AlternateSlot = Acquire(Kind, !Main->CastShadows, bRegisterAlternate);
                if (Active->AlternateSlot != INDEX_NONE)
                {
                    --BlendStartsLeft;
                    ++ActiveShadowBlends;
                    ShadowLights += !Main->CastShadows;
                }
            }
            Active->bKeepShadowBlend = Active->AlternateSlot != INDEX_NONE;
        }

        const float Level = Source.Level / 15.0f;
        const float RadiusCm = bFaceLight ? 0.0f : Patch
            ? FMath::Clamp(Patch->Height * float(BridgeWire::BlockSize), 2.0f, bCentered ? 10.0f : 4.0f)
            : 2.0f + Level;
        const float MaxRectSize = bCovered ? CoveredRectSizeBlocks : FaceRectSizeBlocks;
        const float WidthBlocks = Patch ? FMath::Min(Patch->Width, MaxRectSize) : MaxRectSize;
        const float HeightBlocks = Patch ? FMath::Min(Patch->Height, MaxRectSize) : MaxRectSize;
        FVector Center(0.5, 0.72, 0.5);
        FVector Extent(RadiusCm / BridgeWire::BlockSize);
        FVector Normal = FVector::ZeroVector;
        FRotator Rotation = FRotator::ZeroRotator;
        if (Patch)
        {
            Normal = FVector(Patch->Normal).GetSafeNormal();
            Center = FVector(Patch->Center);
            if (!bCentered) Center += Normal * SurfaceOffsetBlocks;
            const FMatrix Basis = FRotationMatrix::MakeFromXY(
                BridgeWire::ToUnreal(Patch->Normal.X, Patch->Normal.Y, Patch->Normal.Z),
                BridgeWire::ToUnreal(Patch->WidthAxis.X, Patch->WidthAxis.Y, Patch->WidthAxis.Z));
            Rotation = bSmallIes ? BridgeWire::ToUnreal(Patch->Normal.X, -1.65, Patch->Normal.Z).Rotation()
                : Basis.Rotator();
            if (bFaceLight)
            {
                const FVector WorldExtent = Basis.GetUnitAxis(EAxis::Y).GetAbs() * (0.5 * WidthBlocks) +
                    Basis.GetUnitAxis(EAxis::Z).GetAbs() * (0.5 * HeightBlocks);
                Extent = FVector(WorldExtent.Y, WorldExtent.Z, WorldExtent.X);
            }
        }
        else if (bFaceLight)
        {
            Normal = FVector(FaceNormals[Face]);
            // A flush trapdoor has no air gap. Recess the virtual source behind the host face;
            // the per-light ray end bias clears that face while the ray still crosses the grate.
            Center = FVector(0.5) + Normal * (0.5 + (bCovered ? -CoveredSourceDepthBlocks : SurfaceOffsetBlocks));
            Extent = (FVector(1.0) - Normal.GetAbs()) * (0.5 * MaxRectSize);
            Rotation = BridgeWire::ToUnreal(FaceNormals[Face]).Rotation();
        }
        // Limit the entire source, including rotated rect corners and point-light spheres.
        const FVector Margin = Extent + FVector(SourceInsetBlocks);
        FVector Min = Margin;
        FVector Max = FVector(1.0) - Margin;
        if (bFaceLight && !bMegaLights)
        {
            // Raster shadow maps cannot use the ray end bias. Allow a 0.5 cm separation from the surface.
            const FVector Outset = Normal * (SurfaceOffsetBlocks + SourceInsetBlocks);
            Min += Outset.ComponentMin(FVector::ZeroVector);
            Max += Outset.ComponentMax(FVector::ZeroVector);
        }
        const FVector Position = FVector(Source.Block) + Center.BoundToBox(Min, Max);
        const FVector Location = BridgeWire::ToUnreal(Position.X, Position.Y, Position.Z) * BridgeWire::BlockSize;
        Active->TargetIntensity = BaseLumens * FMath::Pow(Level, 1.25f) * Candidate.FluxShare *
            (bShadowOnly ? DesiredShadow : 1.0f);
        if (Active->Admission == 0.0f) Active->BaseIntensity = Active->TargetIntensity;
        const FLinearColor Color = Source.bMaterial ? Candidate.Color : FLinearColor::FromSRGBColor(Source.Color);

        const auto Configure = [&](ULocalLightComponent& Light, bool bNew)
        {
            if (Light.GetRelativeLocation() != Location) Light.SetRelativeLocation(Location);
            if (!Light.GetRelativeRotation().Equals(Rotation)) Light.SetRelativeRotation(Rotation);
            if (auto* Rect = Cast<URectLightComponent>(&Light))
            {
                Rect->SetSourceWidth(WidthBlocks * BridgeWire::BlockSize);
                Rect->SetSourceHeight(HeightBlocks * BridgeWire::BlockSize);
                Rect->SetBarnDoorAngle(bCovered ? 55.0f : 88.0f);
                Rect->SetBarnDoorLength(bCovered ? 24.0f : 0.1f);
                const float EndBias = bCovered ? CoveredRayEndBiasCm : 1.0f;
                if (Rect->RayEndBias != EndBias)
                {
                    Rect->RayEndBias = EndBias;
                    Rect->MarkRenderStateDirty();
                }
            }
            else if (auto* PointLight = Cast<UPointLightComponent>(&Light))
            {
                if (Kind == ELightProxyKind::ProfiledPoint)
                {
                    PointLight->SetIESTexture(SmallEmitterIesProfile);
                }
                PointLight->SetSourceRadius(RadiusCm);
            }
            // BridgeQuality disables MegaLights screen traces, so the hardware path can sample
            // centered emitters without hitting raster-only housings or tracing each light separately.
            const bool bAllowMegaLights = bMegaLights || !bCentered;
            if (Light.bAllowMegaLights != bAllowMegaLights)
            {
                Light.bAllowMegaLights = bAllowMegaLights;
                Light.MarkRenderStateDirty();
            }
            Light.SetCastRaytracedShadows(bCentered && !bMegaLights && BridgeQuality::HardwareLighting()
                ? ECastRayTracedShadow::Enabled : ECastRayTracedShadow::Disabled);
            Light.SetVolumetricScatteringIntensity(bCentered ? 0.0f : 0.65f);
            Light.SetLightColor(Color);
            const float AttenuationRadius = bCentered ? 480.0f + 1220.0f * Level :
                bCovered ? 200.0f + 630.0f * Level : bFaceLight ? 240.0f + 810.0f * Level : 320.0f + 960.0f * Level;
            Light.SetAttenuationRadius(AttenuationRadius);
            Light.SetSpecularScale(bCentered ? 0.04f : bFaceLight ? FaceSpecularScale : 1.0f);
            if (bNew) Light.RegisterComponent();
            Light.SetVisibility(!GlassLighting.Replaces(Light));
        };
        Configure(*Main, bRegister);
        if (Active->AlternateSlot != INDEX_NONE)
        {
            Configure(*PointLightPool[Active->AlternateSlot], bRegisterAlternate);
        }
        UE_CLOG(bTrace && bRegister, LogMinecraftBridgeEnvironment, VeryVerbose,
            TEXT("Point light scene=%u block=%s face=%d kind=%u position=%s flux=%.2f lm radius=%.2f cm shadow=%d scattering=%.2f. attenuation=%.2f width=%.2f height=%.2f covered=%d direction=%s"),
            SceneSerial, *Source.Block.ToString(), int32(Face), uint32(Kind), *Location.ToString(), Active->TargetIntensity,
            RadiusCm, int32(Main->CastShadows), Main->VolumetricScatteringIntensity, Main->AttenuationRadius,
            WidthBlocks * BridgeWire::BlockSize, HeightBlocks * BridgeWire::BlockSize, bCovered, *Normal.ToString());
    }
}

void ABridgeViewer::TickPointLightFades(float DeltaSeconds)
{
    if (ActivePointLights.IsEmpty()) return;
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftFadePointLights);
    const int32 LocalShadowRange = BridgeQuality::HighVisualLocalShadowRange();
    const bool bMegaLights = BridgeQuality::MegaLights();
    int32 FadeStarts = bMegaLights ? 12 : 8;
    int32 SceneChangesLeft = bMegaLights ? 12 : 8;
    int32 IntensityWrites = bMegaLights ? 80 : 24;
    const float FadeDelta = FMath::Min(DeltaSeconds, 0.050f);
    const float Step = FadeDelta / BlockLightFadeSeconds;
    const float NearDistance = LightingLod && LightingLod->IsEnabled() ? LightingLod->NearDistance() : 0.0f;
    const bool bCameraMoved = CameraPositionMC != LastLightFadePosition || NearDistance != LastLightFadeNearDistance;
    LastLightFadePosition = CameraPositionMC;
    LastLightFadeNearDistance = NearDistance;
    const auto NeedsIntensity = [](float Before, float After)
    {
        return Before != After && (Before == 0.0f || After == 0.0f ||
            FMath::Abs(Before - After) > FMath::Max(MinBlockLightIntensity, 0.006f * FMath::Max(Before, After)));
    };
    const auto ApplyIntensity = [this](ULocalLightComponent& Light, float Intensity)
    {
        Light.SetIntensity(Intensity);
        GlassLighting.UpdateLocalIntensity(Light);
    };
    TArray<FIntVector, TInlineAllocator<12>> Retired;
    const auto Update = [&](const FIntVector& Key, FActiveBlockLight& Active)
    {
        if (!bCameraMoved && !Active.bFadePending && Active.bSelected && Active.bFadeSelected &&
            Active.Admission == 1.0f && Active.BaseIntensity == Active.TargetIntensity && Active.AlternateSlot == INDEX_NONE)
        {
            return true;
        }
        const bool bChangeFade = Active.bSelected != Active.bFadeSelected;
        if (bChangeFade && FadeStarts <= 0)
        {
            Active.bFadePending = true;
            return false;
        }
        const float Admission = FMath::Clamp(Active.Admission + (Active.bSelected ? Step : -Step), 0.0f, 1.0f);
        const float Base = FMath::FInterpTo(Active.BaseIntensity, Active.TargetIntensity, FadeDelta, 15.0f);
        const double DistanceSq = FVector::DistSquared(FVector(Active.Block) + FVector(0.5), CameraPositionMC);
        const double GlowStart = NearDistance > 0.0f ? double(NearDistance - 8.0f) : 60.0;
        const double GlowEnd = NearDistance > 0.0f ? double(NearDistance) : BlockLightDistance;
        const float Radial = DistanceSq <= FMath::Square(GlowStart) ? 1.0f :
            float(1.0 - FMath::SmoothStep(GlowStart, GlowEnd, FMath::Sqrt(DistanceSq)));
        const float Intensity = Base * FMath::SmoothStep(0.0f, 1.0f, Admission) * Radial;
        ULocalLightComponent& Main = *PointLightPool[Active.Slot];
        ULocalLightComponent* Alternate = Active.AlternateSlot == INDEX_NONE ? nullptr :
            PointLightPool[Active.AlternateSlot].Get();
        float Mix = Active.ShadowMix;
        float MainWeight = 1.0f;
        bool bFinishBlend = false;
        if (Alternate)
        {
            const float Target = Active.bKeepShadowBlend && Active.bShadowEligible
                ? (NearDistance > 0.0f ? 1.0f : LocalShadowWeight(FMath::Sqrt(DistanceSq), LocalShadowRange))
                : (Main.CastShadows ? 1.0f : 0.0f);
            Mix = FMath::FInterpConstantTo(Mix, Target, FadeDelta, 5.0f);
            MainWeight = Main.CastShadows ? Mix : 1.0f - Mix;
            bFinishBlend = Mix == Target && (MainWeight == 0.0f || MainWeight == 1.0f);
        }
        const float MainLevel = MainWeight * Intensity;
        const float AlternateLevel = (1.0f - MainWeight) * Intensity;
        const float MainGoal = MainLevel >= MinBlockLightIntensity ? MainLevel : 0.0f;
        const float AlternateGoal = AlternateLevel >= MinBlockLightIntensity ? AlternateLevel : 0.0f;
        const bool bWriteMain = NeedsIntensity(Main.Intensity, MainGoal);
        const bool bWriteAlternate = Alternate && NeedsIntensity(Alternate->Intensity, AlternateGoal);
        const bool bRetire = !Active.bSelected && Admission <= 0.0f;
        const int32 Writes = int32(bWriteMain) + int32(bWriteAlternate);
        // Crossing zero adds/removes the scene proxy in UE. Budget that separately
        // from the fast path for an already active light's brightness.
        const int32 SceneChanges = int32(bWriteMain && (Main.Intensity == 0.0f || MainGoal == 0.0f)) +
            int32(bWriteAlternate && (Alternate->Intensity == 0.0f || AlternateGoal == 0.0f));
        const int32 Changes = FMath::Max(SceneChanges, int32(bRetire || bFinishBlend));
        if (Writes > IntensityWrites || Changes > SceneChangesLeft)
        {
            Active.bFadePending = true;
            return false;
        }
        IntensityWrites -= Writes;
        SceneChangesLeft -= Changes;
        FadeStarts -= int32(bChangeFade);
        Active.bFadeSelected = Active.bSelected;
        Active.bFadePending = false;
        Active.Admission = Admission;
        Active.BaseIntensity = Base;
        Active.ShadowMix = Mix;
        if (bWriteMain) ApplyIntensity(Main, MainGoal);
        if (bWriteAlternate) ApplyIntensity(*Alternate, AlternateGoal);

        if (bRetire)
        {
            RecyclePointLight(Active.Slot);
            Retired.Add(Key);
        }
        if (Alternate && (bRetire || bFinishBlend))
        {
            if (!bRetire && MainWeight == 0.0f) Swap(Active.Slot, Active.AlternateSlot);
            RecyclePointLight(Active.AlternateSlot);
            Active.AlternateSlot = INDEX_NONE;
            --ActiveShadowBlends;
        }
        return true;
    };

    // Give the first deferred proxy priority next frame. Leave its interpolation at
    // the last applied value so a backlog cannot turn into an intensity jump.
    const int32 Count = ActivePointLights.Num();
    const int32 First = PointLightFadeStart % Count;
    TOptional<FIntVector> Next;
    for (int32 Pass = 0; Pass < (First == 0 ? 1 : 2); ++Pass)
    {
        int32 Index = 0;
        for (auto& Pair : ActivePointLights)
        {
            const int32 Current = Index++;
            if (Pass == 0 && Current < First) continue;
            if (Pass == 1 && Current >= First) break;
            if (!Update(Pair.Key, Pair.Value) && !Next.IsSet())
            {
                Next = Pair.Key;
            }
        }
    }
    for (const FIntVector& Key : Retired) ActivePointLights.Remove(Key);
    PointLightFadeStart = 0;
    if (Next.IsSet())
    {
        for (const auto& Pair : ActivePointLights)
        {
            if (Pair.Key == Next.GetValue()) break;
            ++PointLightFadeStart;
        }
    }
}

bool ABridgeViewer::ApplySectionGlass(BridgeWire::FReader Reader, int32 Size)
{
    if (Size < BridgeWire::SectionGlassHeaderBytes || Reader.U32() != SceneSerial)
    {
        return false;
    }
    const int32 X = Reader.I32();
    const int32 Y = Reader.I32();
    const int32 Z = Reader.I32();
    const FIntVector Section(X, Y, Z);
    return IsSectionInWorld(Section) && GlassLighting.Receive(Section, Reader, Size - 16, SectionEdits.Contains(Section));
}

void ABridgeViewer::UpdateGlassLighting()
{
    if (!GlassLighting.NeedsUpdate() || !Camera || !TerrainSun)
    {
        return;
    }
    TArray<ULocalLightComponent*, TInlineAllocator<64>> Lights;
    Lights.Reserve(ActivePointLights.Num());
    for (const auto& Pair : ActivePointLights)
    {
        Lights.Add(PointLightPool[Pair.Value.Slot]);
    }
    GlassLighting.Update(*this, Camera->GetActorLocation(), *TerrainSun, TerrainAtmosphere, Lights,
        PointLightRevision, BridgeQuality::HardwareLighting());
}

bool ABridgeViewer::DecodeSectionLights(BridgeWire::FReader Reader, int32 Size, const FIntVector& Section,
    TArray<BridgeWire::FSectionLight>& OutLights) const
{
    using namespace BridgeWire;
    if (Size < SectionLightsHeaderBytes || Reader.U32() != SceneSerial ||
        Reader.I32() != Section.X || Reader.I32() != Section.Y || Reader.I32() != Section.Z)
    {
        return false;
    }
    const int32 Count = Reader.U16();
    if (Count > MaxSectionLights || Size < SectionLightsHeaderBytes + Count * SectionLightBytes)
    {
        return false;
    }

    TBitArray<TInlineAllocator<MaxSectionLights / 32>> Seen(false, MaxSectionLights);
    const FIntVector Origin = Section * 16;
    TArray<FSectionLight> Lights;
    Lights.Reserve(Count);
    const uint8* End = Reader.Data + (Size - SectionLightsHeaderBytes);
    for (int32 I = 0; I < Count; ++I)
    {
        if (End - Reader.Data < SectionLightBytes) return false;
        const uint16 Packed = Reader.U16();
        const uint8 R = Reader.Byte();
        const uint8 G = Reader.Byte();
        const uint8 B = Reader.Byte();
        const uint8 EncodedLevel = Reader.Byte();
        const bool bMaterial = (EncodedLevel & 0x80) != 0;
        const bool bSampled = (EncodedLevel & 0x40) != 0;
        const uint8 Level = EncodedLevel & 0x3f;
        const uint8 Flags = Reader.Byte();
        const uint8 Faces = Flags & FaceMask;
        if (Packed >= MaxSectionLights || Level == 0 || Level > 15 || (bSampled && !bMaterial) || Seen[Packed] ||
            (Flags != 0 && ((Flags & FaceSource) == 0 || Faces == 0)) ||
            ((Flags & CoveredFace) != 0 && FMath::CountBits(uint32(Faces)) != 1u))
        {
            return false;
        }
        Seen[Packed] = true;
        const FIntVector Block = Origin + FIntVector(Packed & 15, (Packed >> 4) & 15, Packed >> 8);
        FSectionLight& Source = Lights.Add_GetRef({Block, FColor(R, G, B), Level, Flags, bMaterial, {}});
        if (bMaterial)
        {
            if (Reader.Data == End) return false;
            const int32 N = Reader.Byte();
            if (bSampled && End - Reader.Data < 4) return false;
            const uint32 Samples = bSampled ? Reader.U32() : 0;
            if ((bSampled && Samples == 0) || (N < 32 && (Samples >> N) != 0)) return false;
            if (N > MaxMaterialPatches || End - Reader.Data < N * MaterialPatchBytes) return false;
            Source.Patches.Reserve(N);
            for (int32 P = 0; P < N; ++P)
            {
                if (End - Reader.Data < MaterialPatchBytes) return false;
                FEmitterPatch Patch;
                for (int32 Axis = 0; Axis < 3; ++Axis) Patch.Center[Axis] = int16(Reader.U16()) / 1024.0f;
                for (int32 Axis = 0; Axis < 3; ++Axis) Patch.Normal[Axis] = int8(Reader.Byte()) / 127.0f;
                for (int32 Axis = 0; Axis < 3; ++Axis) Patch.WidthAxis[Axis] = int8(Reader.Byte()) / 127.0f;
                Patch.Width = Reader.U16() / 1024.0f;
                Patch.Height = Reader.U16() / 1024.0f;
                const uint8 Red = Reader.Byte(), Green = Reader.Byte(), Blue = Reader.Byte();
                Patch.Color = FColor(Red, Green, Blue);
                Patch.Power = Reader.Float();
                if (!FMath::IsNearlyEqual(Patch.Normal.SizeSquared(), 1.0f, 0.03f) ||
                    !FMath::IsNearlyEqual(Patch.WidthAxis.SizeSquared(), 1.0f, 0.03f) ||
                    FMath::Abs(FVector3f::DotProduct(Patch.Normal, Patch.WidthAxis)) > 0.03f ||
                    Patch.Height <= 0 || !(Patch.Power > 0 && Patch.Power <= 262144.0f)) return false;
                if ((Samples & (1u << P)) != 0)
                {
                    if (End - Reader.Data < MaterialSampleBytes) return false;
                    for (uint32& UV : Patch.Footprint.UV) UV = Reader.U32();
                    Patch.Footprint.Mode = Reader.Byte();
                    const uint8 TR = Reader.Byte(), TG = Reader.Byte(), TB = Reader.Byte();
                    Patch.SampleTint = FColor(TR,TG,TB);
                    Patch.SampleArea = Reader.Float();
                    if (Patch.Footprint.Mode > 4 || !(Patch.SampleArea > 0 && Patch.SampleArea <= 262144.f)) return false;
                }
                Source.Patches.Add(Patch);
            }
        }
    }
    if (Reader.Data != End) return false;
    OutLights = MoveTemp(Lights);
    return true;
}

void ABridgeViewer::TraceEnvironment() const
{
    if (!Environment)
    {
        return;
    }
    int32 LightCount = 0;
    for (const auto& Pair : SectionLights)
    {
        LightCount += Pair.Value.Num();
    }
    const auto& State = *Environment;
    const auto Moisture = TerrainWetness.GetLegacyMoisture();
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("SceneLighting scene=%u dimension=%u sunAngle=%.5f globalRain=%.3f thunder=%.3f localRain=%.3f localSnow=%.3f wetness=%.3f puddles=%.3f flash=%.3f moonPhase=%u medium=%u envEV=%.2f roof=%.2f expMode=%d expBias=%.1f localExp=%d precipChunks=%d bolts=%d lightSections=%d sources=%d active=%d pool=%d shadowBlends=%d. surfaceRain=%.3f wetHistory=%d puddleSteps=%llu activeFootsteps=%d. outdoorLighting=%.4f skylight=%.4f heightFog=%.4f. caveHitLighting=%d envClock=%.6f animationPaused=%d. nightVision=%.3f blindness=%.3f darkness=%.3f bossFog=%.3f heldLight=%u/%u/%u heldProxy=%d."),
        State.Scene, uint32(State.Dimension), State.SunAngle, State.GlobalRain, State.Thunder,
        State.LocalRain, State.LocalSnow, Moisture.Wetness, Moisture.Puddles, WeatherSim.SkyFlash,
        uint32(State.MoonPhase), uint32(State.Medium), WeatherSim.EnvBaseEV, ExposureSim.UnderRoofBlend,
        BridgeQuality::ExposureMode(), BridgeQuality::ExposureBias(), BridgeQuality::LocalExposureStrength(),
        ChunkPrecipData.Num(), ActiveLightningStrikes.Num(),
        SectionLights.Num(), LightCount, ActivePointLights.Num(), PointLightPool.Num(), ActiveShadowBlends,
        SurfaceRainRate, bTerrainWetHistoryReady, TerrainPuddleStepCount, TerrainPuddleImpacts.Num(),
        ExposureSim.CaveOutdoorLighting, TerrainSkyLight->Intensity, TerrainAtmosphere->HeightFogContribution,
        BridgeQuality::CaveHitLightingActive(), WeatherSim.Clock, IsEnvironmentClockPaused(State.Scene),
        State.NightVision, State.Blindness, State.Darkness, State.BossFog,
        State.HeldLightLevel, State.HeldLightSide, State.HeldLightKelvin, HeldLight && HeldLight->IsVisible());
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("DimensionLighting dimension=%u endKey=%d sky=%d fogHeight=%.0f lowerFog=%.4f volume=%d packed=%d ev=(%.2f,%.2f)"),
        uint32(State.Dimension), EndKeyLight->IsVisible(), TerrainSkyLight->IsVisible(), TerrainFog->GetComponentLocation().Z,
        TerrainFog->SecondFogData.FogDensity, TerrainFog->bEnableVolumetricFog, !bHardwareSceneLighting,
        ExposureSim.AutoBoundsEV.X, ExposureSim.AutoBoundsEV.Y);

    int32 RectCount = 0, PointCount = 0, ProfiledCount = 0, ShadowCount = 0, VisibleCount = 0, BehindCount = 0;
    float SumRadius = 0.0f, MaxRadius = 0.0f;
    TSet<FIntVector> UniqueBlocks;
    const FVector CamPos = Camera ? Camera->GetActorLocation() : FVector::ZeroVector;
    const FVector CamFwd = Camera ? Camera->GetActorForwardVector() : FVector::ForwardVector;
    for (const auto& Pair : ActivePointLights)
    {
        UniqueBlocks.Add(Pair.Value.Block);
        const ULocalLightComponent* Light = PointLightPool[Pair.Value.Slot];
        if (!Light) continue;
        const bool bVis = Light->IsVisible() && Light->Intensity > 0.0f;
        if (bVis) ++VisibleCount;
        if (bVis && Light->CastShadows) ++ShadowCount;
        if (Light->IsA<URectLightComponent>()) ++RectCount;
        else if (Light->IESTexture != nullptr) ++ProfiledCount;
        else ++PointCount;
        SumRadius += Light->AttenuationRadius;
        MaxRadius = FMath::Max(MaxRadius, Light->AttenuationRadius);
        if (bVis && FVector::DotProduct(Light->GetComponentLocation() - CamPos, CamFwd) < -Light->AttenuationRadius)
        {
            ++BehindCount;
        }
    }
    const int32 PoolTotal = ActivePointLights.Num();
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("PointLightBreakdown active=%d uniqueBlocks=%d visible=%d shadows=%d rect=%d point=%d profiled=%d behindCam=%d avgRadiusCm=%.0f maxRadiusCm=%.0f lodClusters=%d megaLights=%d"),
        PoolTotal, UniqueBlocks.Num(), VisibleCount, ShadowCount, RectCount, PointCount, ProfiledCount, BehindCount,
        PoolTotal > 0 ? SumRadius / float(PoolTotal) : 0.0f, MaxRadius,
        LightingLod ? LightingLod->ActiveClusterCount() : 0, BridgeQuality::MegaLights());
}
