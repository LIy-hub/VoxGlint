#include "BridgeViewer.h"
#include "BridgeSessionPerf.h"
#include "BridgeEnvironmentLog.h"
#include "BridgeRegionalWeather.h"
#include "BridgeGlassSun.h"
#include "BridgeWeatherWriter.h"
#include "BridgePrecipitationCodes.h"
#include "BridgeShotCapture.h"
#include "BridgeEndSkyContract.h"
#include "BridgeWaterSun.h"
#include "BridgeProxySpecular.h"
#include "BridgeQuality.h"
#include "BridgeEnvironmentMaterials.h"
#include "BridgeRasterCommon.h"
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
#include "Engine/VolumeTexture.h"
#include "Engine/TextureLightProfile.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "MaterialShared.h"
#include "ShaderCore.h"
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
#include "ProfilingDebugging/CsvProfiler.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "TextureResource.h"
#include "UObject/ConstructorHelpers.h"

DEFINE_LOG_CATEGORY(LogMinecraftBridgeEnvironment);
CSV_DEFINE_CATEGORY(McWeather, true);

namespace
{
    constexpr float WeatherCloudLayerHeightKm = 6.4f;
    constexpr float RealtimeCloudLayerHeightKm = 1.5f;
    constexpr float StockCloudLayerHeightKm = 4.4f;
    constexpr float DirectionalCloudShadowExtentKm = 12.0f;
    constexpr float VolumeCloudTraceDistanceKm = BridgeRegionalWeather::ProfileTraceKm;
    constexpr float StockCloudTraceDistanceKm = 62.0f;
    constexpr float MoonlessCloudAmbient = 0.08f;
    constexpr float MoonlessCloudSHScale = 0.10f;
    constexpr float ClearMieScale = 0.0031f;
    constexpr float ClearMieAnisotropy = 0.89f;
    constexpr float ClearAerialDistanceScale = 1.22f;
    constexpr float SunAngularDiameter = 0.5357f;
    constexpr float SunOcclusionDepthRangeCm = 5000000.0f;
    const FLinearColor SkyAndAerialLuminance(1.48f, 1.54f, 1.60f);
    const FLinearColor NightSkyLuminance(0.60f, 0.62f, 0.72f);
    constexpr double SpaceCmPerKm = 100000.0;
    constexpr double SpaceGroundLockY = 1000.0;
    constexpr float CloudFadeStartY = 1800.0f;
    constexpr float CloudFadeEndY = 3200.0f;
    const FVector GroundAtmosphereLocation(0.0, 0.0, BridgeRegionalWeather::GroundY * 100.0);
    constexpr float EndKeyIlluminance = 28.0f;
    const FVector GroundFogLocation(0.0, 0.0, 6400.0);
    const FLinearColor OverworldSkyLowerColor(0.04f, 0.05f, 0.07f);
    const FLinearColor CloudDeckSkyLowerColor(0.072f, 0.091f, 0.115f);
    const FColor OverworldCloudGroundAlbedo(121, 113, 106);
    const FColor CloudDeckGroundAlbedo(124, 137, 155);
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
    TAutoConsoleVariable<int32> CVarSunLightShaftOcclusion(TEXT("mcue.Sun.LightShaftOcclusion"), 1,
        TEXT("Enable directional sun light-shaft occlusion to mask sky-atmosphere/fog glow behind solid terrain."));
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
        float FabCloudFade = 1.0f;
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
        FVector2f FogRange{1650.0f, 3000.0f};
        FVector2f CloudRange{CloudFadeStartY, CloudFadeEndY};
        FVector2f FabCloudRange{1550.0f, 2600.0f};

        FSpaceEnvironmentFrame Evaluate(double PlayerY, bool bDeckLift) const
        {
            if (PlayerY <= StartY)
                return {};

            const double U = FMath::Clamp((PlayerY - StartY) / (FullPlanetY - StartY), 0.0, 1.0);
            const float Y = float(PlayerY);
            FSpaceEnvironmentFrame Frame;
            // The taller cloud shell puts its clear interval between 3.8 and 4.65 km.
            // Keep the near flight climb monotonic and rejoin the orbital curve beyond the decks.
            const double OrbitSpan = FullPlanetY - StartY;
            const double DeckLiftLimit = 0.65 * 390.0 / 1.5 *
                (3.0 * TargetOrbitKm / OrbitSpan) * FMath::Square(370.0 / OrbitSpan);
            const double DeckLiftKm = (bDeckLift && OrbitSpan > 760.0 ? FMath::Min(1.55, DeckLiftLimit) : 0.0) *
                FMath::SmoothStep(StartY, StartY + 340.0, PlayerY) *
                (1.0 - FMath::SmoothStep(StartY + 370.0, StartY + 760.0, PlayerY));
            Frame.OffsetKm = FMath::Min(TargetOrbitKm * U * U * U + DeckLiftKm + FMath::Max(0.0, PlayerY - FullPlanetY) * 0.5,
                MaxOrbitKm);
            Frame.Factor = FMath::SmoothStep(SurfaceRange.X, SurfaceRange.Y, Y);
            Frame.NightUnlock = FMath::SmoothStep(NightSkyRange.X, NightSkyRange.Y, Y);
            Frame.FogFade = 1.0f - FMath::SmoothStep(FogRange.X, FogRange.Y, Y);
            Frame.CloudFade = 1.0f - FMath::SmoothStep(CloudRange.X, CloudRange.Y, Y);
            const float FabCloudWeight = 1.0f - FMath::SmoothStep(FabCloudRange.X, FabCloudRange.Y, Y);
            // Dense clouds stay opaque when their extinction is only halved.
            // Give the satellite layer room during the shared altitude range.
            Frame.FabCloudFade = FMath::Pow(FabCloudWeight, 8.0f);
            Frame.bHideNearTerrain = bFadeNearChunks && PlayerY >= HideTerrainY;
            return Frame;
        }
    };

    float WeatherSunDiskVisibility(float Overcast, float Thunder)
    {
        return 1.0f - FMath::SmoothStep(0.55f, 0.94f, FMath::Max(Overcast, Thunder));
    }

    FSpaceEnvironmentFrame EvaluateOverworldSpace(double PlayerY, bool bDeckLift = false)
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
        return Config.Evaluate(PlayerY, bDeckLift);
    }

    // Direct daylight stops at the horizon, but diffuse skylight persists through
    // twilight. Round max(0, sin(elevation)) within four degrees of the horizon.
    // Both value and slope meet the original curve at either end.
    float TerrainSkyLuminance(float SunAltitude, float Overcast)
    {
        constexpr float Width = 0.07f;
        const float DiffuseDaylight = SunAltitude >= Width ? SunAltitude :
            FMath::Square(FMath::Max(0.0f, SunAltitude + Width)) / (4.0f * Width);
        return FMath::Lerp(2.2f, 210.0f, FMath::Pow(DiffuseDaylight, 0.72f)) *
            FMath::Lerp(1.0f, 0.45f, Overcast);
    }

    // The atmosphere still needs a bright sun below the horizon. Raster lighting
    // reads source lux without the long grazing path. Fade to zero before swapping
    // to the antipodal key, using the continuous elevation rather than the VSM grid.
    constexpr float RasterMoonRise = 0.05f;
    float RasterKeyVisibility(float SunAltitude)
    {
        return FMath::SmoothStep(0.0f, 0.16f, SunAltitude) +
            FMath::SmoothStep(RasterMoonRise, 0.20f, -SunAltitude);
    }

    BridgeRegionalWeather::FTarget WeatherTarget(const BridgeWire::FEnvironmentState& State, bool bAllowed)
    {
        return BridgeRegionalWeather::ResolveTarget(BridgeRegionalWeather::ReadControls().Weather,
            bAllowed && State.Dimension == BridgeWire::EDimension::Overworld,
            {State.GlobalRain, State.Thunder, State.LocalRain, State.LocalSnow, BridgeScene::SurfaceRain(State)});
    }

    void UpdateCloudSurfaceShadow(UDirectionalLightComponent& Light, float LightAltitude, float DeckTopKm)
    {
        if (!Light.bCastCloudShadows)
        {
            return;
        }

        // A grazing ray crosses many kilometres of cloud per degree. When the
        // reference deck no longer fits in UE's shadow trace, small rotations
        // can move the entire landscape into or out of cloud shadow.
        const float TraceHeightKm = 2.0f * DirectionalCloudShadowExtentKm * LightAltitude;
        const float Strength = FMath::SmoothStep(DeckTopKm, 2.0f * DeckTopKm, TraceHeightKm);
        // UE copies this property into the light proxy. Bound proxy rebuilds
        // during the transition and always reach the exact day/night endpoints.
        const float Previous = Light.CloudShadowOnSurfaceStrength;
        if (FMath::Abs(Strength - Previous) >= 0.02f ||
            ((Strength == 0.0f || Strength == 1.0f) && Strength != Previous))
        {
            Light.CloudShadowOnSurfaceStrength = Strength;
            Light.MarkRenderStateDirty();
        }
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
    TAutoConsoleVariable<int32> CVarVoxelWaterSky(TEXT("mcue.Water.VoxelSkyOcclusion"), 1,
        TEXT("Occlude fallback sky behind reflected geometry when voxel GI uses water SSR."));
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

    void UpdateNightSkyParameters(UMaterialInstanceDynamic& Sky, int32 PresetTier, double GameTimeSec, float SkyRadiance)
    {
        static const struct
        {
            FName Parameter;
            const TAutoConsoleVariable<float>* Override;
            bool bRadiance = false;
        } Controls[] =
        {
            { TEXT("NightAirglowIntensity"), &CVarNightSkyAirglow, true },
            { TEXT("NightMilkyWayIntensity"), &CVarNightSkyGalaxy, true },
            { TEXT("NightDimStarIntensity"), &CVarNightSkyDim, true },
            { TEXT("NightHeroStarIntensity"), &CVarNightSkyHero, true },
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
            Sky.SetScalarParameterValue(Control.Parameter, Control.bRadiance ? Value * SkyRadiance : Value);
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
    TAutoConsoleVariable<int32> CVarCloudScaleMode(TEXT("mcue.Clouds.ScaleMode"), 1,
        TEXT("1 = true metres above sea level (default), 0 = compressed Y192 flight scale. Built-in regional clouds only."));
    TAutoConsoleVariable<int32> CVarCloudLight(TEXT("mcue.Clouds.LightMode"), -1,
        TEXT("-1 automatic, 0 secondary shadow rays, 1 native Beer shadow map when available."));
    TAutoConsoleVariable<float> CVarCloudNearRange(TEXT("mcue.Clouds.NearRangeKm"), 0.f,
        TEXT("0 automatic, 8..50 near-deck trace limit in profile km. 50 keeps full range. Deep storms retain full range."));
    TAutoConsoleVariable<float> CVarCloudBeerDetail(TEXT("mcue.Clouds.BeerDetail"), 1.f,
        TEXT("Small-scale ambient occlusion at the edge of cloud shadow map texels, 0..1."));
    TAutoConsoleVariable<float> CVarCloudWindMps(TEXT("mcue.Clouds.WindMps"), 9.37f,
        TEXT("Main wind at the start of the weather clock, metres per second. Daily travel wraps on the lattice."));
    TAutoConsoleVariable<int32> CVarPhysicalOzone(TEXT("mcue.Atmosphere.Ozone"), 1,
        TEXT("1 = UE absorption coefficients and 25 km ASL peak, 0 = original art direction."));
    void ApplyOzone(USkyAtmosphereComponent& Atmosphere)
    {
        const bool Physical = CVarPhysicalOzone.GetValueOnGameThread() != 0;
        // One absorption profile in UE's optical-depth integration. Aerosols
        // and rain affect the Mie terms separately, never the ozone column.
        const float TipKm = Physical ? 25.f + BridgeRegionalWeather::SeaKm : 24.f;
        const float Absorption = Physical ? .001881f : .0021f;
        if (Atmosphere.OtherTentDistribution.TipAltitude == TipKm &&
            Atmosphere.OtherAbsorptionScale == Absorption) return;
        Atmosphere.OtherTentDistribution.TipAltitude = TipKm;
        Atmosphere.OtherTentDistribution.TipValue = 1.f;
        Atmosphere.OtherTentDistribution.Width = 15.f;
        Atmosphere.SetOtherAbsorptionScale(Absorption);
        Atmosphere.SetOtherAbsorption(Physical ? FLinearColor(.000650f / Absorption, 1.f, .000085f / Absorption)
            : FLinearColor(.32f, 1.f, .05f));
    }
    TAutoConsoleVariable<int32> CVarRegionalCloudLod(TEXT("mcue.Clouds.RegionalLOD"), 1,
        TEXT("Distance filtering of the regional volume. 0 = full detail reference, 1 = preset distances, 2 = earlier falloff."));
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


    // With uniform 24-block splits, a rotating sun can move a window or player
    // silhouette by a full coarse shadow texel between ticks. Reserve the first
    // split for nearby receivers. Keep the fixed End key light's wider split.
    constexpr float SunCsmFirstSplitBlocks = 3.0f;
    constexpr float EndCsmFirstSplitBlocks = 32.0f;

    float ComputeCsmDistributionExponent(int32 Cascades, float DistanceBlocks, float TargetFirstCascadeBlocks)
    {
        if (Cascades <= 1 || DistanceBlocks <= TargetFirstCascadeBlocks * float(Cascades))
        {
            return 1.0f;
        }
        const float DesiredScaleSum = DistanceBlocks / TargetFirstCascadeBlocks;
        float Lo = 1.0f;
        float Hi = 4.0f;
        for (int32 Iter = 0; Iter < 16; ++Iter)
        {
            const float Mid = 0.5f * (Lo + Hi);
            float Sum = 0.0f;
            float Term = 1.0f;
            for (int32 I = 0; I < Cascades; ++I)
            {
                Sum += Term;
                Term *= Mid;
            }
            if (Sum < DesiredScaleSum)
            {
                Lo = Mid;
            }
            else
            {
                Hi = Mid;
            }
        }
        return FMath::Clamp(0.5f * (Lo + Hi), 1.0f, 4.0f);
    }
    // In editor -game the first shader map can take minutes on a cold
    // Metal cache. Never wait for a cloud permutation before OpenListener.
    // Offline captures still require complete materials on their first frame.
    bool PrepareCloudShader(UMaterialInterface& Material, bool bCapture)
    {
#if WITH_EDITOR
        if (!bCapture)
        {
            if (auto* Resource = Material.GetMaterialResource(GMaxRHIShaderPlatform))
            {
                if (!Resource->IsGameThreadShaderMapComplete())
                    Resource->SubmitCompileJobs_GameThread(EShaderCompileJobPriority::Normal);
                return true;
            }
        }
#endif
        Material.EnsureIsComplete();
        return Material.IsComplete();
    }

    bool CloudShaderReady(UMaterialInstanceDynamic* Instance)
    {
#if WITH_EDITOR
        // IsComplete on a dynamic instance alone ignores its parent.
        if (Instance && Instance->Parent)
        {
            if (const auto* Resource = Instance->Parent->GetMaterialResource(GMaxRHIShaderPlatform))
                return Resource->IsGameThreadShaderMapComplete();
            return Instance->Parent->IsComplete();
        }
#endif
        return Instance != nullptr;
    }

    UMaterialInstanceDynamic* LoadCloudVolume(UObject* Owner, const TCHAR* Path, bool bCapture)
    {
        UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, Path);
        UMaterial* Base = Material ? Material->GetMaterial() : nullptr;
        if (!Base || Base->MaterialDomain != MD_Volume || !Base->GetUsageByFlag(MATUSAGE_VolumetricCloud))
        {
            return nullptr;
        }
        return PrepareCloudShader(*Material, bCapture) ? UMaterialInstanceDynamic::Create(Material, Owner) : nullptr;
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
        Light->CloudShadowExtent = DirectionalCloudShadowExtentKm;
        Light->CloudShadowOnSurfaceStrength = 1.0f;
        Light->CloudShadowOnAtmosphereStrength = 0.0f;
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
    TerrainSun->SetVolumetricScatteringIntensity(1.65f);
    // Mask screen-space sun sky/fog glow behind solid terrain (50 km range keeps the 1,000 km SkyDome unoccluded).
    TerrainSun->SetEnableLightShaftOcclusion(true);
    TerrainSun->SetOcclusionMaskDarkness(0.10f);
    TerrainSun->SetOcclusionDepthRange(SunOcclusionDepthRangeCm);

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
    EndKeyLight->SetCascadeDistributionExponent(ComputeCsmDistributionExponent(4, 220.0f, EndCsmFirstSplitBlocks));
    EndKeyLight->SetCascadeTransitionFraction(0.18f);
    EndKeyLight->ShadowSharpen = 0.35f;
    EndKeyLight->ContactShadowLengthInWS = true;
    EndKeyLight->ContactShadowLength = 65.0f;
    EndKeyLight->ContactShadowCastingIntensity = 0.72f;
    EndKeyLight->SetVolumetricScatteringIntensity(3.4f);

    // Earth-scale scattering and a balanced ozone absorption band.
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
    ApplyOzone(*TerrainAtmosphere);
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
    TerrainFog->SetVolumetricFogDistance(36000.0f);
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
    TerrainClouds->SetViewSampleCountScale(BridgeRegionalWeather::ViewSampleScale);
    TerrainClouds->SetShadowViewSampleCountScale(2.4f);
    TerrainClouds->SetVisibleInRealTimeSkyCaptures(false);
    TerrainClouds->SetGroundAlbedo(OverworldCloudGroundAlbedo);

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

void ABridgeViewer::RequestCloudVolumes(bool bCapture)
{
    if (bCloudVolumesRequested) return;
    bCloudVolumesRequested = true;
    static const TCHAR* const Paths[] = {
        TEXT("/Game/CloudStudy/M_CloudShadowMap.M_CloudShadowMap"),
        TEXT("/Game/CloudStudy/M_CloudStudy.M_CloudStudy"),
        TEXT("/Game/Bridge/MI_EpicCloudLayers.MI_EpicCloudLayers"),
        TEXT("/Game/Bridge/MI_McStockCloudVolume.MI_McStockCloudVolume"),
        TEXT("/Game/CloudStudy/MI_McSpaceCloudStudy.MI_McSpaceCloudStudy"),
        TEXT("/Game/Bridge/MI_McSpaceEpicCloudLayers.MI_McSpaceEpicCloudLayers"),
        TEXT("/Game/Bridge/MI_McSpaceStockCloudVolume.MI_McSpaceStockCloudVolume"),
    };
    auto Bind = [this, bCapture]()
    {
        ShadowMapCloudMaterial = LoadCloudVolume(this, Paths[0], bCapture);
        RealtimeCloudMaterial = LoadCloudVolume(this, Paths[1], bCapture);
        CloudMaterial = LoadCloudVolume(this, Paths[2], bCapture);
        StockCloudMaterial = LoadCloudVolume(this, Paths[3], bCapture);
        SpaceRealtimeCloudMaterial = LoadCloudVolume(this, Paths[4], bCapture);
        SpaceWeatherCloudMaterial = LoadCloudVolume(this, Paths[5], bCapture);
        SpaceStockCloudMaterial = LoadCloudVolume(this, Paths[6], bCapture);
        for (UMaterialInstanceDynamic* Volume : {RealtimeCloudMaterial.Get(), ShadowMapCloudMaterial.Get(), CloudMaterial.Get(),
            SpaceRealtimeCloudMaterial.Get(), SpaceWeatherCloudMaterial.Get()})
        {
            if (Volume)
                Volume->SetScalarParameterValue(TEXT("CloudTraceDistanceKm"), VolumeCloudTraceDistanceKm);
        }
        FLinearColor DefaultWeather;
        bHasRegionalCloud = RealtimeCloudMaterial && RealtimeCloudMaterial->GetVectorParameterDefaultValue(
            FHashedMaterialParameterInfo(FName(TEXT("RegionalGeometry"))), DefaultWeather);
        UE_CLOG(!bHasRegionalCloud, LogMinecraftBridgeEnvironment, Warning,
            TEXT("Regional cloud inputs unavailable, using legacy clouds. Rebuild M_CloudStudy with MCUE_REGIONAL_CLOUD_ONLY=1."));
        UE_CLOG(!RealtimeCloudMaterial || !CirrusSkyMaterial, LogMinecraftBridgeEnvironment, Warning,
            TEXT("Could not load the complete real-time cumulus and cirrus materials."));
        UE_LOG(LogMinecraftBridgeEnvironment, Display, TEXT("BridgeCloudMaterials cumulus=%s cirrus=%s weather=%s"),
            *GetPathNameSafe(RealtimeCloudMaterial ? RealtimeCloudMaterial->GetMaterial() : nullptr),
            *GetPathNameSafe(CirrusSkyMaterial ? CirrusSkyMaterial->GetMaterial() : nullptr),
            *GetPathNameSafe(CloudMaterial ? CloudMaterial->GetMaterial() :
                (StockCloudMaterial ? StockCloudMaterial->GetMaterial() : nullptr)));
    };
    if (bCapture)
    {
        Bind();
        return;
    }
    TArray<FSoftObjectPath> Assets;
    for (const TCHAR* Path : Paths) Assets.Emplace(Path);
    UAssetManager::GetStreamableManager().RequestAsyncLoad(MoveTemp(Assets),
        FStreamableDelegate::CreateWeakLambda(this, MoveTemp(Bind)));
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
    // Apply process-only scale and low-cloud switches before warming the
    // volume material. A compressed or explicitly disabled run can skip it.
    if (BridgeRegionalWeather::ReadControls().Cloud == BridgeRegionalWeather::ECloud::Auto &&
        CVarCloudScaleMode.GetValueOnGameThread() != 0) LocalClouds.Prepare();
    const bool bCapture = ShotCapture != nullptr;
    TerrainClouds->SetMaterial(nullptr);

    if (UMaterialInterface* SkyBase = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McSkyDome.M_McSkyDome")))
    {
        SkyBase->EnsureIsComplete();
        SkyDomeMaterial = UMaterialInstanceDynamic::Create(SkyBase, this);
        SkyDomeMaterial->SetScalarParameterValue(TEXT("SunAngularDiameterDegrees"), SunAngularDiameter);
        TerrainSkyDome->SetMaterial(0, SkyDomeMaterial);
    }

    const auto LoadSkyVariant = [this, bCapture](const TCHAR* Path) -> UMaterialInstanceDynamic*
    {
        UMaterialInterface* Asset = LoadObject<UMaterialInterface>(nullptr, Path);
        if (const UMaterial* Base = Asset ? Asset->GetMaterial() : nullptr; Base && Base->bIsSky)
        {
            if (PrepareCloudShader(*Asset, bCapture))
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

    if (bCapture) RequestCloudVolumes(true);
    // The sky and weather simulation can use the regional model without a
    // volume. Validate its material inputs once the player enables volumes.
    else bHasRegionalCloud = true;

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

    PrecipGrid.Initialize();
    Wetness.InitializeTerrainWetnessTextures(FBridgePrecipitationGrid::PrecipGridSize);

    // Build procedural 2D IES mask for single-face flush emitters (e.g. magma blocks in flat ground).
    NearLighting.CreateBlockLightProfiles(*this);

    // Seed deterministic rain/snow particle pools around the camera.
    WaterGrid.Initialize();

    WeatherPresentation.SeedParticles();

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
    return FBridgeExposureSimulation::SampleRoofCoverage(CameraPose.Position(),
        PrecipGrid.IsReady() && !PrecipitationColumns.IsEmpty(),
        [this](int32 X, int32 Z, int32& TopY, uint8& BiomeType)
        {
            return SamplePrecipColumn(X, Z, TopY, BiomeType);
        });
}

float ABridgeViewer::UpdateCaveOutdoorLighting(float DeltaSeconds, bool bOverworldAir, const TOptional<FRoofSample>& Roof)
{
    return ExposureSim.UpdateCaveOutdoorLighting(DeltaSeconds, CameraPose.Frames() != 0, bOverworldAir, Roof,
        [this]() { return Environment->Flags; },
        [this]() -> TOptional<uint8>
        {
            return ShotCapture && ShotCapture->HasCameraOverride() && VoxelLighting
                ? VoxelLighting->Window.SampleLight(CameraPose.Position()) : TOptional<uint8>();
        },
        [this]() { return Camera && VoxelLighting; },
        [this]()
        {
            const UCameraComponent* View = Camera->GetCameraComponent();
            const auto ToMC = [](const FVector& V) { return FVector(-V.Y, V.Z, V.X); };
            const double HalfWidth = FMath::Tan(FMath::DegreesToRadians(View->FieldOfView * 0.5));
            const double HalfHeight = HalfWidth / FMath::Max(View->AspectRatio, 0.1f);
            return VoxelLighting->Window.SeesDaylight(CameraPose.Position(), ToMC(View->GetForwardVector()),
                ToMC(View->GetRightVector()) * HalfWidth, ToMC(View->GetUpVector()) * HalfHeight);
        });
}

void ABridgeViewer::UpdateCaveHitLighting(float OutdoorLighting, bool bEnd, bool bNether, const TOptional<FRoofSample>& Roof)
{
    // Streamed terrain has no mesh cards. In lit caves, off-screen reflectors
    // need hit lighting when screen traces cannot see the lit faces.
    const bool bActive = BridgeQuality::CaveHitLightingActive();
    bool bUseHitLighting = false;
    if (bNether && FBridgeNetherAtmosphere::IsEnabled())
    {
        if (BridgeQuality::HardwareGiEnabled())
        {
            if (CameraPose.Position().Y < 127.5 && RegionOwner.SectionCount() > 0)
            {
                bUseHitLighting = true;
            }
            else
            {
                const double RadiusSq = FMath::Square(20.0);
                bUseHitLighting = NearLighting.HasAdmittedLightNear(CameraPose.Position(), RadiusSq);
            }
        }
    }
    else
    {
        const bool bCovered = bEnd ? Roof.IsSet() && Roof->Cover > (bActive ? 0.35f : 0.55f)
            : OutdoorLighting < (bActive ? 0.20f : 0.02f);
        if (bCovered && BridgeQuality::HardwareGiEnabled())
        {
            const double RadiusSq = FMath::Square(bEnd || bActive ? 16.0 : 14.0);
            bUseHitLighting = NearLighting.HasAdmittedLightNear(CameraPose.Position(), RadiusSq);
        }
    }
    BridgeQuality::SetCaveHitLighting(bUseHitLighting);
}

float ABridgeViewer::SampleWaterSkyExposure() const
{
    constexpr uint32 KnownWater = (1u << 26) | (1u << 27);
    constexpr uint32 OpenSky = 1u << 28;
    constexpr uint32 SaturatedDepth = 1u << 31;
    const FVector2d EyeInCellCenters(CameraPose.Position().X - 0.5, CameraPose.Position().Z - 0.5);
    const FIntPoint Corner(FMath::FloorToInt32(EyeInCellCenters.X), FMath::FloorToInt32(EyeInCellCenters.Y));
    const auto Sample = [this](FIntPoint Position) -> float
    {
        const uint32 Cell = WaterGrid.Column(Position);
        if ((Cell & KnownWater) == KnownWater)
        {
            const double Surface = MinY + double(Cell & 2047u) + double((Cell >> 11) & 63u) / 64.0;
            const double Floor = FMath::CeilToDouble(Surface) - double((Cell >> 17) & 31u);
            const double Depth = Surface - CameraPose.Position().Y;
            // Match the layer containing the eye. A higher, open pool cannot light a separate cave.
            if (Depth >= -0.65 && (CameraPose.Position().Y >= Floor || (Cell & SaturatedDepth) != 0))
            {
                return (Cell & OpenSky) != 0 ? float(FMath::Exp(-0.045 * FMath::Max(0.0, Depth))) : 0.0f;
            }
        }
        int32 RoofY = MinY;
        uint8 BiomeType = BridgeWire::PrecipNone;
        return SamplePrecipColumn(Position.X, Position.Y, RoofY, BiomeType) &&
            double(RoofY) <= CameraPose.Position().Y + 1.6 ? 1.0f : 0.0f;
    };
    return FMath::BiLerp(Sample(Corner), Sample(Corner + FIntPoint(1, 0)),
        Sample(Corner + FIntPoint(0, 1)), Sample(Corner + FIntPoint(1, 1)),
        float(EyeInCellCenters.X - Corner.X), float(EyeInCellCenters.Y - Corner.Y));
}

void ABridgeViewer::UpdateExposureSettings(float DeltaSeconds, float EnvBaseEV, bool bOverworld, bool bAir,
    float WaterWeight, float DaylightFill)
{
    WeatherSim.EnvBaseEV = EnvBaseEV;
    if (!Camera || CameraPose.Frames() == 0 || DeltaSeconds <= 0.0f)
    {
        return;
    }

    const bool bReset = ExposureSim.NeedsSeed();
#if !UE_BUILD_SHIPPING
    static const bool bTraceExposure = FParse::Param(FCommandLine::Get(), TEXT("BridgeExposureTrace"));
    UE_CLOG(bReset && bTraceExposure, LogMinecraftBridgeEnvironment, Display,
        TEXT("ExposureSeed at=%.6f scene=%u eye=(%.2f,%.2f,%.2f)"), FPlatformTime::Seconds(), SceneState.Serial(),
        CameraPose.Position().X, CameraPose.Position().Y, CameraPose.Position().Z);
#endif
    ExposureSim.RecordExposureFrame(Environment->Dimension, CameraPose.Position());
    const bool bOverworldAir = bOverworld && bAir;
    const bool bEnd = Environment->Dimension == BridgeWire::EDimension::End;
    const bool bNether = Environment->Dimension == BridgeWire::EDimension::Nether;
    const bool bNetherModern = bNether && FBridgeNetherAtmosphere::IsEnabled();
    const float FireRes = (bNetherModern && NetherAtmosphere) ? NetherAtmosphere->GetFireResistance() : 0.0f;
    const float Alpha = ExposureSim.SmoothRoofAndFixedEV(bReset, DeltaSeconds, EnvBaseEV, bOverworldAir, WaterWeight);

    const int32 Mode = BridgeQuality::ExposureMode(); // 0=Fixed, 1=Auto, 2=Gentle
    const float UserBiasEV = BridgeQuality::ExposureBias();
    const float NightExposure = bOverworldAir
        ? NightLightingWeight(WeatherSim.SunDirection.Z) * (1.0f - WaterWeight) : 0.0f;
    // Share the smoothed outdoor-light transition with the cave exposure.
    const float CaveExposure = bOverworldAir
        ? FMath::SmoothStep(0.45f, 0.95f, 1.0f - ExposureSim.GetCaveOutdoorLighting()) * (1.0f - WaterWeight) : 0.0f;
    const float RequestedLocalAmt = BridgeQuality::LocalExposureStrength() * 0.01f;
    const float DayToNightLocalScale = FMath::Lerp(1.0f, 0.50f, NightExposure);
    const float LocalAmt = RequestedLocalAmt * (bEnd ? 0.55f :
        (bNetherModern ? 0.78f : FMath::Lerp(DayToNightLocalScale, 0.50f, CaveExposure)));

    FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
    // Compress sunlit stone and lift shaded faces locally. A user strength of zero stays neutral.
    const float LocalScale = LocalAmt / 0.60f;
    Post.LocalExposureHighlightContrastScale = 1.0f - FMath::Lerp(0.08f, 0.17f, DaylightFill) * LocalScale;
    Post.LocalExposureShadowContrastScale = 1.0f - FMath::Lerp(0.26f, 0.48f, DaylightFill) * LocalScale;

    const bool bGentle = (Mode == 2);
    float MinEV = 2.0f;
    float MaxEV = 12.6f;
    if (bOverworld && bAir)
    {
        const float OutdoorMinEV = FMath::Max(2.0f, EnvBaseEV - (bGentle ? 1.5f : 2.6f));
        // A nearby roof alone can be foliage. A cave needs substantial roof depth and little sky light.
        MinEV = FMath::Max(2.0f, OutdoorMinEV - 0.8f * ExposureSim.GetRoofTarget());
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
    else if (bNetherModern)
    {
        if (bAir)
        {
            // Calibrated around hardware-lit Nether radiances so lava seas never crush surrounding blackstone.
            MinEV = bGentle ? 2.05f : 1.85f;
            MaxEV = bGentle ? 4.45f : 4.60f;
        }
        else
        {
            MinEV = FMath::Lerp(3.2f, 2.3f, FireRes);
            MaxEV = FMath::Lerp(5.8f, 4.8f, FireRes);
        }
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
    if (bOverworldAir && BridgeQuality::SoftwareTracing())
    {
        MinEV = FMath::Lerp(MinEV, FMath::Min(MinEV, bGentle ? 2.40f : 1.85f),
            ExposureSim.GetIndoorMetering() * (1.f - WaterWeight));
    }

    // UE clamps the smoothed eye adaptation to these bounds every frame. Smooth the bounds
    // themselves, limiting their change even when a single sky-light sample changes abruptly.
    const FVector2f Bounds = ExposureSim.SmoothBounds(bReset, DeltaSeconds, MinEV, MaxEV, Alpha);

    // Move the lower percentile past the End's nearly black sky, and keep Nether lava peaks from pumping dark caverns.
    Post.HistogramLogMax = bEnd ? 8.0f : (bNetherModern ? 9.0f : FMath::Lerp(15.0f, 5.5f, CaveExposure));
    Post.AutoExposureLowPercent = bEnd ? 62.0f : (bNetherModern ? (bGentle ? 42.0f : 38.0f) : FMath::Lerp(bGentle ? 44.0f : 35.0f, 28.0f, CaveExposure));
    Post.AutoExposureHighPercent = bEnd ? 88.0f : (bNetherModern ? (bGentle ? 78.0f : 74.0f) : FMath::Lerp(bGentle ? 76.0f : 72.0f, 60.0f, CaveExposure));
    if (Mode == 0)
    {
        // Fixed scene-driven exposure: zero camera-angle pumping, smooth day/night/weather tracking.
        const float FixedEV = ExposureSim.GetSmoothedFixedEV();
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
    const float FlashSpeedUp = bEndSupernovaLock ? 0.22f : (FMath::Max(WeatherSim.Climate.SkyFlash(), AtmosphereBus.LightningIntensity) > 0.08f ? 0.35f : BaseUp);
    Post.AutoExposureSpeedUp = FMath::Lerp(FlashSpeedUp, bGentle ? 1.0f : 1.5f, CaveExposure);
    Post.AutoExposureSpeedDown = FMath::Lerp(BaseDown, bGentle ? 0.9f : 1.25f, CaveExposure);
}

void ABridgeViewer::RefreshEnvironmentQuality()
{
    BridgeQuality::Tick();
    BridgeQuality::SetVoxelDataReady(VoxelLighting && Environment.IsSet() && CameraPose.Frames() > 0 &&
        VoxelLighting->Window.Num() > 0);
    const uint32 Revision = BridgeQuality::Revision();
    if (AppliedQualityRevision == Revision)
    {
        return;
    }
    AppliedQualityRevision = Revision;
    const bool bWindShadows = BridgeQuality::PresetTier() >= 4 && BridgeQuality::FoliageWindEnabled() &&
        Environment && Environment->Dimension == BridgeWire::EDimension::Overworld;
    const bool bOpaqueRayFoliage = BridgeQuality::OpaqueTerrainRayFoliage();
    const bool bRigidTerrainShadowCache = BridgeQuality::UsesRigidTerrainShadowCache();
    RegionOwner.ApplyQuality(bOpaqueRayFoliage, bRigidTerrainShadowCache, bWindShadows);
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
    const bool bVoxelGi = BridgeQuality::VoxelGiEnabled();
    const int32 Tier = BridgeQuality::PresetTier(); // 0=Perf, 1=Balanced, 2=High, 3=Ultra, 4=Cinematic

    FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
    Post.bOverride_ReflectionMethod = !bLumenReflections;
    Post.ReflectionMethod = bVoxelGi && BridgeQuality::VoxelReflectionRoughness() > 0
        ? EReflectionMethod::None : EReflectionMethod::ScreenSpace;
    Post.bOverride_DynamicGlobalIlluminationMethod = !bLumenGi;
    Post.DynamicGlobalIlluminationMethod = bVoxelGi
        ? EDynamicGlobalIlluminationMethod::Plugin : EDynamicGlobalIlluminationMethod::None;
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
    const int32 EffectiveCsmCascades = HighVisualCsmCascades > 0
        ? HighVisualCsmCascades : DefaultDirectional->DynamicShadowCascades;
    const float EffectiveCsmDistanceBlocks = HighVisualCsmDistance > 0
        ? float(HighVisualCsmDistance)
        : (DefaultDirectional->DynamicShadowDistanceMovableLight / BridgeWire::BlockSize);
    // Limit the ratio of successive split widths on three-cascade and long-range setups.
    const float TargetDistributionExponent = HighVisualCsmCascades > 0
        ? FMath::Min(3.0f, ComputeCsmDistributionExponent(EffectiveCsmCascades, EffectiveCsmDistanceBlocks,
            SunCsmFirstSplitBlocks))
        : DefaultDirectional->CascadeDistributionExponent;
    const float TargetTransitionFraction = HighVisualCsmCascades > 0
        ? 0.18f : DefaultDirectional->CascadeTransitionFraction;
    const float TargetShadowSharpen = HighVisualCsmCascades > 0
        ? 0.35f : DefaultDirectional->ShadowSharpen;
    for (UDirectionalLightComponent* Light : {TerrainSun.Get(), TerrainMoon.Get()})
    {
        Light->SetCastRaytracedShadows(ShadowMethod);
        // The streamed terrain has no distance-field representation. Fade the CSM itself at its far edge.
        Light->SetUseRayTracedDistanceFieldShadows(HighVisualCsmCascades <= 0 && DefaultDirectional->bUseRayTracedDistanceFieldShadows);
        Light->SetShadowDistanceFadeoutFraction(HighVisualCsmDistance > 0 ? 0.25f :
            DefaultDirectional->ShadowDistanceFadeoutFraction);
        Light->SetDynamicShadowCascades(EffectiveCsmCascades);
        Light->SetDynamicShadowDistanceMovableLight(HighVisualCsmDistance > 0 ? HighVisualCsmDistance * BridgeWire::BlockSize :
            DefaultDirectional->DynamicShadowDistanceMovableLight);
        Light->SetCascadeDistributionExponent(TargetDistributionExponent);
        Light->SetCascadeTransitionFraction(TargetTransitionFraction);
        if (!FMath::IsNearlyEqual(Light->ShadowSharpen, TargetShadowSharpen))
        {
            Light->ShadowSharpen = TargetShadowSharpen;
            Light->MarkRenderStateDirty();
        }
    }

    const float CloudSamples = BridgeQuality::CloudSamples();
    const bool bCloudShadows = BridgeQuality::CloudShadowsEnabled(Tier) && CloudSamples > 0.0f;
    const float CloudShadowMapResolutionScale = Tier >= 4 ? 2.0f : 1.0f;
    for (UDirectionalLightComponent* Light : {TerrainSun.Get(), TerrainMoon.Get()})
    {
        if (Light->bCastCloudShadows != bCloudShadows ||
            Light->CloudShadowMapResolutionScale != CloudShadowMapResolutionScale)
        {
            Light->bCastCloudShadows = bCloudShadows;
            Light->CloudShadowMapResolutionScale = CloudShadowMapResolutionScale;
            Light->MarkRenderStateDirty();
        }
    }
    const bool bSkyAO = bCloudShadows && Tier >= 2;
    TerrainSkyLight->bCloudAmbientOcclusion = bSkyAO;
    TerrainSkyLight->CubemapResolution = Tier >= 4 ? 512 : (Tier >= 2 ? 256 : 128);
    TerrainSkyLight->MarkRenderStateDirty();
    SetOptionalCVarInt(TEXT("r.VolumetricCloud.SkyAO"), bSkyAO ? 1 : 0);
    const float QuantizedSunStep = (BridgeQuality::IsRasterHighPreset() || Tier >= 3) ? 0.125f : 0.25f;
    SetOptionalCVarFloat(TEXT("mcue.Shadows.LightAngleStep"), BridgeQuality::SunShadowSmooth(Tier) ? 0.0f : QuantizedSunStep);
    SetOptionalCVarInt(TEXT("r.VolumetricCloud.ShadowMap"), bCloudShadows ? 1 : 0);
    SetOptionalCVarInt(TEXT("r.SkyLight.RealTimeReflectionCapture.TimeSlice"), 1);

    NearLighting.RequestReselection();
    if (!Environment)
    {
        UpdateTerrainLightingParameters();
    }
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("Bridge lighting: tier=%d voxelGi=%d lumenGi=%d hardGi=%d lumenRefl=%d hardRefl=%d frontRefl=%d MegaLights=%d CsmCascades=%d CsmDistanceBlocks=%.1f CsmExp=%.2f cloudSamples=%.2f expMode=%d expBias=%.1f localExp=%d."),
        Tier, bVoxelGi, bLumenGi, BridgeQuality::HardwareGiEnabled(), bLumenReflections, BridgeQuality::HardwareReflectionsEnabled(),
        int32(Post.LumenFrontLayerTranslucencyReflections), BridgeQuality::MegaLights(),
        TerrainSun->DynamicShadowCascades, TerrainSun->DynamicShadowDistanceMovableLight / BridgeWire::BlockSize,
        TerrainSun->CascadeDistributionExponent, CloudSamples,
        BridgeQuality::ExposureMode(), BridgeQuality::ExposureBias(), BridgeQuality::LocalExposureStrength());
}

bool ABridgeViewer::ApplyEnvironmentState(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    const bool bProfile = Size == EnvironmentStateExtendedBytes + 8 &&
        (DynamicCapabilities & BridgeShm::CapFluidAppearance) != 0;
    if (bProfile) Size -= 8;
    if (Size != EnvironmentStateBytes && Size != EnvironmentStateExtendedBytes)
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
    uint8 RawNetherBiome = 0;
    uint16 NetherReserved = 0;
    if (Size == EnvironmentStateExtendedBytes)
    {
        RawNetherBiome = Reader.Byte();
        Next.NetherFlags = Reader.Byte();
        NetherReserved = Reader.U16();
        Next.FireResistance = Reader.Float();
    }

    if (bProfile)
    {
        if (Next.Medium != ECameraMedium::Underwater && Next.Medium != ECameraMedium::InLava) return false;
        const uint32 Transmission = Reader.U32();
        if ((Transmission >> 24) != 1) return false;
        Next.bFluidAppearance = true;
        Next.FluidTransmission = FVector3f((Transmission >> 16) & 255, (Transmission >> 8) & 255, Transmission & 255) / 255.0f;
        Next.FluidSettings = Reader.U16();
        if (Reader.U16() != 0) return false;
    }

    const auto IsUnit = [](float Value) { return FMath::IsFinite(Value) && Value >= 0.0f && Value <= 1.0f; };
    const bool bValidHeldLight = Next.HeldLightLevel == 0 ? Next.HeldLightSide == 0 && Next.HeldLightKelvin == 0 :
        Next.HeldLightLevel <= 15 && Next.HeldLightSide >= 1 && Next.HeldLightSide <= 2 &&
        Next.HeldLightKelvin >= 1700 && Next.HeldLightKelvin <= 12000;
    const bool bValidNetherExt = RawNetherBiome <= uint8(ENetherBiome::BasaltDeltas) &&
        NetherReserved == 0 && IsUnit(Next.FireResistance);
    if (Next.Dimension > EDimension::Other || Next.Medium > ECameraMedium::PowderSnow || Next.MoonPhase > 7 ||
        (SkyRgb >> 24) != 0 || !(Next.SunAngle >= 0.0f && Next.SunAngle <= 2.0f * UE_PI) ||
        !IsUnit(Next.GlobalRain) || !IsUnit(Next.Thunder) || !IsUnit(Next.LocalRain) ||
        !IsUnit(Next.LocalSnow) || !IsUnit(Next.SkyFlash) ||
        !IsUnit(Next.FogRgb.X) || !IsUnit(Next.FogRgb.Y) || !IsUnit(Next.FogRgb.Z) ||
        !FMath::IsFinite(Next.GameTimeSec) || Next.GameTimeSec < 0.0f ||
        !IsUnit(Next.NightVision) || !IsUnit(Next.Blindness) || !IsUnit(Next.Darkness) || !IsUnit(Next.BossFog) ||
        !bValidHeldLight || !bValidNetherExt)
    {
        return false;
    }
    Next.NetherBiome = static_cast<ENetherBiome>(RawNetherBiome);
    SceneState.ReceiveEnvironment(Next, [this] { return Height != 0; },
        [this](const BridgeWire::FEnvironmentState& State) { PresentEnvironment(State); });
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
    if (Scene != SceneState.Serial() || Height == 0)
    {
        return true;
    }
    if (ChunkX < -MaxChunkCoordinate || ChunkX > MaxChunkCoordinate ||
        ChunkZ < -MaxChunkCoordinate || ChunkZ > MaxChunkCoordinate)
    {
        return false;
    }
    const FIntPoint Chunk(ChunkX, ChunkZ);
    const TConstArrayView<uint16> Cells = PrecipitationColumns.ReplaceChunk(Chunk, Height,
        [&Reader]() { return Reader.U16(); });
    Wetness.ReplaceChunk(Chunk, Cells);
    PrecipGrid.MarkDirty();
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
    if (Scene != SceneState.Serial() || Height == 0)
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
        if (!FBridgeWeatherWriter::RecordLightning(*Weather, *this, Scene, EntityId, Seed, PositionMC, Remaining))
        {
            return true;
        }
        FMinecraftLightningEvent Event;
        if (FBridgeUdwWeather::IsRequested() && Weather->GetLastLightningEvent(Event))
        {
            WeatherPresentation.QueueUdwLightning(Event);
        }
    }
    if (WeatherPresentation.AddOrRefreshStrike(EntityId, PositionMC, Seed, Remaining))
        WeatherSim.Climate.ApplyLightningFlash();
    return true;
}

void ABridgeViewer::PresentEnvironment(const BridgeWire::FEnvironmentState& State)
{
    const bool bWeatherAllowed = BridgeScene::AllowsWeather(State);
    const bool bClimateChanged = Environment && (Environment->Dimension != State.Dimension ||
        BridgeScene::AllowsWeather(*Environment) != bWeatherAllowed);
    if (bClimateChanged)
    {
        Wetness.ResetMoisture();
        Wetness.InvalidateTerrainWetHistory();
        Wetness.ResetTerrainPuddleFootsteps();
        bPlayerGroundedForFootsteps = false;
    }
    const bool bFirstForScene = !WeatherSim.Climate.IsInitialized() || !Environment || Environment->Scene != State.Scene || bClimateChanged;
    Environment = State;
    if (bFirstForScene)
    {
        AtmosphereBus = FBridgeAtmosphereBus();
        WeatherEffects.Reset();
        AppliedQualityRevision = MAX_uint32;
        const auto Initial = WeatherTarget(State, bWeatherAllowed);
        WeatherSim.Climate.Initialize({Initial.GlobalRain, Initial.Thunder,
            Initial.Rain, Initial.Snow, State.SkyFlash, State.GameTimeSec}, bWeatherAllowed);
        LastCloudRoute = INDEX_NONE;
    }
    else
    {
        WeatherSim.Climate.ObserveSkyFlash(State.SkyFlash);
    }
}

bool ABridgeViewer::IsEnvironmentClockPaused(uint32 Scene) const
{
    return Height != 0 && Scene == SceneState.Serial() && bHasMcState && McState.WorldSerial == Scene &&
        (McState.Flags & BridgeShm::FlagIsPaused) != 0;
}

void ABridgeViewer::TickEnvironmentEffects(float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftEnvironment);
    const auto& Controls = BridgeRegionalWeather::ReadControls();
    const bool bInspectCloud = Controls.Cloud > BridgeRegionalWeather::ECloud::Auto;
    const bool bRequestUds = FBridgeUdsCloud::IsRequested() && !bInspectCloud;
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
    // Keep the weather phase at wall-clock speed during slow frames. Only
    // interpolation and particles need the tighter 100 ms simulation limit.
    WeatherSim.Climate.AdvanceClock(FMath::Clamp(DeltaSeconds, 0.f, 1.f), bPaused, State.GameTimeSec);
    if (ShotCapture && ShotCapture->HasClockOverride())
    {
        WeatherSim.Climate.OverrideClock(ShotCapture->GetClock());
    }
    const bool bWeatherAllowed = BridgeScene::AllowsWeather(State);
    const auto WeatherInput = WeatherTarget(State, bWeatherAllowed);
    Wetness.SetSurfaceRain(WeatherInput.Surface);
    const bool bOverworld = State.Dimension == BridgeWire::EDimension::Overworld;
    const bool bNether = State.Dimension == BridgeWire::EDimension::Nether;
    const bool bNetherModern = bNether && FBridgeNetherAtmosphere::IsEnabled();
    const bool bEnd = State.Dimension == BridgeWire::EDimension::End;
    const bool bPowderSnow = State.Medium == BridgeWire::ECameraMedium::PowderSnow;
    const bool bBaseAir = State.Medium == BridgeWire::ECameraMedium::Other || bPowderSnow;
    TOptional<FRoofSample> Roof;
    if (Dt > 0.0f && CameraPose.Frames() > 0)
    {
        ExposureSim.ObserveDimension(State.Dimension);
        Roof = (bOverworld || bEnd) && bBaseAir ? SampleRoofCoverage() : TOptional<FRoofSample>();
        if (Roof && bOverworld)
        {
            ExposureSim.ObserveRoof(Roof->Cover);
        }
    }
    const float OutdoorLighting = UpdateCaveOutdoorLighting(Dt, bOverworld && bBaseAir, Roof);
    UpdateCaveHitLighting(OutdoorLighting, bEnd, bNether, Roof);
    if (bNetherModern)
    {
        if (!NetherAtmosphere)
        {
            NetherAtmosphere = MakeUnique<FBridgeNetherAtmosphere>(this);
        }
        NetherAtmosphere->UpdateState(State, CameraPose.Position(), Dt);
    }
    else if (NetherAtmosphere && NetherAtmosphere->IsActive())
    {
        NetherAtmosphere->Deactivate(TerrainFog);
    }
    const bool bWater = State.Medium == BridgeWire::ECameraMedium::Underwater;
    const bool bP2 = WaterOptics && FBridgeWaterOptics::IsEnabled();
    const bool bAir = bBaseAir || (bP2 && bWater);
    const bool bHardware = BridgeQuality::HardwareLighting();
    const bool bLumenGi = BridgeQuality::LumenGiEnabled();
    const int32 Tier = BridgeQuality::PresetTier();
    const FVector CameraLocation = Camera ? Camera->GetActorLocation() : FVector::ZeroVector;
    const double PlayerY = CameraPose.Position().Y;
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
    if (bOverworld && bVolumeQuality && CameraPose.Frames() > 0) RequestCloudVolumes(false);
    const bool bCanUseUds = bOverworld && bRequestUds && bVolumeFixture && bVolumeQuality && Tier > 0 && CameraPose.Frames() > 0;
    if (bCanUseUds && !UdsCloud)
    {
        UdsCloud = MakeUnique<FBridgeUdsCloud>(*this);
    }
    const bool bUseUds = bCanUseUds && UdsCloud && UdsCloud->IsReady(Tier);
    ApplyOzone(*TerrainAtmosphere);
    const bool Physical = CVarCloudScaleMode.GetValueOnGameThread() != 0 && bHasRegionalCloud &&
        Controls.Cloud != BridgeRegionalWeather::ECloud::Legacy && !bUseUds && !bStockPreview && CloudFixture == 0;
    const double OrbitY = BridgeRegionalWeather::OrbitInputY(PlayerY, Physical);
    const FSpaceEnvironmentFrame Space = bDimensionAllowsOrbit && bOverworld && Camera && (SpaceSkyDomeMaterial || SpaceCirrusSkyMaterial)
        ? EvaluateOverworldSpace(OrbitY, bUseUds && Tier >= 2 && BridgeQuality::CloudLayers() >= 2) : FSpaceEnvironmentFrame{};
    const bool bSpaceSky = Space.OffsetKm > 0.0 || Space.Factor > 0.0f;
    // Deep-cave exposure is about ten stops below daylight. A linear fade still leaves a bright sky there.
    constexpr float ClosedCaveSkyThreshold = 0.02f;
    const bool bCaveSkyFade = bOverworld && bBaseAir && !bSpaceSky;
    const float SkyRadiance = bCaveSkyFade
        ? FMath::Square(FMath::SmoothStep(ClosedCaveSkyThreshold, 1.0f, OutdoorLighting)) : 1.0f;
    // Single Layer Water and dynamic meshes lack the terrain's per-pixel Minecraft
    // skylight mask. Block direct light at its source when the cave sky closes.
    // The first nonzero sky band is already above this fade, even under a deep roof.
    const float DirectSkyWeight = bCaveSkyFade
        ? FMath::SmoothStep(ClosedCaveSkyThreshold, 0.10f, OutdoorLighting) : 1.0f;
    const float OutdoorScattering = OutdoorLighting * DirectSkyWeight;
    ExposureSim.SetCaveSkyRadiance(SkyRadiance);
    const bool bShowOverworldSky = bOverworld && SkyRadiance > 0.0f;
    const float CloudFade = Space.CloudFade * SkyRadiance;
    SetNearTerrainHiddenForSpace(Space.bHideNearTerrain);

    // Minecraft ground is flat. Keeping the tangent point at spawn would put the player
    // above the spherical cloud shell after long horizontal travel. Snap in world cm on
    // the ground (under 5 cm of curvature error), then follow the orbital camera exactly.
    const FVector Ground = RootComponent->GetComponentTransform().TransformPosition(GroundAtmosphereLocation);
    const FVector Anchor = Space.OffsetKm > 0.0 ? CameraLocation : CameraLocation.GridSnap(102400.0);
    const FVector PlanetTop(Anchor.X, Anchor.Y, Ground.Z - Space.OffsetKm * SpaceCmPerKm);
    if (TerrainAtmosphere->GetComponentLocation() != PlanetTop)
        TerrainAtmosphere->SetWorldLocation(PlanetTop);
    if (bOverworld && (TerrainSkyLight->GetComponentLocation() - Anchor).SizeSquared2D() > FMath::Square(51200.))
        TerrainSkyLight->SetWorldLocation(FVector(Anchor.X, Anchor.Y, Ground.Z + 22400.));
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
    const float AtmosphereHeightFog = Space.FogFade * OutdoorScattering;
    if (TerrainAtmosphere->HeightFogContribution != AtmosphereHeightFog)
        TerrainAtmosphere->SetHeightFogContribution(AtmosphereHeightFog);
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
        FVector Scroll = CameraLocation / (RadiusKm * SpaceCmPerKm);
        if (ShotCapture && ShotCapture->IsActive())
        {
            Scroll.X += ShotCapture->GetEarthScrollX();
            Scroll.Y += ShotCapture->GetEarthScrollY();
        }
        const FLinearColor Optics(
            FMath::Clamp(CVarSpaceSunCoronaIntensity.GetValueOnGameThread(), 0.0f, 8.0f),
            FMath::Clamp(CVarSpaceSunCoronaScale.GetValueOnGameThread(), 0.1f, 4.0f),
            FMath::Clamp(CVarSpaceMoonLuminance.GetValueOnGameThread(), 0.0f, 16.0f),
            FMath::Clamp(CVarSpaceMoonAngularScale.GetValueOnGameThread(), 0.1f, 8.0f));
        for (UMaterialInstanceDynamic* Sky : {ActiveDome, ActiveCirrus})
        {
            if (!Sky)
                continue;
            Sky->SetVectorParameterValue(TEXT("PlanetCenterRelKm"),
                FLinearColor(EyeToCenterKm.X, EyeToCenterKm.Y, EyeToCenterKm.Z, RadiusKm));
            Sky->SetVectorParameterValue(TEXT("PlanetScrollRad"), FLinearColor(Scroll.X, Scroll.Y, 0.0f, 0.0f));
            Sky->SetScalarParameterValue(TEXT("SpaceCloudFade"), Space.CloudFade);
            Sky->SetVectorParameterValue(TEXT("SpaceOptics"), Optics);
        }
    }

    // Smooth global overcast/thunder & local biome rain/snow transitions (no abrupt pop across desert/snow borders!).
    WeatherSim.Climate.AdvanceClimate({WeatherInput.GlobalRain, WeatherInput.Thunder,
        WeatherInput.Rain, WeatherInput.Snow, State.SkyFlash, State.GameTimeSec}, bWeatherAllowed, AnimationDt);

    if (bEnd && !FBridgeEndSky::IsFlashEnabled())
    {
        WeatherSim.Climate.SuppressSkyFlash();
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
    if (bOverworld && ShotCapture && ShotCapture->HasSunOverride())
    {
        TowardSun = ShotCapture->GetSunDirection();
        bGameSun = false;
    }
    const double Altitude = TowardSun.Z;
    const FVector TowardMoon = -TowardSun;
    WeatherSim.SunDirection = FVector3f(TowardSun.GetSafeNormal());
    WeatherSim.MoonDirection = FVector3f(TowardMoon.GetSafeNormal());

    const float Overcast = WeatherSim.Climate.Overcast();
    const float Thunder = WeatherSim.Climate.Thunder();
    BridgeSessionPerf::Climate(Overcast, Thunder);
    const float Storm = FMath::Max(Overcast, Thunder);
    const int32 CloudLayers = BridgeQuality::CloudLayers();
    const int32 RegionalLod = FMath::Clamp(CVarRegionalCloudLod.GetValueOnGameThread(), 0, 2);
    const FVector CameraMC = CameraPose.Position();
    const double WeatherClock = WeatherSim.Climate.Clock();
    const double Scale = Physical ? 1. : .125;
    const bool bCycloneAllowed = bWeatherAllowed && bOverworld && !bUseUds && bVolumeQuality &&
        !bStockPreview && !CloudFixture && bHasRegionalCloud && Controls.Cloud == BridgeRegionalWeather::ECloud::Auto &&
        CloudFade > 0.f;
    // Live events require rain and thunder. The deterministic fixture is
    // separate from that lottery, and still respects disabled dimensions.
    const bool bCyclone = Cyclone.Update({RegionalWorldSeed ^ uint64(Controls.Seed), CameraMC.X / Scale,
        -CameraMC.Z / Scale, WeatherClock, bCycloneAllowed,
        WeatherInput.GlobalRain > .66f && WeatherInput.Thunder > .52f}, [this, CameraMC]
    {
        int32 Open = 0, Known = 0;
        for (int32 J = -2; J <= 2; ++J)
        for (int32 I = -2; I <= 2; ++I)
        {
            int32 Y = 0;
            EMinecraftPrecipitation Type = EMinecraftPrecipitation::Unknown;
            bool Water = false;
            if (!ReadWeatherSurface(FIntPoint(FMath::FloorToInt(CameraMC.X) + I * 28,
                FMath::FloorToInt(CameraMC.Z) + J * 28), Y, Type, Water)) continue;
            ++Known;
            Open += Water && Type == EMinecraftPrecipitation::Rain && FMath::Abs(Y - 63) < 6;
        }
        return Known >= 16 && Open * 3 >= Known * 2;
    });
    auto Plan = BridgeRegionalWeather::Resolve(Controls.Cloud, CloudLayers, bVolumeQuality,
        Overcast, Thunder, Physical, bCyclone);
    const bool bRegional = Plan.bRegional && bOverworld && !bUseUds && !bStockPreview &&
        CloudFixture == 0 && bHasRegionalCloud;
    const bool bRegionalVolume = bRegional && Plan.bVolume;
    const auto CloudRendering = BridgeQuality::CloudRendering(CVarCloudLight.GetValueOnGameThread(), Physical);
    const bool bCachedLight = bRegionalVolume && !bCyclone && ShadowMapCloudMaterial && !bSpaceSky && CloudFade >= 1.f &&
        BridgeQuality::CloudShadowsEnabled(Tier) && CloudRendering.bCachedLighting;
    auto& Geometry = Plan.Geometry;
    if (bRegionalVolume && !bInspectCloud)
        Geometry.HeightKm = RegionalEnvelope.Advance(Geometry.HeightKm, AnimationDt, Physical, bCyclone);
    else
        RegionalEnvelope = {};
    const float EyeKm = bOverworld ? float((CameraLocation.Z - TerrainAtmosphere->GetComponentLocation().Z) / SpaceCmPerKm) : 0.f;
    const double WeatherDay = BridgeRegionalWeather::Phase(WeatherClock);
    const auto CloudFlow = BridgeRegionalWeather::Wind(WeatherDay, CVarCloudWindMps.GetValueOnGameThread(), Physical);
    const float TowerGap = bRegionalVolume ? BridgeRegionalWeather::TowerGapKm(Plan, EyeKm, Controls.Seed,
        CameraMC.X, CameraMC.Z, WeatherDay, CloudFlow) : BridgeRegionalWeather::VerticalOnlyKm;
    const float OutsideMetres = BridgeRegionalWeather::OutsideMetres(Controls.Cloud, Plan, EyeKm,
        CVarCloudCoverage.GetValueOnGameThread(), CloudLayers >= 2 ? CVarMidCloudAmount.GetValueOnGameThread() : 0.f,
        TowerGap);
    if (bRegionalVolume && !bCyclone)
    {
        const float Requested = CVarCloudNearRange.GetValueOnGameThread();
        const float NearRange = Requested > 0.f ? FMath::Clamp(Requested, 8.f, 50.f) :
            (CloudRendering.bShortNearTrace ? 14.f : BridgeRegionalWeather::ProfileTraceKm);
        Geometry.TraceKm = BridgeRegionalWeather::TraceRange(Geometry, OutsideMetres, NearRange,
            TerrainClouds->TracingMaxDistance, EyeKm);
    }
    const bool bUpdateClimate = bOverworld || bWeatherAllowed;
    auto* Weather = bUpdateClimate ? GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>() : nullptr;
    if (bUpdateClimate)
    {
        auto& Bus = AtmosphereBus;
        Bus.CameraLocation = CameraLocation;
        Bus.bHasOverworldSky = bOverworld;
        Bus.HeightKm = EyeKm;
        Bus.MainCloud = Geometry;
        Bus.CloudOutsideMetres = OutsideMetres;
        Bus.CloudOriginKm = FVector2D(RootComponent->GetComponentLocation()) / SpaceCmPerKm;
        Bus.OutdoorScattering = OutdoorScattering;
        Bus.SkyRadiance = SkyRadiance;
        Bus.bOpenAir = State.Medium == BridgeWire::ECameraMedium::Other && !bWater;
        Bus.WeatherFade = BridgeScene::WeatherFade(bWeatherAllowed, Bus.bOpenAir, bOverworld,
            OutdoorScattering, Space.FogFade, Bus.HeightKm);
        Bus.SunDirection = WeatherSim.SunDirection;
        Bus.MoonDirection = WeatherSim.MoonDirection;
        Bus.MoonPhase = float(State.MoonPhase);
        Bus.SkyFlash = WeatherSim.Climate.SkyFlash();
        Bus.EnvBaseEV = WeatherSim.EnvBaseEV;
        Bus.Clock = WeatherClock;
        Bus.CloudWind = CloudFlow;
        Bus.Overcast = Overcast;
        Bus.Thunder = Thunder;
        Bus.Rain = WeatherSim.Climate.LocalRain();
        Bus.Snow = WeatherSim.Climate.LocalSnow();
        UMaterialInstanceDynamic* CycloneCloud = CloudFade < 1.f && SpaceRealtimeCloudMaterial ?
            SpaceRealtimeCloudMaterial.Get() : RealtimeCloudMaterial.Get();
        Cyclone.Apply(Bus, bCyclone ? CycloneCloud : nullptr, Geometry.Scale());
        const TOptional<FVector> Strike = WeatherPresentation.LatestPendingLocation();
        const float DeckHeight = bRegionalVolume ? Geometry.Profile(Bus.HeightKm) : Bus.HeightKm;
        Bus.CloudDeckView = FMath::SmoothStep(0.8f, 1.65f, DeckHeight) *
            (1.0f - FMath::SmoothStep(4.25f, 6.0f, DeckHeight)) *
            (1.0f - FMath::SmoothStep(0.15f, 0.25f, Space.Factor));
        const bool bFabWeather = UdwWeather && UdwWeather->IsFab();
        Bus.Advance(AnimationDt, Weather, WeatherSim.Climate.WindStrength(), Strike, bOverworld && bFabWeather,
            Tier >= 2 && CloudLayers >= 2, bRegionalVolume ? Plan.TopKm : 0.f);
        FMinecraftLightningEvent LatestStrike;
        if (bFabWeather && !Bus.bSheetLightning && WeatherPresentation.HasLightning() && Weather &&
            Weather->GetLastLightningEvent(LatestStrike))
        {
            if (const TOptional<float> AgeSample = WeatherPresentation.PresentedStrikeAge(LatestStrike.EntityId, LatestStrike.Seed))
            {
                // Keep the cloud and rain lit during the visible Fab return stroke.
                const float Age = *AgeSample;
                const float ReturnStroke = FMath::SmoothStep(0.10f, 0.18f, Age) *
                    (1.0f - FMath::SmoothStep(0.235f, 0.29f, Age)) * Bus.WeatherFade;
                Bus.LightningIntensity = FMath::Max(Bus.LightningIntensity, ReturnStroke);
                Bus.SkyFlash = FMath::Max(Bus.SkyFlash, Bus.LightningIntensity);
            }
        }
    }
    const bool bAllowLocalClouds = bRegionalVolume && Physical && !bInspectCloud && bWeatherAllowed &&
        AtmosphereBus.bOpenAir && CloudFade > 0.f && Space.FogFade > 0.f;
    const int32 LocalVolumeCount = LocalClouds.Update(*this, AtmosphereBus, CameraPose.Position(),
        RegionalWorldSeed ^ uint64(Controls.Seed), bAllowLocalClouds, AnimationDt, Tier, Cyclone,
        [this](int32 X, int32 Z)
        {
            int32 SurfaceY = 0;
            EMinecraftPrecipitation Type = EMinecraftPrecipitation::Unknown;
            bool bWaterSurface = false;
            if (!ReadWeatherSurface(FIntPoint(X, Z), SurfaceY, Type, bWaterSurface))
                return BridgeLocalCloud::FSurface{};
            const auto Moisture = SampleTerrainMoisture(FVector(X, SurfaceY, Z));
            return BridgeLocalCloud::FSurface{float(SurfaceY), float(bWaterSurface), Moisture.Wetness,
                FMath::Max(float(Type == EMinecraftPrecipitation::Snow), Moisture.SnowCover), true};
        });
    BridgeQuality::SetRegionalCloudVolume(bRegionalVolume, OutsideMetres,
        bRegionalVolume ? BridgeQuality::FCloudVolume{Physical, Geometry.BottomKm(), Geometry.HeightKm,
            Geometry.TraceKm, LocalVolumeCount, Cyclone.Stage(), bCachedLight} : BridgeQuality::FCloudVolume{});
#if CSV_PROFILER
    // Distinguish a dry cloud tile from an occluded sky or submerged camera.
    // All values belong to the same environment frame as the volume update.
    if (FCsvProfiler::IsCapturing())
    {
        CSV_CUSTOM_STAT(McWeather, Underwater, int32(bWater), ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McWeather, OutdoorScattering, OutdoorScattering, ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McWeather, SkyFade, CloudFade, ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McWeather, LocalAllowed, int32(bAllowLocalClouds), ECsvCustomStatOp::Set);
    }
#endif
    if (!bOverworld && UdsCloud)
    {
        UdsCloud.Reset();
    }
    // Reserve the strongest cold lighting response for thunder cells so ordinary rain
    // keeps its diffuse daylight on sheltered vertical surfaces.
    const float LiquidStorm = bOverworld ? AtmosphereBus.LiquidWeather * FMath::SmoothStep(0.06f, 0.74f, Thunder) : 0.0f;
    if (bSpaceSky)
    {
        const float PlanetSurface = bUseUds ? FMath::Max(Space.Factor, 1.0f - Space.FabCloudFade) : Space.Factor;
        const FLinearColor SpaceParams(Space.Factor, Space.NightUnlock, Space.OffsetKm, PlanetSurface);
        for (UMaterialInstanceDynamic* Sky : {ActiveDome, ActiveCirrus})
        {
            if (Sky)
            {
                Sky->SetVectorParameterValue(TEXT("SpaceParams"), SpaceParams);
            }
        }
    }
    const bool bForcedWeather = !RealtimeCloudMaterial || CloudLayers == 2 ||
        !FMath::IsNearlyEqual(CVarCloudCoverage.GetValueOnGameThread(), 0.5f);
    const bool bUseWeatherClouds = !bRegional && CloudMaterial && (Storm >= 0.12f || bForcedWeather);
    const bool bUseRealtimeVolume = RealtimeCloudMaterial && !bUseWeatherClouds && !bStockPreview;
    UMaterialInstanceDynamic* SelectedVolume = StockCloudMaterial;
    if (bUseRealtimeVolume)
    {
        SelectedVolume = bCachedLight ? ShadowMapCloudMaterial.Get() : RealtimeCloudMaterial.Get();
    }
    else if (CloudMaterial && !bStockPreview)
    {
        SelectedVolume = CloudMaterial;
    }
    const bool bVolumeAvailable = bOverworld && SelectedVolume && (bRegional ? Plan.bVolume : bVolumeQuality);
    bool bShowVolClouds = !bUseUds && bVolumeAvailable && CloudFade > 0.0f && bVolumeFixture;
    const bool bWeatherVolume = SelectedVolume && SelectedVolume == CloudMaterial.Get();
    const bool bStockVolume = SelectedVolume == StockCloudMaterial.Get();
    if (bShowVolClouds && CloudFade < 1.0f)
    {
        UMaterialInstanceDynamic* FadingVolume = bUseRealtimeVolume ? SpaceRealtimeCloudMaterial.Get() :
            (bWeatherVolume ? SpaceWeatherCloudMaterial.Get() : SpaceStockCloudMaterial.Get());
        if (FadingVolume)
        {
            SelectedVolume = FadingVolume;
            FadingVolume->SetScalarParameterValue(TEXT("SpaceCloudFade"), CloudFade);
        }
        else if (SkyRadiance < 1.0f)
        {
            // A volume without the fade permutation would show at full brightness through missing terrain.
            bShowVolClouds = false;
        }
    }
    const bool bCloudPending = (bShowVolClouds && !CloudShaderReady(SelectedVolume)) ||
        (bVolumeQuality && bRegionalVolume && !SelectedVolume);
    if (bCloudPending) bShowVolClouds = false;
    const float WeatherMix = bWeatherVolume && !bForcedWeather ? FMath::SmoothStep(0.12f, 0.24f, Storm) : 1.0f;
    const float LayerHeightKm = bRegional ? Geometry.HeightKm : bUseRealtimeVolume ? RealtimeCloudLayerHeightKm :
        (bWeatherVolume ? FMath::Lerp(RealtimeCloudLayerHeightKm, WeatherCloudLayerHeightKm, WeatherMix) : StockCloudLayerHeightKm);
    const float LayerBottomKm = bRegionalVolume ? Geometry.BottomKm() : 1.60f;
    const float TraceScale = bRegionalVolume ? Geometry.Scale() : 1.f;
    const float TraceKm = bStockVolume ? StockCloudTraceDistanceKm :
        (bRegionalVolume ? Geometry.TraceKm : VolumeCloudTraceDistanceKm);
    // Legacy and regional modes can share the same MID. Reset bounds and
    // trace distances even when changing mode without a material swap.
    const bool bNewVolume = TerrainClouds->GetMaterial() != SelectedVolume ||
        !FMath::IsNearlyEqual(TerrainClouds->LayerBottomAltitude, LayerBottomKm, 0.0001f);
    const float StartMaxKm = bCyclone ? Geometry.TraceKm : FMath::Max(85.f, TraceKm);
    if (bShowVolClouds && (bNewVolume || !FMath::IsNearlyEqual(TerrainClouds->TracingMaxDistance, TraceKm) ||
        !FMath::IsNearlyEqual(TerrainClouds->TracingStartMaxDistance, StartMaxKm)))
    {
        if (bNewVolume)
        {
            TerrainClouds->SetLayerBottomAltitude(LayerBottomKm);
            TerrainClouds->TracingMaxDistanceMode = bStockVolume
                ? EVolumetricCloudTracingMaxDistanceMode::DistanceFromCloudLayerEntryPoint
                : EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
            TerrainClouds->SetShadowTracingDistance(6.0f * TraceScale);
            TerrainClouds->SetMaterial(SelectedVolume);
            TerrainSun->MarkRenderStateDirty();
        }
        TerrainClouds->SetTracingMaxDistance(TraceKm);
        TerrainClouds->SetTracingStartMaxDistance(StartMaxKm);
        if (bUseRealtimeVolume)
            SelectedVolume->SetScalarParameterValue(TEXT("CloudTraceDistanceKm"), TraceKm);
        UE_CLOG(bNewVolume || bCyclone, LogMinecraftBridgeEnvironment, Display,
            TEXT("BridgeCloudVolume material=%s heightKm=%.2f traceMaxKm=%.1f traceMode=%s startMaxKm=%.1f ")
            TEXT("viewScale=%.2f shadowViewScale=%.2f shadowTraceKm=%.2f stopTransmittance=%.3f bottomKm=%.3f"),
            *GetPathNameSafe(SelectedVolume->GetMaterial()), LayerHeightKm, TerrainClouds->TracingMaxDistance,
            bStockVolume ? TEXT("LayerEntry") : TEXT("Camera"), TerrainClouds->TracingStartMaxDistance,
            TerrainClouds->ViewSampleCountScale, TerrainClouds->ShadowViewSampleCountScale,
            TerrainClouds->ShadowTracingDistance, TerrainClouds->StopTracingTransmittanceThreshold, LayerBottomKm);
    }
    if (bShowVolClouds)
    {
        if (!FMath::IsNearlyEqual(TerrainClouds->LayerHeight, LayerHeightKm, 0.005f))
            TerrainClouds->SetLayerHeight(LayerHeightKm);
        // A live Metal sky capture traces the entire sky even when the
        // camera faces the ground. Keep the main view and cloud shadows.
        const bool bCaptureVolume = !bUseRealtimeVolume || (bRegionalVolume && (!PLATFORM_MAC || ShotCapture));
        if (TerrainClouds->bVisibleInRealTimeSkyCaptures != bCaptureVolume)
            TerrainClouds->SetVisibleInRealTimeSkyCaptures(bCaptureVolume);
        if (bUseRealtimeVolume && bHasRegionalCloud)
        {
            BridgeEnvironmentMaterials::WriteRegionalCloud(*SelectedVolume, bRegionalVolume ? int32(Controls.Cloud) : -1,
                Controls.Seed, CVarCloudCoverage.GetValueOnGameThread(), CVarMidCloudAmount.GetValueOnGameThread(),
                CloudLayers, Tier, RegionalLod, AtmosphereBus,
                bCachedLight ? FMath::Clamp(CVarCloudBeerDetail.GetValueOnGameThread(), 0.f, 1.f) : 0.f);
        }
        if (bWeatherVolume)
        {
            SelectedVolume->SetScalarParameterValue(TEXT("WeatherVolumeMix"), WeatherMix);
            SelectedVolume->SetScalarParameterValue(TEXT("WeatherHeightFraction"), TerrainClouds->LayerHeight / WeatherCloudLayerHeightKm);
        }
    }

    if (!CloudShaderReady(ActiveDome)) ActiveDome = SkyDomeMaterial.Get();
    const bool bUseCirrusSky = CloudShaderReady(ActiveCirrus) && (!bStockPreview || !ActiveDome);
    UMaterialInstanceDynamic* ActiveSky = bUseCirrusSky ? ActiveCirrus : ActiveDome;
    const float NightWeight = bOverworld ? NightLightingWeight(float(Altitude)) : 0.0f;
    // Use the existing smoothed cave visibility for both radiance and metering. Never
    // add a light floor: closed caves must retain zero sky and zero sun bounce.
    const float DaylightFill = bOverworld && bLumenGi && State.Medium == BridgeWire::ECameraMedium::Other
        ? SkyRadiance * FMath::SmoothStep(0.06f, 0.40f, float(Altitude)) * (1.0f - Space.Factor)
        : 0.0f;
    bDrawCloudPlane = !bUseUds && CloudFade > 0.0f &&
        ((bCloudPending && !bInspectCloud && !CloudFixture) ||
         (bRegional ? Plan.bPlane : (CloudFixture == 5 || (CloudFixture == 0 && !bVolumeAvailable))));
    const bool bDrawIce = bUseCirrusSky && !bUseUds && bOverworld &&
        (bRegional ? Plan.bCirrus : ((CloudFixture == 0 && CloudLayers >= 3) || CloudFixture == 2 || CloudFixture == 4));
    const int32 Route = (int32(Controls.Cloud) + 1) | (int32(bRegional) << 4) | (int32(bShowVolClouds) << 5) |
        (int32(bDrawIce) << 6) | (int32(bDrawCloudPlane) << 7) | (Tier << 8) | (CloudLayers << 12) | (RegionalLod << 16) |
        (int32(Physical) << 20) | (int32(bCachedLight) << 21) | (int32(bCyclone) << 22);
    if (bOverworld && (LastCloudRoute != Route || LastCloudSeed != Controls.Seed))
    {
        // A CLI cloud type or seed switch replaces the density field. Keep
        // native history across budget, LOD, material lighting and wind changes.
        constexpr int32 ShapeMask = 0xf | (1 << 20) | (1 << 22);
        if (LastCloudRoute != INDEX_NONE && (((LastCloudRoute ^ Route) & ShapeMask) ||
            (bRegional && LastCloudSeed != Controls.Seed)))
            RequestCameraCut();
        LastCloudRoute = Route;
        LastCloudSeed = Controls.Seed;
        UE_LOG(LogMinecraftBridgeEnvironment, Display,
            TEXT("RegionalCloud active=%d mode=%d layers=%d tier=%d volume=%d ice=%d plane=%d shellKm=%.4f lod=%d seed=%d"),
            bRegional, int32(Controls.Cloud), CloudLayers, Tier, bShowVolClouds, bDrawIce, bDrawCloudPlane, LayerHeightKm, RegionalLod,
            Controls.Seed);
        UE_CLOG(bRegional && bInspectCloud && Controls.Cloud < BridgeRegionalWeather::ECloud::Cirrus && !bVolumeQuality,
            LogMinecraftBridgeEnvironment, Warning, TEXT("Volume disabled by quality settings. Select a volume-enabled preset to inspect this cloud."));
    }
    if (bUseCirrusSky)
    {
        const float Daylight = FMath::SmoothStep(0.035f, 0.075f, float(Altitude));
        const float Fair = 1.0f - FMath::SmoothStep(0.12f, 0.35f, Storm);
        // An isolated ice inspection bypasses the preset layer mask, but
        // still respects an explicit console or shot override (including 0).
        const bool bInspectMaskedIce = bRegional && Controls.Cloud == BridgeRegionalWeather::ECloud::Cirrus &&
            CloudLayers < 3 && (CVarCirrusAmount->GetFlags() & ECVF_SetByMask) == ECVF_SetByGameOverride;
        const float CirrusScale = bInspectMaskedIce ? 1.f :
            FMath::Clamp(CVarCirrusAmount.GetValueOnGameThread(), 0.0f, 4.0f);
        const bool bMixed = bRegional && Controls.Cloud == BridgeRegionalWeather::ECloud::Auto;
        const float IceStrength = bMixed ? FMath::Lerp(1.f, BridgeRegionalWeather::FairSky(Controls.Seed).IceGain, Fair)
            : (bRegional ? 1.0f : Fair);
        const float NightAmount = FMath::Clamp(CVarNightCirrusAmount.GetValueOnGameThread(), 0.0f, 2.0f);
        const float CurrentAmount = bDrawIce ? CirrusScale * IceStrength * FMath::Lerp(1.0f, NightAmount, NightWeight) * CloudFade : 0.0f;
        // Preserve the capture's clear-sky lighting branch when only its cirrus contribution is disabled.
        const bool bLegacyCirrusSky = bVolumeAvailable && !bStockPreview &&
            (!ActiveDome || (Altitude >= 0.035 && Storm <= 0.35f));
        const float LegacyAmount = bDrawIce ? CirrusScale * Daylight * IceStrength * CloudFade : 0.0f;
        if (Space.CloudFade > 0.0f)
        {
            const FVector GroundKm = TerrainAtmosphere->GetComponentLocation() / SpaceCmPerKm;
            ActiveCirrus->SetVectorParameterValue(TEXT("PlanetGroundOriginKm"),
                FLinearColor(GroundKm.X, GroundKm.Y, GroundKm.Z, 0.0f));
        }
        ActiveCirrus->SetScalarParameterValue(TEXT("CirrusSeed"), bRegional ? float(Controls.Seed) : 0.f);
        ActiveCirrus->SetScalarParameterValue(TEXT("CirrusHeightKm"), bRegional ? Geometry.IceKm() : 9.f);
        ActiveCirrus->SetVectorParameterValue(TEXT("CirrusStorm"), AtmosphereBus.CirrusStorm);
        ActiveCirrus->SetVectorParameterValue(TEXT("CirrusControls"),
            FLinearColor(CurrentAmount, LegacyAmount, Daylight * Fair * SkyRadiance,
                bLegacyCirrusSky && bShowOverworldSky ? 1.0f : 0.0f));
    }
    UMaterialInstanceDynamic* EndMaterial = nullptr;
    if (bEnd && Camera)
    {
        if (!EndSky)
            EndSky.Emplace(this);
        FVector FocusMC = CameraPose.Position();
        if (LocalPlayerView == BridgeWire::ELocalPlayerView::FirstPerson) FocusMC += PlayerEyeOffsetMC;
        else if (LocalPlayerView == BridgeWire::ELocalPlayerView::World) FocusMC = PlayerFeetMC;
        const int32 EffectiveViewDistance = ViewDistance > 0 ? ViewDistance : 12;
        const bool bSavedEnd = HasOfflineEndTerrain();
        if (bSavedEnd && EndShellLod) EndShellLod->Hide();
        const auto EndFrame = EndShellLod && CameraPose.Frames() > 0 && !bSavedEnd
            ? EndShellLod->Present(FocusMC, EffectiveViewDistance, Dt)
            : BridgeEndSkyContract::FShellFrame{BridgeEndSkyContract::ToWorldCm(FocusMC)};
        const double LiveRadiusCm = EffectiveViewDistance * 16.0 * BridgeWire::BlockSize;
        EndSky->Update(*Camera->GetCameraComponent(), WeatherSim.Climate.Clock(), AnimationDt, State.SkyFlash, EndFrame, LiveRadiusCm);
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
    // UE adds the native light disk separately from SkyLuminanceFactor when no dome covers the far plane.
    TerrainAtmosphere->SetVisibility(bShowOverworldSky);
    TerrainSkyDome->SetVisibility((bShowOverworldSky && ActiveSky != nullptr) || EndMaterial != nullptr);
    const float AtmoWeather = bOverworld ? AtmosphereBus.AtmoWeatherFade : 0.0f;
    const float AtmoOvercast = Overcast * AtmoWeather;
    const float AtmoThunder = Thunder * AtmoWeather;
    const float AtmoStorm = FMath::Max(AtmoOvercast, AtmoThunder);
    const float AtmoLiquidStorm = LiquidStorm * AtmoWeather;
    const float SolarDiskWeather = AtmoWeather * (1.0f - Space.NightUnlock);
    if (bOverworld)
    {
        // Keep the calibrated solar disk scale outdoors and suppress the native moon disk (SkyDome renders the moon).
        const float SolarDisk = FMath::Lerp(1.0f, WeatherSunDiskVisibility(Overcast, Thunder),
            AtmosphereBus.LiquidWeather * SolarDiskWeather);
        TerrainSun->SetAtmosphereSunDiskColorScale(FLinearColor(0.002f, 0.002f, 0.002f) * (SkyRadiance * SolarDisk));
        TerrainMoon->SetAtmosphereSunDiskColorScale(FLinearColor::Black);
    }
    if (Camera && (bOverworld || EndMaterial))
    {
        TerrainSkyDome->SetWorldLocation(CameraLocation);
    }
    const float FairCloudDeck = bOverworld ? AtmosphereBus.CloudDeckView * (1.0f - Storm) : 0.0f;
    const FLinearColor LowerSkyColor = bEnd ? EndSkyLowerColor :
        FMath::Lerp(OverworldSkyLowerColor, CloudDeckSkyLowerColor, FairCloudDeck);
    const bool bHemisphereChanged = TerrainSkyLight->bLowerHemisphereIsBlack != bEnd;
    TerrainSkyLight->bLowerHemisphereIsBlack = bEnd;
    if (!TerrainSkyLight->LowerHemisphereColor.Equals(LowerSkyColor, 0.0005f))
    {
        TerrainSkyLight->SetLowerHemisphereColor(LowerSkyColor);
    }
    if (bHemisphereChanged)
    {
        TerrainSkyLight->MarkRenderStateDirty();
    }
    if (bEnd)
    {
        float SkyLightBoost = 1.0f;
        if (EndSky && EndSky->GetSupernova().bActive)
        {
            const FBridgeEndSupernovaState& Sn = EndSky->GetSupernova();
            const float LightScale = FMath::Clamp(Sn.MasterIntensity, 0.0f, 2.5f);
            SkyLightBoost += LightScale * (0.30f * Sn.Ignition + 1.05f * Sn.PeakFlash +
                0.85f * Sn.ShellArrivalPulse + 0.35f * Sn.Afterglow);
        }
        TerrainSkyLight->SetIntensity(0.24f * SkyLightBoost);
    }
    // Real-time capture requires a visible sky provider, even at zero intensity.
    TerrainSkyLight->SetVisibility((bShowOverworldSky || (bEnd && EndMaterial)) && bLumenGi);
    EndKeyLight->SetVisibility(bEnd);
    const FColor CloudGroundAlbedo = FMath::Lerp(FLinearColor(OverworldCloudGroundAlbedo),
        FLinearColor(CloudDeckGroundAlbedo), FairCloudDeck).ToFColorSRGB();
    if (TerrainClouds->GroundAlbedo != CloudGroundAlbedo)
    {
        TerrainClouds->SetGroundAlbedo(CloudGroundAlbedo);
    }
    TerrainClouds->SetVisibility(bShowVolClouds);
    if (bUseUds)
    {
        const float ClearCoverage = FMath::Clamp(CVarCloudCoverage.GetValueOnGameThread(), 0.0f, 1.0f);
        const float Coverage = FMath::Lerp(ClearCoverage, FMath::Max(0.96f, ClearCoverage), Storm);
        UdsCloud->Update(Space.FabCloudFade * SkyRadiance, Coverage, Overcast, Thunder, State.SunAngle,
            FMath::Lerp(0.018f, 0.068f, AtmosphereBus.WindStrength), AnimationDt, AtmosphereBus);
    }
    else if (UdsCloud)
    {
        UdsCloud->SetVisible(false);
    }
    const float ShadowStrength = bUseUds ? UdsCloud->GetAtmosphereShadowStrength() : (bUseRealtimeVolume ? 0.f : .55f);
    if (FMath::Abs(ShadowStrength - TerrainSun->CloudShadowOnAtmosphereStrength) > .025f ||
        (ShadowStrength == 0.f && TerrainSun->CloudShadowOnAtmosphereStrength != 0.f))
    {
        TerrainSun->CloudShadowOnAtmosphereStrength = ShadowStrength;
        TerrainSun->MarkRenderStateDirty();
    }
    TerrainSun->SetVisibility(bOverworld && (Altitude > -0.16 || Space.NightUnlock > 0.0f));
    const bool bSunShaftOcclusion = CVarSunLightShaftOcclusion.GetValueOnGameThread() != 0 &&
        bShowOverworldSky && bAir && !bWater && Altitude > -0.10 && Space.Factor < 0.5f;
    TerrainSun->SetEnableLightShaftOcclusion(bSunShaftOcclusion);
    if (bSunShaftOcclusion)
    {
        const float OcclusionDarkness = FMath::Lerp(0.08f, 0.52f, Overcast);
        if (!FMath::IsNearlyEqual(TerrainSun->OcclusionMaskDarkness, OcclusionDarkness, 0.01f) ||
            ((Overcast <= 0.0f || Overcast >= 1.0f) && TerrainSun->OcclusionMaskDarkness != OcclusionDarkness))
        {
            TerrainSun->SetOcclusionMaskDarkness(OcclusionDarkness);
        }
        if (TerrainSun->OcclusionDepthRange != SunOcclusionDepthRangeCm)
        {
            TerrainSun->SetOcclusionDepthRange(SunOcclusionDepthRangeCm);
        }
    }
    ClipmapMoonIlluminance = FLinearColor(0, 0, 0, 0);
    ClipmapMoonDirection = FLinearColor(0, 0, 1, 0);
    const float MoonLitFraction = MoonIlluminatedFraction(float(State.MoonPhase));
    TerrainMoon->SetVisibility(bOverworld && Altitude < 0.14 && MoonLitFraction > 0.0f);
    const float MoonOptics = MoonLitFraction > 0.0f ? NightWeight * FMath::SmoothStep(0.0f, 0.15f, -float(Altitude)) : 0.0f;
    const float ClearMoonWeight = bOverworld && bAir && !bWater
        ? MoonOptics * (1.0f - 0.88f * AtmoOvercast) * (1.0f - Space.NightUnlock) * SkyRadiance : 0.0f;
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
    TerrainMoon->SetVolumetricScatteringIntensity(FMath::Lerp(0.18f, MoonScatter, MoonVolumeWeight) * OutdoorScattering);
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
            FLinearColor(TowardMoon.X, TowardMoon.Y, TowardMoon.Z, MoonOptics * SkyRadiance));
        ActiveCirrus->SetScalarParameterValue(TEXT("NightMoonHalo22Intensity"),
            FMath::Clamp(CVarMoonHalo22.GetValueOnGameThread(), 0.0f, 2.0f) * SkyRadiance);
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
        const float ShadowDeck = bRegionalVolume ? Plan.TopKm : 1.6f + RealtimeCloudLayerHeightKm;
        UpdateCloudSurfaceShadow(*TerrainSun, float(Altitude), ShadowDeck);
        UpdateCloudSurfaceShadow(*TerrainMoon, -float(Altitude), ShadowDeck);
        FVector LightDirection = TowardSun;
        const float Step = FMath::Clamp(CVarVsmLightAngleStep.GetValueOnGameThread(), 0.0f, 0.5f);
        if (bGameSun && Step > 0.0f && BridgeQuality::DirectionalRayShadows() != 1)
        {
            // Rotating a directional light invalidates its entire VSM clipmap. Use a finer
            // grid near the horizon without thrashing all 17 clipmap levels every few frames.
            const float Degrees = FMath::Abs(Altitude) < 0.25 ? Step * 0.5f : Step;
            const double Angle = FMath::GridSnap(double(State.SunAngle), FMath::DegreesToRadians(double(Degrees)));
            LightDirection = FVector(0.0, FMath::Sin(Angle), FMath::Cos(Angle));
        }
        const FRotator TargetSunRot = (-LightDirection).Rotation();
        if (!TerrainSun->GetRelativeRotation().Equals(TargetSunRot, 1.0e-4f))
        {
            TerrainSun->SetRelativeRotation(TargetSunRot);
        }
        const FRotator TargetMoonRot = LightDirection.Rotation();
        if (!TerrainMoon->GetRelativeRotation().Equals(TargetMoonRot, 1.0e-4f))
        {
            TerrainMoon->SetRelativeRotation(TargetMoonRot);
        }
        TerrainSun->SetIndirectLightingIntensity(OutdoorLighting * (1.0f + 0.55f * DaylightFill));
        TerrainMoon->SetIndirectLightingIntensity(OutdoorLighting);

        // Calibrated physical sunlight (~6000 lux noon -> EV 11.3): compresses the day/night/interior
        // dynamic range to ~9 stops so exteriors, interiors, torches and nights stay balanced without blowouts.
        const float SunElevCurve = FMath::SmoothStep(-0.14f, 0.14f, float(Altitude));
        const float LiquidWeather = AtmosphereBus.LiquidWeather;
        const float StormTintWeight = (0.35f * AtmoOvercast + 0.65f * AtmoThunder) * AtmoLiquidStorm;
        const float SunWeatherAtten = FMath::Lerp(
            FMath::Lerp(1.0f, 0.22f, Overcast) * FMath::Lerp(1.0f, 0.65f, Thunder),
            FMath::Lerp(1.0f, 0.16f, Overcast) * FMath::Lerp(1.0f, 0.28f, Thunder), LiquidStorm);
        TerrainSun->SetIntensity(6000.0f * FMath::Lerp(SunElevCurve, 1.0f, Space.NightUnlock) *
            FMath::Lerp(1.0f, SunWeatherAtten, SolarDiskWeather) * DirectSkyWeight);

        // Warm the source close to the horizon. Optical depth supplies the remaining path-dependent color.
        const float SunHeight = float(Altitude);
        const float LowSunWeight = bUseUds
            ? FMath::SmoothStep(-0.025f, 0.035f, SunHeight) * (1.0f - FMath::SmoothStep(0.14f, 0.32f, SunHeight)) *
                (1.0f - FMath::SmoothStep(0.45f, 0.80f, AtmosphereBus.HeightKm)) * (1.0f - Storm) : 0.0f;
        const float SunsetFactor = FMath::Exp(-FMath::Square(SunHeight - 0.03f) * 70.0f) * (1.0f - AtmoOvercast * 0.75f);
        const float TintHeight = FMath::SmoothStep(0.015f, 0.09f, SunHeight);
        const float SunsetSourceTint = FMath::Lerp(FMath::Lerp(0.50f, 0.25f, TintHeight),
            FMath::Lerp(0.76f, 0.52f, TintHeight), LowSunWeight);
        const FLinearColor LowSunColor = FMath::Lerp(FLinearColor(1.0f, 0.62f, 0.30f), FLinearColor(1.0f, 0.56f, 0.22f), LowSunWeight);
        const FLinearColor SunColor = FMath::Lerp(FLinearColor(1.0f, 0.985f, 0.96f), LowSunColor,
            SunsetFactor * SunsetSourceTint * (1.0f - Space.NightUnlock));
        TerrainSun->SetLightColor(FMath::Lerp(SunColor, FLinearColor(0.96f, 0.98f, 1.0f),
            Thunder * LiquidWeather * SolarDiskWeather));

        const float CloudLightScale = bUseUds ? FMath::Lerp(1.0f, 1.15f, StormTintWeight) : 1.0f;
        const FLinearColor CloudLight(CloudLightScale, CloudLightScale, CloudLightScale);
        if (!TerrainSun->CloudScatteredLuminanceScale.Equals(CloudLight, 0.04f))
        {
            TerrainSun->CloudScatteredLuminanceScale = CloudLight;
            TerrainSun->MarkRenderStateDirty();
        }

        // Slightly boost volumetric god-ray scattering around golden hour and broken clouds.
        // A closed cave also rejects this outdoor light input to the existing fog.
        const float GoldenHour = AtmosphereBus.GoldenHour;
        TerrainSun->SetVolumetricScatteringIntensity(
            FMath::Lerp(1.35f, 2.75f, GoldenHour) * OutdoorScattering *
            FMath::Lerp(1.0f - 0.60f * AtmoOvercast, (1.0f - 0.85f * AtmoOvercast) * (1.0f - 0.75f * AtmoThunder), AtmoLiquidStorm));

        // This light also drives the native atmosphere's forward scattering at the moon position.
        // Keep the calibrated full-moon peak, with no directional or atmospheric floor at new moon.
        const float MoonElevCurve = FMath::SmoothStep(-0.10f, 0.22f, -float(Altitude));
        TerrainMoon->SetIntensity(7.5f * MoonLitFraction * MoonElevCurve *
            FMath::Lerp(1.0f, 0.52f, AtmoOvercast) * DirectSkyWeight);
        const float MoonWeight = NightWeight * (1.0f - Space.NightUnlock);
        if (TerrainMoon->IsVisible() && TerrainMoon->Intensity > 0.0f && MoonWeight > 0.0f)
        {
            const FLinearColor Color = TerrainMoon->GetLightColor() * TerrainMoon->Intensity;
            const FVector Direction = -TerrainMoon->GetForwardVector();
            ClipmapMoonIlluminance = FLinearColor(Color.R, Color.G, Color.B, 0.0f);
            ClipmapMoonDirection = FLinearColor(Direction.X, Direction.Y, Direction.Z, MoonWeight);
        }

        // Physical atmosphere parameters react naturally to humidity/rain without fighting SkyAtmosphere!
        const float NightLight = NightLightingWeight(float(Altitude));
        const float FairMultiScattering = 1.0f - FMath::Lerp(0.39f, 0.18f, LowSunWeight) * SunsetFactor;
        TerrainAtmosphere->SetMultiScatteringFactor(FMath::Lerp(
            FMath::Lerp(FairMultiScattering, 1.34f, StormTintWeight), 0.35f, NightLight));
        const FLinearColor ClearMieColor(1.0f, 0.90f, 0.62f);
        const FLinearColor MieColor = FMath::Lerp(
            FMath::Lerp(ClearMieColor, AtmosphereBus.MieColor, AtmoWeather),
            FLinearColor(1.0f, 0.74f, 0.38f), LowSunWeight);
        TerrainAtmosphere->SetMieScattering(FMath::Lerp(MieColor, FLinearColor(0.80f, 0.86f, 0.94f),
            bUseUds ? 0.75f * StormTintWeight : 0.0f));
        const float ClimateMie = 1.0f + (0.26f * AtmosphereBus.Climate.Humid -
            0.14f * AtmosphereBus.Climate.Cold) * AtmoWeather + 0.45f * AtmosphereBus.Dust;
        const float FairMie = ClearMieScale * (1.0f + FMath::Lerp(-0.36f, 0.26f, LowSunWeight) * GoldenHour *
            (1.0f - AtmosphereBus.Climate.Dry * AtmoWeather));
        const float WetMie = FMath::Lerp(FMath::Lerp(FairMie, 0.0065f, AtmoOvercast), 0.0077f, AtmoThunder);
        const float DryOrSnowMie = FMath::Lerp(FairMie, 0.0145f, AtmoOvercast) + 0.0035f * AtmoThunder;
        TerrainAtmosphere->SetMieScatteringScale(FMath::Lerp(DryOrSnowMie * ClimateMie,
            WetMie * FMath::Lerp(ClimateMie, 1.0f, AtmoThunder), AtmoLiquidStorm));
        const float WetMiePhase = FMath::Lerp(FMath::Lerp(ClearMieAnisotropy, 0.52f, AtmoOvercast), 0.27f, AtmoThunder);
        TerrainAtmosphere->SetMieAnisotropy(FMath::Lerp(FMath::Lerp(ClearMieAnisotropy, 0.68f, AtmoOvercast), WetMiePhase, AtmoLiquidStorm));
        const float ClearAerial = FMath::Lerp(ClearAerialDistanceScale, 1.45f, AtmosphereBus.CloudDeckView);
        const float WeatherAerial = FMath::Lerp(1.75f, 1.24f, AtmoLiquidStorm);
        TerrainAtmosphere->SetAerialPespectiveViewDistanceScale(FMath::Lerp(ClearAerial, WeatherAerial, AtmoStorm) * OutdoorScattering);

        const FLinearColor BiomeSky = FLinearColor::FromSRGBColor(State.SkyColor);
        const FLinearColor SubtleTint = FMath::Lerp(FLinearColor::White, BiomeSky, 0.08f * AtmoOvercast);
        const FLinearColor StormSkyColor = bUseUds ? FLinearColor(0.86f, 0.92f, 1.0f) : FLinearColor(0.90f, 0.94f, 0.98f);
        const FLinearColor StormSkyTint = FMath::Lerp(FLinearColor::White, StormSkyColor, StormTintWeight);
        const float OldWeatherDim = FMath::Lerp(1.0f, 0.68f, AtmoOvercast) * FMath::Lerp(1.0f, 0.66f, AtmoThunder);
        const float SkyWeatherDim = FMath::Lerp(OldWeatherDim, FMath::Lerp(0.68f, bUseUds ? 0.43f : 0.56f, AtmoThunder), AtmoLiquidStorm);
        const float FlashBoost = 1.0f + AtmosphereBus.SkyFlash * 0.85f;
        const FLinearColor TwilightTint = FMath::Lerp(FLinearColor::White, NightSkyLuminance, NightLight);
        TerrainAtmosphere->SetSkyLuminanceFactor(TwilightTint * SubtleTint * StormSkyTint * (SkyWeatherDim * FlashBoost * SkyRadiance));
        TerrainAtmosphere->SetSkyAndAerialPerspectiveLuminanceFactor(SkyAndAerialLuminance *
            FMath::Lerp(FLinearColor::White, FLinearColor(0.83f, 0.91f, 0.98f), StormTintWeight));

        const float SkyLightWeather = FMath::Lerp(1.0f, FMath::Lerp(0.88f, bUseUds ? 0.85f : 0.74f, AtmoThunder), AtmoLiquidStorm);
        TerrainSkyLight->SetIntensity(FMath::Lerp(FMath::Lerp(1.0f, 0.85f, NightLight) * SkyLightWeather,
            0.08f, Space.Factor) * OutdoorScattering * (1.0f + 0.85f * DaylightFill));
        const float CloudAO = FMath::Lerp(FMath::Lerp(0.48f, 0.30f, AtmoOvercast),
            FMath::Lerp(FMath::Lerp(0.48f, 0.46f, AtmoOvercast), 0.52f, AtmoThunder), AtmoLiquidStorm);
        if (!FMath::IsNearlyEqual(TerrainSkyLight->CloudAmbientOcclusionStrength, CloudAO, 0.005f))
        {
            TerrainSkyLight->CloudAmbientOcclusionStrength = CloudAO;
            TerrainSkyLight->MarkRenderStateDirty();
        }
    }

    // Physically coupled ExponentialHeightFog + VolumetricFog:
    // Let SkyAtmosphere paint the overworld fog (warm sunward, cool anti-solar, deep night) instead of flat white!
    PrecipGrid.Update(CameraPose.Position(), CameraPose.Frames(), MinY, PrecipitationColumns, Wetness);
    Wetness.UpdateTerrainWetHistory(AnimationDt, float(Altitude), PrecipGrid.IsReady(), PrecipGrid.OriginChunk(),
        WeatherSim.Climate, AtmosphereBus.DryingScale);
    Wetness.UpdateTerrainPuddleFootsteps(Dt, TerrainPuddleMotionEnabled(Tier),
        {PrecipGrid.IsReady(), PrecipGrid.OriginChunk(), PrecipGrid.Texture(), MinY,
         [this](int32 X, int32 Z, int32& TopY, uint8& Type) { return SamplePrecipColumn(X, Z, TopY, Type); }},
        {CameraPose.Frames(), LocalPlayerView, LastTeleportEpoch, PlayerFeetMC, bPlayerGroundedForFootsteps});
    const bool bHadFalls = bFallsRequested;
    bFallsRequested = WantsFluidFalls();
    if (bHadFalls && !bFallsRequested) FluidFalls.Reset();
    bHabitatRequested = bSceneFluidHabitat && FBridgeFluidHabitat::Requested();
    WaterGrid.Update(CameraPose.Position(), CameraPose.Frames(), bOptimizeNearBridge, SceneState.Serial(), bTrace,
        RegionOwner, TerrainMaterials.IsValidIndex(McTerrain::Water) ? TerrainMaterials[McTerrain::Water].Get() : nullptr,
        {Height, Tier, bFallsRequested, bHabitatRequested,
         [this](FIntPoint Chunk) { if (bSceneFluidHabitat) FluidHabitat.DropChunk(Chunk); }});
#if !UE_BUILD_SHIPPING
    WaterGrid.TickFlowLab();
#endif
    if (WaterOptics && Camera && CameraPose.Frames() > 0)
    {
        const FIntPoint Column(FMath::FloorToInt32(CameraPose.Position().X), FMath::FloorToInt32(CameraPose.Position().Z));
        const float Daylight = bOverworld ? FMath::SmoothStep(-0.18f, 0.65f, float(Altitude)) : 0.0f;
        const float Sky = bOverworld ? SampleWaterSkyExposure() : 0.0f;
        const float WaterWeather = bOverworld ?
            FMath::Lerp(1.0f, FMath::Lerp(0.18f, 0.26f, LiquidStorm), Overcast) *
            FMath::Lerp(1.0f, FMath::Lerp(0.65f, 0.76f, LiquidStorm), Thunder) : 1.0f;
        // A diffuse daylight component enters through the free surface.
        // TerrainSun already contains the actual weather dimming. Keep the
        // direct, shadowed sun shafts in P2 and gate both diffuse terms by
        // the same near-eye layer test (no daytime fill under a roof).
        const float DiffuseDay = 0.078f * TerrainSun->Intensity * FMath::Max(0.0f, float(Altitude));
        const float Radiance = bOverworld ? (6.0f + 180.0f * Daylight) * WaterWeather + DiffuseDay : 0.0f;
        const FVector3f Color = FMath::Lerp(FVector3f(0.56f, 0.82f, 1.0f), FVector3f(0.42f, 0.50f, 0.58f),
            bOverworld ? Storm : 0.0f);
        const FVector3f Ambient = Color * (0.34f + Radiance * Sky);
        WaterOptics->UpdateCamera(Camera->GetActorLocation(), bWater, WaterGrid.Column(Column), MinY,
            Dt, Ambient, Color * Radiance, WeatherSim.Climate.Clock(), Tier, State.bFluidAppearance && bWater ? &State : nullptr);
        FBridgeWaterSunInputs Sun;
        Sun.Eye = Camera->GetActorLocation();
        WaterGrid.ReadSunGeometry(Sun, MinY, bOptimizeNearBridge);
        Sun.Direction = WeatherSim.SunDirection;
        const FLinearColor SunColor = TerrainSun->GetLightColor();
        Sun.Radiance = FVector3f(SunColor.R, SunColor.G, SunColor.B) * (TerrainSun->Intensity * 0.145f);
        WaterGrid.BindSunGrid(Sun);
        Sun.CausticTexture = WaterSim ? WaterSim->GetCausticTexture() : nullptr;
        Sun.CausticPattern = Sun.CausticTexture ? Sun.CausticTexture->GetResource() : nullptr;
        Sun.Light = bOverworld ? TerrainSun.Get() : nullptr;
        Sun.Tier = Tier;
        Sun.bOptimizeNearBridge = bOptimizeNearBridge;
        Sun.bNearWater = WaterOptics->IsEyeWet();
        if (WaterGrid.IsReady() && !Sun.bNearWater && Tier > 0)
        {
            for (int32 Z = -4; Z <= 4 && !Sun.bNearWater; ++Z)
            {
                for (int32 X = -4; X <= 4; ++X)
                {
                    if ((WaterGrid.Column(Column + FIntPoint(X, Z) * 4) & (3u << 26)) == (3u << 26))
                    {
                        Sun.bNearWater = true;
                        break;
                    }
                }
            }
        }
        if (Tier > 0 && WaterOptics->IsEyeWet())
        {
            NearLighting.GatherWaterLights(Sun);
        }
        WaterOptics->UpdateLighting(Sun);
        if (WaterParticles)
        {
            WaterParticles->Tick(Dt, Sun.Eye, WaterOptics->IsEyeWet(), Tier, [this](const FVector& P)
            {
                const uint32 Sample = WaterGrid.Column(FIntPoint(FMath::FloorToInt32(-P.Y * 0.01), FMath::FloorToInt32(P.X * 0.01)));
                if ((Sample & (3u << 26)) != (3u << 26)) return false;
                const float Top = float(MinY + int32(Sample & 2047u)) + ((Sample >> 11) & 63u) / 64.0f;
                const float Bottom = (Sample & (1u << 31)) != 0 ? float(MinY) : FMath::CeilToFloat(Top) - float((Sample >> 17) & 31u);
                const float HeightM = P.Z * 0.01;
                return HeightM > Bottom + 0.32f && HeightM < Top - 0.38f;
            });
        }
    }
    const float WaterWeight = bP2 ? WaterOptics->GetExposureWeight() : 0.0f;
    // Compute analytic environment baseline EV100 (calibrated to actual SkyAtmosphere + terrain luminance)
    // to anchor auto-exposure bounds and drive fixed exposure mode seamlessly.
    float EnvBaseEV = 3.8f;
    if (bOverworld)
    {
        const float DayCurve = FMath::SmoothStep(-0.14f, 0.16f, float(Altitude));
        const float HighSunBoost = FMath::SmoothStep(0.15f, 0.75f, float(Altitude));
        const float ClearEV = FMath::Lerp(3.0f, 8.5f, DayCurve) + 1.8f * HighSunBoost;
        const float WeatherDrop = FMath::Lerp(Overcast * 1.5f + Thunder * 0.45f,
            Overcast * FMath::Lerp(1.28f, 2.05f, Thunder) + 0.17f * Thunder, LiquidStorm) * DayCurve
            + Overcast * 0.45f * (1.0f - DayCurve);
        const float StormExposureLift = bUseUds && bAir && !bWater ? 0.70f * LiquidStorm * DayCurve * OutdoorLighting : 0.0f;
        EnvBaseEV = ClearEV - WeatherDrop - StormExposureLift;
        if (bP2) EnvBaseEV = FMath::Lerp(EnvBaseEV, FMath::Max(2.5f, EnvBaseEV - 1.7f * DayCurve), WaterWeight);
        if (!bAir)
        {
            EnvBaseEV = bWater ? FMath::Max(2.5f, EnvBaseEV - 1.7f * DayCurve) : 6.4f;
        }
        // The lit hemisphere remains sunlit even when the local Minecraft sky is dark.
        EnvBaseEV = FMath::Lerp(EnvBaseEV, 10.15f, Space.Factor);
    }
    else if (bNether)
    {
        if (bNetherModern && NetherAtmosphere)
        {
            EnvBaseEV = bAir
                ? FMath::Lerp(3.6f, 3.35f, NetherAtmosphere->GetRoofSkyWeight())
                : FMath::Lerp(5.4f, 4.1f, NetherAtmosphere->GetFireResistance());
        }
        else
        {
            EnvBaseEV = bAir ? 4.0f : 6.4f;
        }
    }
    else if (bEnd)
    {
        EnvBaseEV = bBaseAir ? BridgeEndSkyContract::BaseEV : 6.4f;
    }
    else
    {
        EnvBaseEV = 3.8f;
    }

    const FLinearColor McFogColor(State.FogRgb.X, State.FogRgb.Y, State.FogRgb.Z);
    const bool bEndAir = bEnd && bBaseAir;
    // The 1000 km dome already integrates sky scattering. Applying height fog to
    // it crosses the dense ground layer just below the horizon and cuts a hard line.
    // Keep the cutoff beyond the cloud trace and terrain ranges.
    TerrainFog->SetFogCutoffDistance(bOverworld ? 30000000.0f : 0.0f);
    if (bOverworld && bAir)
    {
        const float EffectiveViewCm = float(FMath::Max(6, int32(ViewDistance))) * 1600.0f;
        const float ClearStart = FMath::Clamp(EffectiveViewCm * 0.42f, 4800.0f, 22000.0f);
        const float RainStart = FMath::Lerp(FMath::Clamp(EffectiveViewCm * 0.16f, 1800.0f, 5200.0f),
            FMath::Clamp(EffectiveViewCm * 0.20f, 3600.0f, 6400.0f), AtmoLiquidStorm);
        const float AirFogStart = FMath::Lerp(ClearStart, RainStart, AtmoOvercast);

        // The analytic height-fog colors and the atmosphere term share the cave fade.
        TerrainFog->SetFogInscatteringColor(FLinearColor(0.0006f, 0.0009f, 0.0014f) * OutdoorScattering);
        const float GoldenHalo = FMath::SmoothStep(-0.10f, 0.08f, float(Altitude)) *
            (1.0f - FMath::SmoothStep(0.18f, 0.55f, float(Altitude))) *
            FMath::Lerp(1.0f - AtmoOvercast * 0.85f, FMath::Square(1.0f - AtmoOvercast) * (1.0f - AtmoThunder), AtmoLiquidStorm);
        TerrainFog->SetDirectionalInscatteringColor(FLinearColor(0.14f, 0.06f, 0.025f) *
            (GoldenHalo * AtmosphereHeightFog));
        TerrainFog->SetDirectionalInscatteringExponent(5.5f);
        TerrainFog->SetDirectionalInscatteringStartDistance(AirFogStart * 1.25f);

        const float FogMul = BridgeQuality::FogDensityScale();
        const float ClearDensity = FMath::Clamp(0.00135f * (12.0f / FMath::Max(6.0f, float(ViewDistance))), 0.00075f, 0.0030f);
        // Leave room for the height-masked ground volume instead of fogging the whole sky twice.
        const float RainDensity = FMath::Lerp(0.0096f + 0.0028f * AtmoThunder, 0.0042f + 0.0014f * AtmoThunder, AtmoLiquidStorm);
        TerrainFog->SetFogDensity(FMath::Lerp(ClearDensity, RainDensity, AtmoOvercast) * FogMul * Space.FogFade);
        const float FairMist = AtmosphereBus.Fog * (1.0f - AtmoOvercast * AtmosphereBus.LiquidWeather);
        TerrainFog->SetFogHeightFalloff(FMath::Lerp(0.102f, FMath::Lerp(0.067f, 0.124f, AtmoLiquidStorm), AtmoOvercast) *
            (1.0f + 0.24f * FairMist));
        TerrainFog->SetStartDistance(AirFogStart * (1.0f - 0.16f * FairMist));
        TerrainFog->SetFogMaxOpacity(FMath::Lerp(0.58f, FMath::Lerp(0.77f, 0.52f, AtmoLiquidStorm), AtmoOvercast) *
            FMath::Clamp(FogMul, 0.0f, 1.0f) * Space.FogFade);

        static const IConsoleVariable* VolumetricFog = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricFog"));
        const bool bLocalMist = BridgeQuality::WaterP3Enabled(Tier) && CVarWaterP3.GetValueOnGameThread() != 0 &&
            (bFallsRequested ? FluidFalls.HasWaterfall() : WaterInteractions.HasNearbyWaterfalls());
        const bool bUseVolFog = Space.FogFade > 0.0f && (bHardware || bLumenGi || BridgeQuality::VoxelGiEnabled() ||
            bLocalMist || LocalClouds.HasVolume()) && VolumetricFog && VolumetricFog->GetBool();
        TerrainFog->SetVolumetricFog(bUseVolFog);
        TerrainFog->SetVolumetricFogDistance(LocalClouds.HasVolume() ? 51000.f :
            FMath::Lerp(36000.0f, 24000.0f, AtmoOvercast));
        // UE multiplies this by the height density above. Applying the user scale twice
        // made 200% fog quadruple extinction and buried distant silhouettes.
        TerrainFog->SetVolumetricFogExtinctionScale((FMath::Lerp(0.38f, 1.02f, AtmoOvercast) + AtmoThunder * 0.16f) * Space.FogFade);
        const float WeatherPhase = FMath::Lerp(0.62f, 0.34f, AtmoOvercast);
        TerrainFog->SetVolumetricFogScatteringDistribution(FMath::Lerp(WeatherPhase,
            FMath::Clamp(CVarMoonFogPhase.GetValueOnGameThread(), 0.0f, 0.85f), MoonVolumeWeight * MoonLitFraction));
    }
    else if (bEndAir)
    {
        TerrainFog->SetFogDensity(0.0f);
        TerrainFog->SetVolumetricFog(false);
    }
    else if (bNetherModern && NetherAtmosphere)
    {
        const int32 EffectiveViewDist = ViewDistance > 0 ? int32(ViewDistance) : 12;
        NetherAtmosphere->ApplyEffects(State, Camera, CameraPose.Position(), AnimationDt, WeatherSim.Climate.Clock(),
            EnvBaseEV, EffectiveViewDist, Tier, bHardware, bLumenGi, *TerrainFog);
    }
    else
    {
        const float Daylight = bOverworld ? FMath::Max(0.0f, float(Altitude)) : 0.0f;
        const float LavaFireRes = (!bAir && !bWater) ? FMath::Clamp(State.FireResistance, 0.0f, 1.0f) : 0.0f;
        float FogScale = 1.2f;
        if (!bAir)
        {
            // Scale underwater fog with surface daylight so diving/surfacing never causes an 8-stop blackout or flashbang.
            FogScale = bWater
                ? FMath::Lerp(2.2f, 180.0f, FMath::Pow(Daylight, 0.75f)) * FMath::Lerp(1.0f, 0.40f, Overcast)
                : FMath::Lerp(26.0f, 6.5f, LavaFireRes);
        }
        else if (bNether)
        {
            FogScale = 1.4f;
        }
        const float DimFogMul = bAir ? FMath::Clamp(BridgeQuality::FogDensityScale(), 0.15f, 2.0f) : 1.0f;
        const float LavaDensity = FMath::Lerp(7.0f, 0.42f, LavaFireRes);
        TerrainFog->SetFogInscatteringColor(McFogColor * (State.bFluidAppearance && !bWater ? 2.2f : FogScale));
        TerrainFog->SetDirectionalInscatteringColor(FLinearColor::Black);
        TerrainFog->SetFogDensity((bAir ? 0.045f : bWater ? 0.78f : LavaDensity) * DimFogMul);
        TerrainFog->SetFogHeightFalloff(0.001f);
        TerrainFog->SetStartDistance(bAir ? 470.0f : FMath::Lerp(0.0f, 110.0f, LavaFireRes));
        TerrainFog->SetFogMaxOpacity(FMath::Lerp(1.0f, 0.92f, LavaFireRes));
        TerrainFog->SetVolumetricFog(false);
    }
    TerrainFog->SetVisibility(!bEndAir);

    FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
    CameraPostEffects.WriteGrade(Post,
        {State, AtmosphereBus, EndSky ? &EndSky.GetValue() : nullptr, NetherAtmosphere.Get(),
         VisualEffects, bHasVisualEffects, [this] { return SceneState.Serial(); },
         bOverworld, bAir, bWater, bEnd, bNetherModern, Thunder, OutdoorScattering, Space.Factor});

    UpdateExposureSettings(Dt, EnvBaseEV, bOverworld, bAir, WaterWeight, DaylightFill);
    if (CaveGlow)
    {
        const bool bOverworldCaveGlow = bOverworld && State.Medium == BridgeWire::ECameraMedium::Other &&
            CameraPose.Frames() > 0 && !RegionOwner.IsHiddenForSpace();
        const bool bNetherCaveGlow = bNetherModern && NetherAtmosphere && State.Medium == BridgeWire::ECameraMedium::Other &&
            CameraPose.Frames() > 0;
        if (bOverworldCaveGlow)
        {
            CaveGlow->Update(BridgeQuality::CaveBrightnessScale(), RegionOwner, FLinearColor::White);
        }
        else if (bNetherCaveGlow)
        {
            const bool bNetherHardware = BridgeQuality::HardwareGiEnabled();
            CaveGlow->Update(NetherAtmosphere->GetCaveGlowStrength(bNetherHardware), RegionOwner,
                NetherAtmosphere->GetCaveGlowTint());
        }
        else
        {
            CaveGlow->Update(0.0f, RegionOwner, FLinearColor::White);
        }
    }
    CameraPostEffects.WriteScreenEffects(WaterOptics.Get(),
        {State, VisualEffects, bHasVisualEffects, [this] { return SceneState.Serial(); },
         ViewDistance, bPowderSnow, bWater, bPaused, AnimationDt, Dt,
         [this] { return AtlasAssets.Texture(int32(BridgeWire::ETerrainAtlas::Albedo)); }});
    CameraPostEffects.WriteNightPost(Post, *this, State, ExposureSim, bOverworld, NightWeight,
        [] { return CVarNightShadowTint.GetValueOnGameThread(); },
        [] { return CVarNightHighlightRolloff.GetValueOnGameThread(); },
        [] { return CVarNightSoftBloom.GetValueOnGameThread(); });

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
    AtmosphereBus.EnvBaseEV = EnvBaseEV;
    const bool bUdwPrecipitation = TickUdwWeather(bPaused);
    const auto Moisture = Wetness.GetLegacyMoisture();
    WeatherEffects.Update(*this, *Camera->GetCameraComponent(), Weather, AtmosphereBus, AnimationDt,
        Moisture.Wetness, Moisture.Puddles, bUseUds, bWeatherAllowed && UdwWeather && UdwWeather->IsFab(),
        TerrainFog->bEnableVolumetricFog);
    TickLightning(Dt);
    TickPrecipitation(Dt, bUdwPrecipitation);
    UpdateTerrainLightingParameters();
    PushEnvironmentMaterialParameters(AnimationDt, Space.NightUnlock);
}

void ABridgeViewer::DropPrecipitationChunk(FIntPoint Chunk)
{
    Wetness.DropChunk(Chunk);
    if (PrecipitationColumns.DropChunk(Chunk))
    {
        if (LightingLod) LightingLod->RoofChanged();
        if (PrecipitationColumns.IsEmpty())
        {
            PrecipGrid.Invalidate(Wetness);
        }
        else
        {
            PrecipGrid.MarkDirty();
        }
    }
}

uint16 ABridgeViewer::GetPrecipColumnCode(int32 BlockX, int32 BlockZ) const
{
    return PrecipitationColumns.GetColumnCode(BlockX, BlockZ);
}

bool ABridgeViewer::SamplePrecipColumn(int32 BlockX, int32 BlockZ, int32& OutTopY, uint8& OutType) const
{
    return PrecipitationColumns.SampleColumn(BlockX, BlockZ, MinY, OutTopY, OutType);
}

uint8 ABridgeViewer::GetNearbyPrecipitationMask(FIntPoint Center, int32 RadiusInBlocks) const
{
    return PrecipitationColumns.GetNearbyMask(Center, RadiusInBlocks);
}

void ABridgeViewer::TickPrecipitation(float DeltaSeconds, bool bUdwPrecipitation)
{
    const auto HasGrid = [this]() { return PrecipGrid.IsReady() && !PrecipitationColumns.IsEmpty(); };
    const auto SampleColumn = [this](int32 X, int32 Z, int32& TopY, uint8& Type)
    {
        return SamplePrecipColumn(X, Z, TopY, Type);
    };
    const FBridgeWeatherPresentation::FPrecipitationInput Input{Environment, WeatherSim.Climate,
        AtmosphereBus, Camera.Get(), CameraPose.Frames(), MinY, bUdwPrecipitation, HasGrid, SampleColumn,
        RainMesh.Get(), SnowMesh.Get(), RainMaterial.Get(), SnowMaterial.Get()};
    WeatherPresentation.TickPrecipitation(DeltaSeconds, Input);
}

void ABridgeViewer::TickLightning(float DeltaSeconds)
{
    const FBridgeWeatherPresentation::FLightningInput Input{Environment, AtmosphereBus, Camera.Get(),
        UdwWeather.Get(), WeatherSim.EnvBaseEV, LightningMesh.Get(), LightningLight.Get(), LightningMaterial.Get()};
    WeatherPresentation.TickLightning(DeltaSeconds, Input);
}

bool ABridgeViewer::UsesWaterUnderside() const
{
    const bool bMinecraftWet = Environment && Environment->Medium == BridgeWire::ECameraMedium::Underwater;
    return CVarWaterInterface.GetValueOnGameThread() != 0 &&
        (FBridgeWaterOptics::IsInterfaceEnabled() && WaterOptics ? WaterOptics->IsEyeWet() : bMinecraftWet);
}

void ABridgeViewer::PushEnvironmentMaterialParameters(float DeltaSeconds, float OrbitNightUnlock)
{
    const bool bWeatherAllowed = Environment && BridgeScene::AllowsWeather(*Environment);
    const bool bWaterEye = UsesWaterUnderside();
    const float QualityTier = float(BridgeQuality::PresetTier());
    const float WindSpeed = FMath::Lerp(0.018f, 0.068f, AtmosphereBus.WindStrength);
    const FVector2f WindDirection = AtmosphereBus.WindDir2D;
    const FLinearColor WindVec(WindSpeed * WindDirection.X, WindSpeed * WindDirection.Y, AtmosphereBus.WindStrength, 0.f);
    const bool bPuddleMotion = TerrainPuddleMotionEnabled(int32(QualityTier));
    const bool bPuddleWindWaves = bPuddleMotion && BridgeQuality::WaterWavesEnabled() &&
        CVarWaterP3Wpo.GetValueOnGameThread() != 0;
    const FLinearColor SunDirParam(WeatherSim.SunDirection.X, WeatherSim.SunDirection.Y, WeatherSim.SunDirection.Z,
        FMath::Max(0.0f, WeatherSim.SunDirection.Z));
    const FLinearColor MoonDirParam(WeatherSim.MoonDirection.X, WeatherSim.MoonDirection.Y, WeatherSim.MoonDirection.Z,
        FMath::Max(0.0f, WeatherSim.MoonDirection.Z));
    const FIntPoint GridOrigin = PrecipGrid.IsReady() ? PrecipGrid.OriginChunk() * 16 : FIntPoint::ZeroValue;
    const FLinearColor GridOriginParam(
        float(GridOrigin.X),
        float(GridOrigin.Y),
        float(FBridgePrecipitationGrid::PrecipGridSize),
        float(MinY));
    const float GridValid = PrecipGrid.IsReady() ? 1.0f : 0.0f;
    const FLinearColor WaterGridParam = WaterGrid.MaterialOrigin(MinY);
    const float MoonPhase = Environment ? float(Environment->MoonPhase) : 0.0f;

    const float EnvMiddleGrey = 0.18f * FMath::Exp2(FMath::Clamp(WeatherSim.EnvBaseEV, 2.0f, 12.6f));
    const float CloudFlashScale = FMath::Clamp(EnvMiddleGrey * 0.28f, 1.5f, 60.0f);
    const float CloudFallbackLum = FMath::Clamp(EnvMiddleGrey * 1.35f, 1.4f, 650.0f);
    const float SkyFlashLum = FMath::Clamp(EnvMiddleGrey * 1.6f, 2.5f, 450.0f);

    auto* ActiveCloud = Cast<UMaterialInstanceDynamic>(TerrainClouds->GetMaterial());
    BridgeEnvironmentMaterials::WriteCloud(ActiveCloud, CloudMaterial.Get(), SpaceWeatherCloudMaterial.Get(),
        StockCloudMaterial.Get(), SpaceStockCloudMaterial.Get(), WeatherSim.Climate, AtmosphereBus,
        WeatherPresentation, QualityTier, CloudFlashScale, WindVec,
        [] { return CVarCloudCoverage.GetValueOnGameThread(); },
        [] { return CVarMidCloudAmount.GetValueOnGameThread(); },
        [] { return CVarCirrusAmount.GetValueOnGameThread(); });

    auto* ActiveSky = Cast<UMaterialInstanceDynamic>(TerrainSkyDome->GetMaterial(0));
    const bool bP3Overworld = Environment && Environment->Dimension == BridgeWire::EDimension::Overworld &&
        BridgeQuality::WaterP3Enabled(int32(QualityTier)) && CVarWaterP3.GetValueOnGameThread() != 0;
    const bool bWaterFallback = bP3Overworld && ExposureSim.GetCaveSkyRadiance() > 0.0f && !TerrainSkyLight->IsVisible();
    static const auto* WaterReflection = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Water.SingleLayer.Reflection"));
    const bool bOccludeSky = bWaterFallback && BridgeQuality::VoxelGiEnabled() &&
        CVarVoxelWaterSky.GetValueOnGameThread() != 0 && WaterReflection && WaterReflection->GetInt() != 0;
    const bool bNightSpecular = bP3Overworld && (bWaterFallback
        ? CVarWaterNightSky.GetValueOnGameThread() != 0
        : CVarWaterSkyLightNightSpecular.GetValueOnGameThread() != 0);
    const float NightWeight = NightLightingWeight(SunDirParam.B);
    auto* Water = bNightSpecular && NightWeight > 0.001f && TerrainMaterials.IsValidIndex(McTerrain::Water)
        ? TerrainMaterials[McTerrain::Water].Get() : nullptr;
    BridgeEnvironmentMaterials::WriteSky(
        {ActiveSky, Environment, WeatherSim.Climate, AtmosphereBus, ExposureSim,
         Aurora.Get(), Water, TerrainMoon.Get(), TerrainAtmosphere.Get(), TerrainClouds.Get(),
         CirrusSkyMaterial.Get(), SpaceCirrusSkyMaterial.Get(), StockCloudMaterial.Get(), SpaceStockCloudMaterial.Get(),
         bDrawCloudPlane, QualityTier, MoonPhase, NightWeight, DeltaSeconds, OrbitNightUnlock, CloudFallbackLum, SkyFlashLum,
         MoonlessCloudSHScale, SunDirParam, MoonDirParam, WindVec, WeatherSim.SunDirection, WeatherSim.MoonDirection},
        {[] { return CVarSunDiskLuminanceScale.GetValueOnGameThread(); },
         [] { return CVarNightCloudSH.GetValueOnGameThread(); },
         [] { return CVarNightCirrusSH.GetValueOnGameThread(); },
         [] { return CVarNightCloudSHCeiling.GetValueOnGameThread(); },
         WeatherSunDiskVisibility, MoonIlluminatedFraction, UpdateNightSkyParameters});

    // Far water consumes slopes even if no nearby water material is drawn.
    // Geometry displacement alone is not a proxy for the demand for normals.
    if (WaterSim)
    {
        auto* NearMaterial = TerrainMaterials.IsValidIndex(McTerrain::Water) ? TerrainMaterials[McTerrain::Water].Get() : nullptr;
        const bool bOverworld = Environment && Environment->Dimension == BridgeWire::EDimension::Overworld;
        const float SunPower = bOverworld
            ? FMath::SmoothStep(0.02f, 0.60f, float(WeatherSim.SunDirection.Z)) * (1.0f - 0.92f * WeatherSim.Climate.Overcast())
            : 0.0f;
        FBridgeWaterDemand Demand;
        Demand.bNearFFT = NearMaterial && WaterOptics && WaterOptics->HasWaterGeometry();
        Demand.bFarFFT = OfflineTerrain.HasActor() || ExternalClipmap.IsValid();
        Demand.bCaustics = Demand.bNearFFT && SunPower > 0.0f;
        WaterSim->Update(NearMaterial, WeatherSim.Climate.Clock(), DeltaSeconds, FVector2f(WindVec.R, WindVec.G),
            AtmosphereBus.WindStrength, AtmosphereBus.PrecipitationWeight *
                (CVarWaterP1.GetValueOnGameThread() ? WeatherSim.Climate.Overcast() : WeatherSim.Climate.LocalRain()),
            FVector3f(WeatherSim.SunDirection), SunPower, Demand);
    }

    for (int32 Layer = 0; Layer < TerrainMaterials.Num(); ++Layer)
    {
        UMaterialInstanceDynamic* Mat = TerrainMaterials[Layer];
        if (!Mat)
        {
            continue;
        }
        BridgeEnvironmentMaterials::WriteTerrainCommon(*Mat, WeatherSim.Climate, AtmosphereBus.PrecipitationWeight,
            WaterGrid.MaterialClock(WeatherSim.Climate.Clock()), GridValid, GridOriginParam,
            PrecipGrid.Texture(), [] { return CVarWaterP1.GetValueOnGameThread(); },
            [] { return CVarWaterDebug.GetValueOnGameThread(); });
        if (Layer == McTerrain::Water)
        {
            BridgeEnvironmentMaterials::WriteWater(*Mat,
                {Environment, WeatherSim.Climate, AtmosphereBus, WeatherPresentation, WaterGrid,
                 WaterOptics.Get(), WaterSim.IsValid(), UdwWeather.Get(), EndSky ? &EndSky.GetValue() : nullptr,
                 Camera.Get(), TerrainFog.Get(), ActiveSky, Water, Aurora.Get(),
                 bWeatherAllowed, bWaterEye, bP3Overworld, bOccludeSky, bWaterFallback,
                 QualityTier, MoonPhase, EnvMiddleGrey,
                 SunDirParam, MoonDirParam, WaterGridParam},
                {[] { return CVarWaterFoam.GetValueOnGameThread(); },
                 [] { return CVarP2FlatInterface.GetValueOnGameThread(); },
                 [] { return CVarWaterP3.GetValueOnGameThread(); },
                 [] { return CVarWaterP3Wpo.GetValueOnGameThread(); },
                 [] { return CVarWaterMoonReflection.GetValueOnGameThread(); },
                 DefaultWaterMoonReflectionScale},
                [&](bool bP3)
                {
                    WaterInteractions.Update(*Mat, DeltaSeconds, bP3 ? int32(QualityTier) : -1,
                        bWeatherAllowed ? WeatherSim.Climate.Overcast() * AtmosphereBus.PrecipitationWeight : 0.0f,
                        CameraPose.Frames(), Camera != nullptr, CameraPose.Position(), MinY, WaterGrid, *WaterSim, WaterParticles.Get(),
                        LocalPlayerView, PlayerEyeOffsetMC,
                        [this]() -> const BridgeDynamic::FSpace& { return DynamicAssets.ReadSpace(BridgeWire::DynamicWorld); },
                        WeatherSim.Climate, PrecipGrid.IsReady(),
                        [this](int32 X, int32 Z, int32& Top, uint8& Type) { return SamplePrecipColumn(X, Z, Top, Type); },
                        FBridgeWaterInteractionInputs{
                            SceneState.Serial(), int32(QualityTier), CameraPose.Forward(), IsEnvironmentClockPaused(SceneState.Serial()),
                            bFallsRequested, bHabitatRequested, bSceneFluidHabitat, FluidFalls, FluidHabitat, GetWorld(),
                            [this](float Dt, int32 Tier, float Rain, bool bReset) { return FluidFrame(Dt, Tier, Rain, bReset); }});
                });
        }
        else
        {
            BridgeEnvironmentMaterials::WriteSurface(*Mat, Layer, Wetness, Environment, AtmosphereBus,
                WindDirection, QualityTier, bWeatherAllowed, bPuddleMotion, bPuddleWindWaves, PrecipGrid.OriginChunk());
        }
    }
}

void ABridgeViewer::UpdateHeldLight()
{
    using namespace BridgeWire;
    if (CVarHeldLight.GetValueOnGameThread() == 0 || !Environment || Environment->HeldLightLevel == 0 || CameraPose.Frames() == 0 ||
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
    HeldLight->SetSpecularScale(FBridgeProxySpecular::Read().Scale());
    HeldLight->SetTemperature(float(State.HeldLightKelvin));
    HeldLight->SetAttenuationRadius((1.5f + 0.5f * State.HeldLightLevel) * BlockSize);
    HeldLight->SetIntensity(100.0f * FMath::Pow(State.HeldLightLevel / 15.0f, 1.25f) * BridgeQuality::BlockLightScale());
    if (!HeldLight->IsVisible()) HeldLight->SetVisibility(true);
    UE_CLOG(bTrace, LogMinecraftBridgeEnvironment, VeryVerbose,
        TEXT("HeldLight level=%u anchor=%s offset=%s actual=%s intensity=%.2f."), State.HeldLightLevel,
        *Anchor.ToString(), *Offset.ToString(), *(Location - Anchor).ToString(), HeldLight->Intensity);
}

void ABridgeViewer::ResetEnvironment(const BridgeSceneTransition::FRecord& Transition)
{
    // Both call sites clear after updating Height (World) or setting it to zero
    // (Disconnect). Do not let the diagnostic record alter behavior if a future caller differs.
    checkSlow(Transition.NewLogical.Height == Height);
    SceneTransitionLedger.ObserveReset(Transition, BridgeSceneTransition::EResetStage::EnvironmentEntered);
    if (EndSky)
    {
        TerrainSkyDome->SetMaterial(0, SkyDomeMaterial);
        EndSky.Reset();
    }
    if (NetherAtmosphere)
    {
        NetherAtmosphere->Deactivate(TerrainFog);
    }
    if (UdsCloud)
    {
        UdsCloud->SetVisible(false);
    }
    WeatherEffects.Reset();
    AtmosphereBus = FBridgeAtmosphereBus();
    UdsCloud.Reset();
    UdwWeather.Reset();
    WeatherPresentation.ClearPending();
    if (Aurora)
    {
        Aurora->Reset();
    }
    Environment.Reset();
    if (CaveGlow)
    {
        CaveGlow->Update(0.0f, RegionOwner, FLinearColor::White);
    }
    BridgeQuality::SetCaveHitLighting(false);
    if (LavaLighting) LavaLighting->Reset();
    if (LumenTerrain) LumenTerrain->Reset();
    if (VoxelLighting) VoxelLighting->Reset();
    BridgeQuality::SetVoxelDataReady(false);
    SectionLights.Reset();
    NearLighting.ResetSectionRects();
    if (LightingLod) LightingLod->Reset(GetWorld());
    // ClearTerrain already retired the three raster passes. Only the material
    // parameter cache needs invalidation after lighting has been cleared.
    RasterGroup.ResetMaterialParameterHistory();
    SceneTransitionLedger.ObserveReset(Transition, BridgeSceneTransition::EResetStage::MaterialHistoryInvalidated);
    PrecipitationColumns.Reset();
    Wetness.Reset();
    Wetness.SetSurfaceRain(0.0f);
    Wetness.ResetTerrainPuddleFootsteps();
    bPlayerGroundedForFootsteps = false;
    PrecipGrid.Invalidate(Wetness);
    if (UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>())
    {
        FBridgeWeatherWriter::Reset(*Weather, *this, Height != 0);
    }
    WaterGrid.Reset(TerrainMaterials.IsValidIndex(McTerrain::Water) ? TerrainMaterials[McTerrain::Water].Get() : nullptr,
        SceneState.Serial(), CameraPose.Position());
    FluidHabitat.Reset();
    bSceneFluidHabitat = bFallsRequested = bHabitatRequested = false;
    WaterInteractions.Reset();
    FluidFalls.Reset();
    ++FluidInputs;
    WeatherPresentation.ResetLightning();
    WeatherSim = {};
    // An in-place atlas/mesh rebuild also sends World. Retain exposure across that refresh.
    if (Height == 0)
    {
        ExposureSim.Reset();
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
    NearLighting.ResetActive(GlassLighting);
    if (Camera)
    {
        FPostProcessSettings& Post = Camera->GetCameraComponent()->PostProcessSettings;
        CameraPostEffects.ResetEnvironment(Post);
    }
    SceneTransitionLedger.ObserveReset(Transition, BridgeSceneTransition::EResetStage::EnvironmentExited);
}

void ABridgeViewer::UpdateTerrainLightingParameters()
{
    const bool bOverworld = !Environment || Environment->Dimension == BridgeWire::EDimension::Overworld;
    const bool bNether = Environment && Environment->Dimension == BridgeWire::EDimension::Nether;
    const bool bNetherModern = bNether && FBridgeNetherAtmosphere::IsEnabled();
    const bool bEnd = Environment && Environment->Dimension == BridgeWire::EDimension::End;
    bHardwareSceneLighting = BridgeQuality::VoxelGiEnabled() || (bOverworld && BridgeQuality::LumenGiEnabled()) ||
        ((bEnd || bNetherModern) && BridgeQuality::HardwareGiEnabled());
    const float SunAltitude = Environment && bOverworld ? WeatherSim.SunDirection.Z : -1.0f;
    const float Daylight = FMath::Max(0.0f, SunAltitude);
    const float Weather = bOverworld ? WeatherSim.Climate.Overcast() : 0.0f;
    const float AmbientBoost = FMath::Pow(2.0f, FMath::Max(0.0f, BridgeQuality::ExposureBias()) * 0.55f);
    const float LightScale = BridgeQuality::BlockLightScale();

    if (bOverworld)
    {
        AmbientFloorColor = FLinearColor(0.032f, 0.038f, 0.052f) * AmbientBoost;
    }
    else if (bNether)
    {
        if (bNetherModern && NetherAtmosphere)
        {
            AmbientFloorColor = NetherAtmosphere->GetAmbientFloorColor(bHardwareSceneLighting) * AmbientBoost;
        }
        else if (bNetherModern)
        {
            AmbientFloorColor = (bHardwareSceneLighting ? FLinearColor(0.055f, 0.015f, 0.032f)
                : FLinearColor(0.22f, 0.075f, 0.105f)) * AmbientBoost;
        }
        else
        {
            AmbientFloorColor = FLinearColor(0.42f, 0.17f, 0.10f) * AmbientBoost;
        }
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

    // Keep emissive blocks clean and textured at night/in caves while boosting Nether glow (lava, shroomlight,
    // glowstone, soul fire, portals) and daylight-exposed Overworld emitters.
    EmissiveBaseLuminance = 48.0f * LightScale * (bNetherModern ? FBridgeNetherAtmosphere::EmissiveScale() : 1.0f);
    EmissiveDayBoostLuminance = bOverworld
        ? FMath::Lerp(0.0f, 220.0f, FMath::Pow(Daylight, 0.75f) * FMath::Lerp(1.0f, 0.35f, Weather)) * LightScale
        : 0.0f;

    FallbackBlockFill = (bOverworld ? 6.5f : 5.5f) * LightScale;
    const float SkyLuminance = bOverworld ? TerrainSkyLuminance(SunAltitude, Weather) : 0.0f;
    FallbackSkyFill = FLinearColor(0.56f * SkyLuminance, 0.74f * SkyLuminance, SkyLuminance);

    const bool bRasterSky = !bHardwareSceneLighting && BridgeRaster::IsPureRasterActive() && BridgeRaster::IsDirectionalSkyEnabled();
    const float Look = FMath::Clamp(BridgeRaster::AtmosphereLook(), 0.0f, 1.0f);
    const FVector3f SunUnit = WeatherSim.SunDirection.GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, 1.0f));
    const FVector3f MoonUnit = WeatherSim.MoonDirection.GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, -1.0f));
    const bool bMoonKey = SunAltitude <= -RasterMoonRise;
    const FVector3f KeyDir = bMoonKey ? MoonUnit : SunUnit;
    FLinearColor RasterZenith(0.0f, 0.0f, 0.0f, 0.0f);
    FLinearColor RasterHorizon(0.0f, 0.0f, 0.0f, Look);
    FLinearColor RasterGround(0.0f, 0.0f, 0.0f, 0.0f);
    const FLinearColor RasterSunBounce(KeyDir.X, KeyDir.Y, KeyDir.Z, float(BridgeRaster::DebugView()));

    if (bRasterSky && bOverworld)
    {
        const float RainSoften = FMath::Clamp(FMath::Max(Weather, WeatherSim.Climate.Thunder() * 0.85f), 0.0f, 1.0f);
        const float DayFactor = FMath::SmoothStep(0.02f, 0.32f, Daylight);
        const float Twilight = FMath::SmoothStep(0.00f, 0.12f, Daylight) * (1.0f - FMath::SmoothStep(0.28f, 0.48f, Daylight));
        const float ClearTwilight = Twilight * (1.0f - 0.72f * RainSoften);

        FLinearColor Zenith = FMath::Lerp(FLinearColor(0.32f, 0.48f, 0.92f), FLinearColor(0.48f, 0.72f, 1.12f), DayFactor);
        FLinearColor Horizon = FMath::Lerp(FLinearColor(0.44f, 0.54f, 0.76f), FLinearColor(0.76f, 0.86f, 0.96f), DayFactor);
        FLinearColor Ground = FMath::Lerp(FLinearColor(0.14f, 0.16f, 0.22f), FLinearColor(0.26f, 0.24f, 0.20f), DayFactor);

        // Warm sunrise/sunset transition across horizon and bounce while deepening dusk zenith.
        Zenith = FMath::Lerp(Zenith, FLinearColor(0.44f, 0.48f, 0.86f), ClearTwilight * 0.65f);
        Horizon = FMath::Lerp(Horizon, FLinearColor(1.08f, 0.68f, 0.36f), ClearTwilight * (0.72f + 0.18f * Look));
        Ground = FMath::Lerp(Ground, FLinearColor(0.36f, 0.24f, 0.16f), ClearTwilight * 0.65f);

        // Desaturate and softly converge all three hemisphere bands under overcast/storm skies.
        auto Desaturate = [](const FLinearColor& Color, float Amount) -> FLinearColor
        {
            const float Luma = 0.2126f * Color.R + 0.7152f * Color.G + 0.0722f * Color.B;
            return FMath::Lerp(Color, FLinearColor(Luma, Luma, Luma, 1.0f), Amount);
        };
        const FLinearColor MeanBand(
            (Zenith.R + Horizon.R + Ground.R) * (1.0f / 3.0f),
            (Zenith.G + Horizon.G + Ground.G) * (1.0f / 3.0f),
            (Zenith.B + Horizon.B + Ground.B) * (1.0f / 3.0f), 1.0f);
        Zenith = FMath::Lerp(Desaturate(Zenith, 0.65f * RainSoften), MeanBand, 0.35f * RainSoften);
        Horizon = FMath::Lerp(Desaturate(Horizon, 0.65f * RainSoften), MeanBand, 0.35f * RainSoften);
        Ground = FMath::Lerp(Desaturate(Ground, 0.65f * RainSoften), MeanBand, 0.25f * RainSoften);

        // Apply optional stylized warm/cool contrast while keeping storms muted.
        const float EffectiveLook = Look * (1.0f - 0.55f * RainSoften);
        Zenith *= FMath::Lerp(FLinearColor::White, FLinearColor(0.86f, 0.96f, 1.18f), EffectiveLook);
        Horizon *= FMath::Lerp(FLinearColor::White, FLinearColor(1.08f, 1.00f, 0.92f), EffectiveLook);
        Ground *= FMath::Lerp(FLinearColor::White, FLinearColor(1.06f, 0.94f, 0.80f), EffectiveLook);

        const float BounceStrength = FMath::Clamp(
            (0.55f + 0.20f * Look + 0.18f * ClearTwilight) *
            FMath::Lerp(0.18f, 1.0f, DayFactor) *
            FMath::Lerp(1.0f, 0.25f, RainSoften), 0.0f, 1.0f);

        RasterZenith = FLinearColor(Zenith.R * SkyLuminance, Zenith.G * SkyLuminance, Zenith.B * SkyLuminance, 1.0f);
        RasterHorizon = FLinearColor(Horizon.R * SkyLuminance, Horizon.G * SkyLuminance, Horizon.B * SkyLuminance, Look);
        // The bounce direction flips at the sun/moon handoff. It has no
        // directional component between sunset and the onset of moonlight.
        const float PhaseScale = bMoonKey && Environment ? MoonIlluminatedFraction(float(Environment->MoonPhase)) : 1.0f;
        const float BounceVisibility = Environment ? RasterKeyVisibility(SunAltitude) * PhaseScale : 0.0f;
        RasterGround = FLinearColor(Ground.R * SkyLuminance, Ground.G * SkyLuminance, Ground.B * SkyLuminance,
            BounceStrength * BounceVisibility);
    }

    if (UWorld* World = GetWorld())
    {
        static TWeakObjectPtr<UMaterialParameterCollection> CachedRasterSkyMpc;
        static double NextRasterSkyLoadRetry = 0.0;
        if (!CachedRasterSkyMpc.IsValid())
        {
            const double Now = FPlatformTime::Seconds();
            if (Now >= NextRasterSkyLoadRetry)
            {
                CachedRasterSkyMpc = LoadObject<UMaterialParameterCollection>(
                    nullptr, TEXT("/Game/Bridge/MPC_McRasterSky.MPC_McRasterSky"), nullptr, LOAD_NoWarn);
                NextRasterSkyLoadRetry = CachedRasterSkyMpc.IsValid() ? 0.0 : Now + 5.0;
            }
        }
        if (CachedRasterSkyMpc.IsValid())
        {
            if (UMaterialParameterCollectionInstance* Instance = World->GetParameterCollectionInstance(CachedRasterSkyMpc.Get()))
            {
                static const FName ZenithParam(TEXT("RasterSkyZenith"));
                static const FName HorizonParam(TEXT("RasterSkyHorizon"));
                static const FName GroundParam(TEXT("RasterSkyGround"));
                static const FName SunBounceParam(TEXT("RasterSunBounce"));
                Instance->SetVectorParameterValue(ZenithParam, RasterZenith);
                Instance->SetVectorParameterValue(HorizonParam, RasterHorizon);
                Instance->SetVectorParameterValue(GroundParam, RasterGround);
                Instance->SetVectorParameterValue(SunBounceParam, RasterSunBounce);
            }
        }
    }

    for (UMaterialInstanceDynamic* Material : TerrainMaterials)
    {
        const bool bFixture = Material == TerrainMaterials[McTerrain::SmallEmitter];
        const bool bLavaMaterial = Material == TerrainMaterials[McTerrain::Lava];
        Material->SetScalarParameterValue(TEXT("OverworldSkyOcclusion"), bOverworld && !bFixture && !bLavaMaterial ? 1.0f : 0.0f);
        ApplyLightFallback(*Material, bFixture);
        if (bFixture)
        {
            // The housing sees a little light from its wick. The atlas mask retains a much brighter flame.
            Material->SetVectorParameterValue(TEXT("AmbientFloor"), AmbientFloorColor + FLinearColor::White * (0.035f * EmissiveBaseLuminance));
            Material->SetScalarParameterValue(TEXT("EmissiveBase"), 0.22f * EmissiveBaseLuminance);
        }
        else if (bLavaMaterial)
        {
            // Decouple visible lava radiance from Overworld daylight blowout (+220) and GI card gain.
            const float LavaScale = LightScale * (bNetherModern ? FBridgeNetherAtmosphere::EmissiveScale() : 1.0f);
            const float LavaVis = 36.0f * LavaScale * FBridgeLavaLighting::VisibleRadianceScale();
            const float LavaRefl = 44.0f * LavaScale * FBridgeLavaLighting::ReflectionRadianceScale();
            const float LavaDay = bOverworld ? FMath::Lerp(0.0f, 0.85f, FMath::Pow(Daylight, 0.75f)) : 0.0f;
            Material->SetScalarParameterValue(TEXT("LavaVisibleGain"), LavaVis);
            Material->SetScalarParameterValue(TEXT("LavaReflectionGain"), LavaRefl);
            Material->SetScalarParameterValue(TEXT("LavaDayResponse"), LavaDay);
        }
    }
    UpdateDynamicLighting();
}

void ABridgeViewer::UpdateRasterPipeline()
{
    if (!RasterGroup.HasAny())
    {
        return;
    }

    const bool bPureRaster = BridgeRaster::IsPureRasterActive();
    const bool bEnvReady = Environment.IsSet();
    const uint32 MaterialParamHash =
        (bPureRaster ? 1u : 0u) ^
        ((BridgeRaster::IsFloodfillEnabled() ? 1u : 0u) << 1) ^
        ((BridgeRaster::IsDirectionalSkyEnabled() ? 1u : 0u) << 2) ^
        (uint32(FMath::RoundToInt(BridgeRaster::AtmosphereLook() * 100.0f)) << 4) ^
        (uint32(BridgeRaster::DebugView() & 15) << 12) ^
        (uint32(BridgeRaster::FloodfillSize()) << 16);
    if (RasterGroup.UpdateMaterialParameterHash(MaterialParamHash))
    {
        if (!TerrainMaterials.IsEmpty())
        {
            UpdateTerrainLightingParameters();
        }
    }

    BridgeRaster::FFrameContext Frame;
    Frame.bRasterModeActive = bPureRaster && bEnvReady;
    BridgeRaster::PopulateSettings(Frame);

    if (Frame.bRasterModeActive)
    {
        const BridgeWire::EDimension Dim = Environment->Dimension;
        const bool bOverworld = Dim == BridgeWire::EDimension::Overworld;
        const bool bNether = Dim == BridgeWire::EDimension::Nether;
        const bool bEnd = Dim == BridgeWire::EDimension::End;
        Frame.Dimension = bOverworld ? 0 : (bNether ? 1 : (bEnd ? 2 : 3));

        Frame.CameraPositionMC = CameraPose.Position();
        Frame.SunDirectionUE = WeatherSim.SunDirection.GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, 1.0f));
        Frame.MoonDirectionUE = WeatherSim.MoonDirection.GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, -1.0f));
        Frame.Daylight = bOverworld ? FMath::Max(0.0f, Frame.SunDirectionUE.Z) : 0.0f;
        Frame.Overcast = bOverworld ? FMath::Clamp(WeatherSim.Climate.Overcast(), 0.0f, 1.0f) : 0.0f;
        Frame.Wetness = bOverworld ? FMath::Clamp(FMath::Max(WeatherSim.Climate.Overcast(), WeatherSim.Climate.LocalRain()), 0.0f, 1.0f) : 0.0f;
        Frame.CaveOutdoor = bOverworld ? FMath::Clamp(ExposureSim.GetCaveOutdoorLighting(), 0.0f, 1.0f) : 0.0f;
        Frame.BlockLightScale = BridgeQuality::BlockLightScale();
        Frame.FogDensityScale = BridgeQuality::FogDensityScale();
        Frame.Clock = WeatherSim.Climate.Clock();
        Frame.AmbientBoost = FMath::Pow(2.0f, FMath::Max(0.0f, BridgeQuality::ExposureBias()) * 0.55f);

        const int32 CsmBlocks = BridgeQuality::HighVisualCsmDistance();
        static const IConsoleVariable* VsmEnableVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.Virtual.Enable"));
        const bool bVsmActive = CsmBlocks <= 0 && VsmEnableVar && VsmEnableVar->GetInt() != 0;
        Frame.ShadowDistanceBlocks = CsmBlocks > 0 ? float(CsmBlocks) : (bVsmActive ? 480.0f : 64.0f);

        if (bOverworld)
        {
            Frame.KeyVisibility = RasterKeyVisibility(Frame.SunDirectionUE.Z);
            const bool bSunKey = Frame.SunDirectionUE.Z > -RasterMoonRise && TerrainSun && TerrainSun->Intensity > 0.5f;
            if (bSunKey)
            {
                // Lock DDA/volumetric/bounce sun direction to the actual shadow-casting TerrainSun vector
                // (including any mcue.Shadows.LightAngleStep quantization) so stained-glass projections align pixel-exact with CSM.
                Frame.KeyLightDirectionUE = FVector3f(-TerrainSun->GetForwardVector()).GetSafeNormal(1.0e-4f, Frame.SunDirectionUE);
                const FLinearColor SunColor = TerrainSun->GetLightColor();
                Frame.KeyLightColor = FVector3f(SunColor.R, SunColor.G, SunColor.B);
                Frame.KeyLightStrength = TerrainSun->Intensity;
            }
            else if (TerrainMoon && TerrainMoon->Intensity > 0.01f)
            {
                Frame.KeyLightDirectionUE = FVector3f(-TerrainMoon->GetForwardVector()).GetSafeNormal(1.0e-4f, Frame.MoonDirectionUE);
                const FLinearColor MoonColor = TerrainMoon->GetLightColor();
                Frame.KeyLightColor = FVector3f(MoonColor.R, MoonColor.G, MoonColor.B);
                Frame.KeyLightStrength = TerrainMoon->Intensity;
            }
            const float SkyLum = TerrainSkyLuminance(Frame.SunDirectionUE.Z, Frame.Overcast);
            const float DayF = FMath::SmoothStep(0.02f, 0.32f, Frame.Daylight);
            Frame.SkyZenithColor = FMath::Lerp(FVector3f(0.32f, 0.48f, 0.92f), FVector3f(0.48f, 0.72f, 1.12f), DayF) * SkyLum;
            Frame.SkyHorizonColor = FMath::Lerp(FVector3f(0.44f, 0.54f, 0.76f), FVector3f(0.76f, 0.86f, 0.96f), DayF) * SkyLum;
            Frame.SkyGroundColor = FMath::Lerp(FVector3f(0.14f, 0.16f, 0.22f), FVector3f(0.26f, 0.24f, 0.20f), DayF) * SkyLum;
        }
        else if (bEnd && EndKeyLight)
        {
            Frame.KeyLightDirectionUE = FVector3f(-EndKeyLight->GetForwardVector()).GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, 1.0f));
            const FLinearColor EndColor = EndKeyLight->GetLightColor();
            Frame.KeyLightColor = FVector3f(EndColor.R, EndColor.G, EndColor.B);
            Frame.KeyLightStrength = EndKeyLight->Intensity;
            Frame.EndAmbientColor = FVector3f(AmbientFloorColor.R, AmbientFloorColor.G, AmbientFloorColor.B);
        }
        else if (bNether)
        {
            if (TerrainFog)
            {
                const FLinearColor FogLum = TerrainFog->FogInscatteringLuminance;
                Frame.NetherFogColor = FVector3f(FMath::Max(FogLum.R, 0.04f), FMath::Max(FogLum.G, 0.015f), FMath::Max(FogLum.B, 0.015f));
            }
        }

        Frame.InWaterWeight = Environment->Medium == BridgeWire::ECameraMedium::Underwater ? 1.0f : 0.0f;
        Frame.InLavaWeight = Environment->Medium == BridgeWire::ECameraMedium::InLava ? 1.0f : 0.0f;
        if (Frame.bFloodfillEnabled && GlassLighting.IsEnabled())
        {
            // Keep the same source ownership with and without glass in the ray.
            // Otherwise removing the last pane changes the source's total power.
            NearLighting.VisitCoverage([&Frame](const FBridgeLightingLod::FNearLightSample& Near)
            {
                if (Near.Intensity <= 0.f) return;
                for (int32 X = 0; X < FMath::Max(1, int32(Near.MergedWidthX)); ++X)
                    for (int32 Z = 0; Z < FMath::Max(1, int32(Near.MergedWidthZ)); ++Z)
                        Frame.DirectEmitters.Add(Near.Block + FIntVector(X, 0, Z));
            });
        }
        // Projected shadows own their distance fade. Do not pay for a second voxel trace.
        Frame.bAllowSunGlassFilter = GlassLighting.UsesPhysical() && !GlassLighting.FiltersSun(TerrainSun);
        Frame.BlockAtlasTexture = AtlasAssets.Texture(int32(BridgeWire::ETerrainAtlas::Albedo));
        static const IConsoleVariable* WaterP2Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mc.Water.P2"));
        Frame.bHasWaterP2 = WaterP2Var && WaterP2Var->GetInt() != 0;
        Frame.SceneRevision = SceneState.Serial();
        Frame.FrameCounter = RasterGroup.NextFrameCounter();
    }

    RasterGroup.UpdateFrame(Frame);
}

void ABridgeViewer::ApplyLightFallback(UMaterialInstanceDynamic& Material, bool bUsesPackedLighting) const
{
    const bool bUsePackedLight = bUsesPackedLighting || !bHardwareSceneLighting;
    // When pure-raster 1-block deferred floodfill is active, opaque/masked dynamic materials
    // write GBuffer and receive colored floodfill directly. Zero out the legacy orange
    // FallbackBlockFill on those receivers to prevent double exposure and tint contamination,
    // while keeping it intact for translucent dynamic materials, particles, and terrain fallback.
    const bool bRasterFloodfill = !bHardwareSceneLighting &&
        BridgeRaster::IsPureRasterActive() && BridgeRaster::IsFloodfillEnabled();
    bool bDeferredDynamicBlockReceiver = false;
    if (bRasterFloodfill && !bUsesPackedLighting)
    {
        const UMaterialInterface* Parent = Material.Parent ? Material.Parent.Get() : Material.GetBaseMaterial();
        if (Parent)
        {
            const FName ParentName = Parent->GetFName();
            static const FName DynamicMasked(TEXT("M_McDynamicMasked"));
            static const FName DynamicHandMasked(TEXT("M_McDynamicHandMasked"));
            static const FName DynamicTextMasked(TEXT("M_McDynamicTextMasked"));
            static const FName DynamicHandTextMasked(TEXT("M_McDynamicHandTextMasked"));
            static const FName DynamicSubmergedItem(TEXT("M_McDynamicSubmergedItem"));
            bDeferredDynamicBlockReceiver =
                ParentName == DynamicMasked ||
                ParentName == DynamicHandMasked ||
                ParentName == DynamicTextMasked ||
                ParentName == DynamicHandTextMasked ||
                ParentName == DynamicSubmergedItem;
        }
    }
    const float EffectiveBlockFill = bDeferredDynamicBlockReceiver ? 0.0f : FallbackBlockFill;
    Material.SetScalarParameterValue(TEXT("FallbackBlockFill"), bUsePackedLight ? EffectiveBlockFill : 0.0f);
    Material.SetVectorParameterValue(TEXT("FallbackSkyFill"), bUsePackedLight ? FallbackSkyFill : FLinearColor::Black);
    Material.SetVectorParameterValue(TEXT("AmbientFloor"), AmbientFloorColor);
    Material.SetScalarParameterValue(TEXT("EmissiveBase"), EmissiveBaseLuminance);
    Material.SetScalarParameterValue(TEXT("EmissiveDayBoost"), EmissiveDayBoostLuminance);
}

void ABridgeViewer::BindLightingLodVolume(UVolumeTexture& Volume)
{
    BridgeEnvironmentMaterials::BindLightingLodVolume(TerrainMaterials, Volume);
}

void ABridgeViewer::FinishLightingLodFrame(float DeltaSeconds)
{
    const auto SampleRoof = [this](int32 X, int32 Z, int32& Roof)
    {
        uint8 Kind;
        return SamplePrecipColumn(X, Z, Roof, Kind);
    };
    const auto VisitNear = [this](FBridgeLightingLod::FNearVisitor Visit)
    {
        NearLighting.VisitCoverage(Visit);
    };
    const auto BindVolume = [this](UVolumeTexture& Volume) { BindLightingLodVolume(Volume); };
    const FBridgeLightingLod::FFrameInput Frame{*this, CameraPose.Position(),
        Environment ? TOptional<BridgeWire::EDimension>(Environment->Dimension) : TOptional<BridgeWire::EDimension>(),
        NearLighting.ActiveCount(), NearLighting.ShadowBlendCount(), CameraPose.Frames() > 0, bOptimizeNearBridge, SampleRoof, VisitNear, BindVolume};
    LightingLod->FinishFrame(Frame, DeltaSeconds);
}

void ABridgeViewer::UpdatePointLights()
{
    BridgeQuality::UpdateTravelLighting(CameraPose.Position(), SceneState.Serial());
    RefreshEnvironmentQuality();
    const bool bNetherModern = Environment.IsSet() && Environment->Dimension == BridgeWire::EDimension::Nether &&
        FBridgeNetherAtmosphere::IsEnabled();
    if (LavaLighting)
    {
        BridgeSessionPerf::Mark(TEXT("light_lava"));
        LavaLighting->Update(CameraPose.Position(), LightingLod.Get(), bNetherModern, WeatherSim.Climate.Clock());
        LavaLighting->UpdateEruptions(CameraPose.Position(), CameraPose.Forward(), LightingLod.Get(), WeatherSim.Climate.Clock(),
            TerrainMaterials.IsValidIndex(McTerrain::Lava) ? TerrainMaterials[McTerrain::Lava].Get() : nullptr,
            BridgeQuality::BlockLightScale() * (bNetherModern ? FBridgeNetherAtmosphere::EmissiveScale() : 1.f));
    }
    if (LumenTerrain)
    {
        BridgeSessionPerf::Mark(TEXT("light_lumen_proxy"));
        LumenTerrain->Update(CameraPose.Position(), BridgeQuality::SoftwareTracing() &&
            (BridgeQuality::LumenGiEnabled() || BridgeQuality::LumenReflectionsEnabled() || BridgeQuality::MegaLights()));
    }
    if (VoxelLighting)
    {
        BridgeSessionPerf::Mark(TEXT("light_voxel"));
        FBridgeVoxelFrame Frame;
        Frame.Scene = SceneState.Serial();
        Frame.Tier = BridgeQuality::VoxelGiTier();
        Frame.bTravel = BridgeQuality::TravelLimited();
        Frame.Roughness = BridgeQuality::VoxelReflectionRoughness();
        Frame.Emission = EmissiveBaseLuminance;
        Frame.FarSkyVisibility = FMath::Clamp(FMath::Min(ExposureSim.GetCaveOutdoorLighting(),
            1.f - ExposureSim.GetIndoorMetering()), 0.f, 1.f);
        const bool bOverworld = Environment && Environment->Dimension == BridgeWire::EDimension::Overworld;
        const bool bEnd = Environment && Environment->Dimension == BridgeWire::EDimension::End;
        if (bOverworld || bEnd)
        {
            const auto* Key = bEnd ? EndKeyLight.Get() :
                (TerrainSun->Intensity > TerrainMoon->Intensity ? TerrainSun.Get() : TerrainMoon.Get());
            const FVector Toward = -Key->GetForwardVector();
            Frame.ToSun = FVector3f(-Toward.Y, Toward.Z, Toward.X);
            const FLinearColor Flux = Key->GetLightColor() * (Key->IsVisible() ? Key->Intensity / UE_PI : 0.f);
            Frame.Sun = FVector3f(Flux.R, Flux.G, Flux.B);
            Frame.Sky = bEnd ? FVector3f(0.18f, 0.12f, 0.32f) :
                FVector3f(FallbackSkyFill.R, FallbackSkyFill.G, FallbackSkyFill.B);
        }
        VoxelLighting->Update(CameraPose.Position(), Frame, BridgeQuality::VoxelGiEnabled());
    }
    if (BridgeQuality::IsTraceRequested())
    {
        // Staged edits still display the previous complete terrain and can be captured.
        BridgeQuality::TraceFrame(Environment.IsSet() && CameraPose.Frames() > 0 && RegionOwner.SectionCount() > 0 &&
            NearTerrainQueue.PendingCount() == 0 && !NearTerrainQueue.HasJobs() && GlassLighting.PendingHandoffCount() == 0, SceneState.Serial(),
            Camera ? Camera->GetActorTransform() : FTransform::Identity,
            NearLighting.ActiveCount() + (LightingLod ? LightingLod->ActiveClusterCount() : 0));
    }
    const auto ReadCamera = [this]() -> const UCameraComponent* { return Camera ? Camera->GetCameraComponent() : nullptr; };
    const auto ReadAlbedo = [this]() { return AtlasAssets.Texture(int32(BridgeWire::ETerrainAtlas::Albedo)); };
    const auto ReadPbr = [this]() { return AtlasAssets.Texture(int32(BridgeWire::ETerrainAtlas::Pbr)); };
    BridgeSessionPerf::Mark(TEXT("light_select"));
    const FBridgeNearLighting::FSelectionInput Input{*this, CameraPose.Position(), CameraPose.Forward(),
        SceneState.Serial(), CameraPose.Frames(), bTrace, Environment ? TOptional<BridgeWire::EDimension>(Environment->Dimension) : TOptional<BridgeWire::EDimension>(),
        ReadCamera, SectionLights, ReadAlbedo, ReadPbr, LavaLighting.Get(), LightingLod.Get(), GlassLighting};
    NearLighting.Select(Input);
    BridgeSessionPerf::Mark(TEXT("light"));
}

void ABridgeViewer::TickPointLightFades(float DeltaSeconds)
{
    NearLighting.TickFades(DeltaSeconds, CameraPose.Position(), LightingLod.Get(), GlassLighting);
}

bool ABridgeViewer::ApplySectionGlass(BridgeWire::FReader Reader, int32 Size)
{
    if (Size < BridgeWire::SectionGlassHeaderBytes || Reader.U32() != SceneState.Serial())
    {
        return false;
    }
    const int32 X = Reader.I32();
    const int32 Y = Reader.I32();
    const int32 Z = Reader.I32();
    const FIntVector Section(X, Y, Z);
    const bool bDefer = NearTerrainQueue.HasEdit(Section);
    if (!IsSectionInWorld(Section) || !GlassLighting.Receive(Section, Reader, Size - 16, bDefer))
    {
        return false;
    }
    if (!bDefer && RasterGroup.HasFloodfill())
    {
        TArray<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes;
        GlassLighting.CopySectionVolumes(Section, GlassVolumes);
        RasterGroup.UpdateSectionGlass(Section, GlassVolumes);
    }
    return true;
}

void ABridgeViewer::UpdateGlassLighting()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_UpdateGlassLighting);
#if VOXGLINT_NATIVE_LIGHTS
    if (Camera && GlassLighting.NeedsUpdate())
        GlassLighting.Update(*this, Camera->GetActorLocation());
#else
    bool bUpdate = GlassLighting.NeedsUpdate();
#if MC_GLASS_RGB
    int32 EruptionShadows = 0;
    GlassLighting.ClusterShadowMaps = 0;
    GlassLighting.ClusterScreenEquivalents = 0;
    if (FBridgeGlassSun::LocalShadows() && Camera)
    {
        EruptionShadows = LavaLighting ? LavaLighting->EruptionShadowMapCount() : 0;
        if (LightingLod && LightingLod->ActiveClusterCount())
        {
            const UCameraComponent* View = Camera->GetCameraComponent();
            const double HalfWidth = FMath::Max(0.01, FMath::Tan(FMath::DegreesToRadians(View->FieldOfView * 0.5)));
            const double Aspect = FMath::Max(0.1f, View->AspectRatio);
            const double HalfHeight = HalfWidth / Aspect;
            const double SideScale = FMath::Sqrt(1.0 + HalfWidth * HalfWidth);
            const double TopScale = FMath::Sqrt(1.0 + HalfHeight * HalfHeight);
            const FTransform& CameraTransform = View->GetComponentTransform();
            double Coverage = 0.0;
            LightingLod->VisitClusterShadowMaps([&](const UPointLightComponent& Light)
            {
                const double Radius = Light.AttenuationRadius;
                const FVector Local = CameraTransform.InverseTransformPositionNoScale(Light.GetComponentLocation());
                const double Depth = Local.X;
                if (Depth <= -Radius || FMath::Abs(Local.Y) > Depth * HalfWidth + Radius * SideScale ||
                    FMath::Abs(Local.Z) > Depth * HalfHeight + Radius * TopScale) return;
                ++GlassLighting.ClusterShadowMaps;
                // Project the near side of the influence sphere. Keep a small
                // per-light allowance for page granularity at long distances.
                const double Fraction = Radius / (FMath::Max(1.0, Depth - Radius) * HalfWidth);
                Coverage += FMath::Clamp(Fraction * Fraction * Aspect, 0.02, 1.0);
            });
            GlassLighting.ClusterScreenEquivalents = FMath::CeilToInt(Coverage);
        }
        bUpdate |= NearLighting.ActiveCount() > 0 || ApiLights.HasActive() ||
            EruptionShadows > 0 || GlassLighting.ClusterShadowMaps > 0;
    }
    bUpdate |= GlassLighting.HasWindowSurfaces() && BridgeQuality::AutomaticWindowHitLighting() && FBridgeGlassSun::Enabled();
#endif
    if (!bUpdate || !Camera || !TerrainSun)
    {
        return;
    }
#if MC_GLASS_RGB
    const bool bPlanes = GlassLighting.ProjectionMode() == 3;
    GlassLighting.ProjectedApiLights.Reset();
    if (bPlanes || FBridgeGlassSun::DeepResolution() || FBridgeGlassSun::LocalShadows())
    {
        GlassLighting.ExtraGlassOrigins.Reset();
        GlassLighting.ExtraGlassRadii.Reset();
        GlassLighting.ExtraGlassShadows = EruptionShadows + ApiLights.AppendGlassOrigins(
            GlassLighting.ExtraGlassOrigins, &GlassLighting.ExtraGlassRadii,
            bPlanes ? &GlassLighting.ProjectedApiLights : nullptr);
    }
#endif
    NearLighting.UpdateGlassLighting(GlassLighting, *this, Camera->GetActorLocation(), *TerrainSun,
        TerrainAtmosphere, BridgeQuality::HardwareLighting());
#if MC_GLASS_RGB
    GlassLighting.UpdateLocalMotion(ApiLights.MovingLights());
#endif
#endif
}

bool ABridgeViewer::DecodeSectionLights(BridgeWire::FReader Reader, int32 Size, uint32 Scene,
    const FIntVector& Section, TArray<BridgeWire::FSectionLight>& OutLights)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_DecodeSectionLights);
    using namespace BridgeWire;
    if (Size < SectionLightsHeaderBytes || Reader.U32() != Scene ||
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
        const uint8 Level = EncodedLevel & 0x1f;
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
        FSectionLight& Source = Lights.Add_GetRef({Block, FColor(R, G, B), Level, Flags, bMaterial, {}, (EncodedLevel & 0x20) != 0});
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
    int32 LightCount = LavaLighting ? LavaLighting->TotalSourceCount() : 0;
    for (const auto& Pair : SectionLights)
    {
        LightCount += Pair.Value.Num();
    }
    const auto& State = *Environment;
    const auto Moisture = Wetness.GetLegacyMoisture();
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("SceneLighting scene=%u dimension=%u sunAngle=%.5f globalRain=%.3f thunder=%.3f localRain=%.3f localSnow=%.3f wetness=%.3f puddles=%.3f flash=%.3f moonPhase=%u medium=%u envEV=%.2f roof=%.2f expMode=%d expBias=%.1f localExp=%d precipChunks=%d bolts=%d lightSections=%d sources=%d active=%d pool=%d shadowBlends=%d. surfaceRain=%.3f wetHistory=%d puddleSteps=%llu activeFootsteps=%d. outdoorLighting=%.4f skylight=%.4f heightFog=%.4f. caveHitLighting=%d envClock=%.6f animationPaused=%d. nightVision=%.3f blindness=%.3f darkness=%.3f bossFog=%.3f heldLight=%u/%u/%u heldProxy=%d."),
        State.Scene, uint32(State.Dimension), State.SunAngle, State.GlobalRain, State.Thunder,
        State.LocalRain, State.LocalSnow, Moisture.Wetness, Moisture.Puddles, WeatherSim.Climate.SkyFlash(),
        uint32(State.MoonPhase), uint32(State.Medium), WeatherSim.EnvBaseEV, ExposureSim.GetUnderRoofBlend(),
        BridgeQuality::ExposureMode(), BridgeQuality::ExposureBias(), BridgeQuality::LocalExposureStrength(),
        PrecipitationColumns.Num(), WeatherPresentation.LightningCount(),
        SectionLights.Num(), LightCount, NearLighting.ActiveCount(), NearLighting.PoolCount(), NearLighting.ShadowBlendCount(),
        Wetness.RainRate(), Wetness.IsReady(), Wetness.StepCount(), Wetness.ImpactCount(),
        ExposureSim.GetCaveOutdoorLighting(), TerrainSkyLight->Intensity, TerrainAtmosphere->HeightFogContribution,
        BridgeQuality::CaveHitLightingActive(), WeatherSim.Climate.Clock(), IsEnvironmentClockPaused(State.Scene),
        State.NightVision, State.Blindness, State.Darkness, State.BossFog,
        State.HeldLightLevel, State.HeldLightSide, State.HeldLightKelvin, HeldLight && HeldLight->IsVisible());
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("DimensionLighting dimension=%u endKey=%d sky=%d fogHeight=%.0f lowerFog=%.4f volume=%d packed=%d ev=(%.2f,%.2f)"),
        uint32(State.Dimension), EndKeyLight->IsVisible(), TerrainSkyLight->IsVisible(), TerrainFog->GetComponentLocation().Z,
        TerrainFog->SecondFogData.FogDensity, TerrainFog->bEnableVolumetricFog, !bHardwareSceneLighting,
        ExposureSim.GetAutoBoundsEV().X, ExposureSim.GetAutoBoundsEV().Y);

    NearLighting.TraceBreakdown(Camera ? Camera->GetActorLocation() : FVector::ZeroVector,
        Camera ? Camera->GetActorForwardVector() : FVector::ForwardVector,
        LightingLod ? LightingLod->ActiveClusterCount() : 0, BridgeQuality::MegaLights());
    if (LavaLighting && !LavaLighting->IsEmpty())
    {
        const FLavaLightingStats LS = LavaLighting->GetStats();
        UE_LOG(LogMinecraftBridgeEnvironment, Display,
            TEXT("LavaHybrid mode=%d faces=%d clusters=%d (lake=%d pool=%d fall=%d stream=%d irreg=%d pocket=%d) cards=%d/%d proxyLights=%d lumenTerrainBoxes=%d"),
            FBridgeLavaLighting::IsHybridClusteringEnabled() ? 1 : 0, LS.SourceFaces, LS.Clusters,
            LS.Lakes, LS.Pools, LS.Waterfalls, LS.Streams, LS.Irregulars, LS.Pockets,
            LS.ActiveCards, LS.PooledCards, NearLighting.MergedLavaCount(),
            LumenTerrain ? LumenTerrain->ActiveInstanceCount() : 0);
    }
    if (State.Dimension == BridgeWire::EDimension::Nether)
    {
        const BridgeWire::ENetherBiome EffectiveBiome = NetherAtmosphere
            ? NetherAtmosphere->GetEffectiveBiome()
            : FBridgeNetherAtmosphere::ClassifyBiome(State.NetherBiome, State.FogRgb);
        UE_LOG(LogMinecraftBridgeEnvironment, Display,
            TEXT("NetherAtmosphere enabled=%d active=%d wireBiome=%u effectiveBiome=%s mergedLavaLights=%d fireRes=%.3f netherFlags=0x%x roofSky=%.3f emissiveScale=%.2f"),
            FBridgeNetherAtmosphere::IsEnabled(), NetherAtmosphere && NetherAtmosphere->IsActive(),
            uint32(State.NetherBiome), FBridgeNetherAtmosphere::BiomeName(EffectiveBiome),
            NearLighting.MergedLavaCount(),
            NetherAtmosphere ? NetherAtmosphere->GetFireResistance() : State.FireResistance,
            uint32(State.NetherFlags),
            NetherAtmosphere ? NetherAtmosphere->GetRoofSkyWeight() : 0.0f,
            FBridgeNetherAtmosphere::EmissiveScale());
    }
}
