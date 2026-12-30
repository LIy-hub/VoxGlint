#include "VoxGlintFabWeatherAdapter.h"

#include "BridgeDisplayEffect.h"
#include "BridgeWire.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/Texture2D.h"
#include "HAL/PlatformTime.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "NiagaraComponent.h"
#include "NiagaraDataInterfaceArrayFloat.h"
#include "NiagaraDataInterfaceArrayFunctionLibrary.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxGlintFabWeather, Log, All);

namespace
{
    enum EGridEffect { RainEffect, SnowEffect, DustEffect, DebrisEffect, DripEffect, SplashEffect, DropletEffect };

    const FName SpriteParameters[] = {TEXT("User.Rain Sprite Material"), TEXT("User.Snow Sprite Material"),
        TEXT("User.Dust Sprite Material"), TEXT("User.Wind Debris Sprite Material"), TEXT("User.VoxGlint Drip Material"),
        TEXT("User.VoxGlint Splash Crown"), TEXT("User.VoxGlint Splash Droplets")};
    const TCHAR* const GridMaterialNames[] = {TEXT("RainGrid"), TEXT("SnowGrid"), TEXT("DustGrid"), TEXT("DebrisGrid"),
        TEXT("DripGrid"), TEXT("SplashGrid"), TEXT("SplashDropletGrid")};
    const FName SpawnRate(TEXT("User.Spawn Rate"));
    const FName TargetOffset(TEXT("User.Target Offset"));
    const FName BoltSeed(TEXT("User.Bolt Seed"));
    const FName SplinePoints(TEXT("User.Spline Points"));
    const FName StartPositions(TEXT("User.Start Positions"));
    const FName DeathHeights(TEXT("User.Death Heights"));
    const FName WindForce(TEXT("User.Wind Force"));
    const FName SpriteColor(TEXT("User.Sprite Color Multiplier"));

    constexpr double SplashRadiusCm = 2400.0;
    constexpr double DripRadiusCm = 1800.0;
    constexpr int32 MaxActiveSplashes[] = {12, 12, 48, 56, 64};
    constexpr int32 MaxActiveDrips[] = {4, 4, 14, 17, 20};
    constexpr int32 MaxSplashesPerFrame[] = {4, 4, 10, 12, 14};
    constexpr int32 RainPaths[] = {1536, 1536, 3072, 3584, 4096};
    constexpr float RainRates[] = {2646.0f, 4032.0f, 11000.0f, 13000.0f, 15000.0f};

    template <typename T>
    T* LoadDerived(const TCHAR* Prefix, const TCHAR* Name)
    {
        const FString AssetName = FString(Prefix) + Name;
        const FString Path = FString::Printf(TEXT("/Game/UltraDynamicSky/VoxGlint/%s.%s"), *AssetName, *AssetName);
        return LoadObject<T>(nullptr, *Path, nullptr, LOAD_NoWarn);
    }

    bool HasParameter(const UNiagaraSystem& System, FName Name, const FNiagaraTypeDefinition& Type)
    {
        return System.GetExposedParameters().IndexOf(FNiagaraVariableBase(Type, Name)) != INDEX_NONE;
    }

    bool RequiresParameter(const UNiagaraSystem& System, FName Name, const FNiagaraTypeDefinition& Type)
    {
        const bool bFound = HasParameter(System, Name, Type);
        UE_CLOG(!bFound, LogVoxGlintFabWeather, Warning, TEXT("%s lacks the required %s (%s)."),
            *System.GetPathName(), *Name.ToString(), *Type.GetName());
        return bFound;
    }

    void SetRateNumber(UNiagaraComponent& Component, FName Parameter, float Value)
    {
        if (HasParameter(*Component.GetAsset(), Parameter, FNiagaraTypeDefinition::GetIntDef()))
        {
            Component.SetVariableInt(Parameter, FMath::RoundToInt(Value));
        }
        else if (HasParameter(*Component.GetAsset(), Parameter, FNiagaraTypeDefinition::GetFloatDef()))
        {
            Component.SetVariableFloat(Parameter, Value);
        }
    }

    void SetVisibilityAndActivity(UNiagaraComponent& Component, bool bVisible, bool bReset, bool bPaused)
    {
        if (!bVisible)
        {
            if (Component.IsActive())
            {
                Component.DeactivateImmediate();
            }
            Component.SetVisibility(false);
            return;
        }
        Component.SetVisibility(true);
        if (!Component.IsActive() || bReset)
        {
            Component.Activate(true);
        }
        if (Component.IsPaused() != bPaused)
        {
            Component.SetPaused(bPaused);
        }
    }

    void ConfigurePrecipitation(UNiagaraComponent& Component, UNiagaraSystem& System,
        EGridEffect Type, UMaterialInstanceDynamic& Material)
    {
        Component.SetAsset(&System);
        Component.SetVariableMaterial(SpriteParameters[Type], &Material);
        // The CPU path generator supplies trajectories. The grid material performs the roof cut.
        Component.SetEmitterEnable(TEXT("GPU_Collision"), false);
        Component.SetVariableBool(TEXT("User.Particle Collision Enabled"), false);
        Component.SetVariableBool(TEXT("User.Use Water Level"), false);
        Component.SetVariableBool(TEXT("User.Override Camera Transform"), true);
        Component.SetVariableFloat(TEXT("User.Custom Time Dilation"), 1.0f);
        Component.SetVariableFloat(TEXT("User.Alpha Scale Multiplier"), 1.0f);
        Component.SetVariableFloat(TEXT("User.Wind Velocity Scale"), 0.0f);
        if (Type == RainEffect)
        {
            Component.SetEmitterEnable(TEXT("GPU_Splash_Droplets"), false);
            Component.SetEmitterEnable(TEXT("GPU_Splashes"), false);
            Component.SetEmitterEnable(TEXT("GPU_Rain_Ripples"), false);
            Component.SetVariableFloat(TEXT("User.Splash Percentage"), 0.0f);
            Component.SetVariableBool(TEXT("User.Raindrop Decals"), false);
        }
        else if (Type == SnowEffect)
        {
            Component.SetEmitterEnable(TEXT("GPU_Stuck_Snow"), false);
            Component.SetVariableBool(TEXT("User.Stuck Snow Enabled"), false);
            Component.SetVariableBool(TEXT("User.Snow_Twirl"), true);
        }
        else
        {
            Component.SetVariableBool(TEXT("User.Stick Particles to Surface"), false);
            Component.SetVariableBool(TEXT("User.Using DF Collision"), false);
            Component.SetVariableFloat(TEXT("User.Splash Percentage"), 0.0f);
        }
    }

    FVector FrameWind(const FVoxGlintUdwFrame& Frame, double Minimum, double Maximum)
    {
        const double Speed = FMath::Lerp(Minimum, Maximum, double(Frame.WindStrength));
        return FVector(Frame.WindDirection.X * Speed, Frame.WindDirection.Y * Speed, 0.0);
    }

    FVector RainVelocity(const FVoxGlintUdwFrame& Frame)
    {
        return FrameWind(Frame, 90.0, 1150.0 + 450.0 * Frame.Thunder) -
            FVector(0.0, 0.0, 2400.0 + 180.0 * Frame.Thunder);
    }

    void BindGrid(const TArray<TObjectPtr<UMaterialInstanceDynamic>>& Materials, const FMinecraftPrecipitationGrid& Grid)
    {
        const double X = double(Grid.OriginXZ.Y) * BridgeWire::BlockSize;
        const double Y = -double(Grid.OriginXZ.X) * BridgeWire::BlockSize;
        const float HiX = float(X);
        const float HiY = float(Y);
        const FLinearColor Mapping(HiX, HiY, 1.0f / Grid.SizeInBlocks, 0.0f);
        const FLinearColor OriginLow(float(X - HiX), float(Y - HiY), 0.0f, 0.0f);
        for (UMaterialInstanceDynamic* Material : Materials)
        {
            Material->SetTextureParameterValue(TEXT("VoxGlintPrecipGrid"), Grid.Texture);
            Material->SetVectorParameterValue(TEXT("VoxGlintGridMapping"), Mapping);
            Material->SetVectorParameterValue(TEXT("VoxGlintGridOriginLow"), OriginLow);
        }
    }

    void UpdatePrecipitation(UNiagaraComponent& Component, const FVoxGlintUdwFrame& Frame,
        EGridEffect Type, float Amount, bool bCameraJump)
    {
        static constexpr float Rate[] = {0.0f, 2350.0f, 1680.0f, 265.0f};
        static constexpr double FallSpeed[] = {0.0, 470.0, 36.0, 24.0};
        static constexpr float TierDensity[] = {0.42f, 0.64f, 0.92f, 1.08f, 1.20f};
        static constexpr float TierDistance[] = {2300.0f, 3000.0f, 3600.0f, 4200.0f, 4800.0f};
        static constexpr float RainDistance[] = {2300.0f, 2800.0f, 3100.0f, 3450.0f, 3800.0f};
        static constexpr int32 SnowPaths[] = {768, 768, 1152, 1408, 1664};
        const float Density = Amount * Frame.PrecipitationScale;
        if (Density <= 0.012f)
        {
            SetVisibilityAndActivity(Component, false, false, false);
            return;
        }

        const bool bRain = Type == RainEffect;
        const bool bSnow = Type == SnowEffect;
        const bool bDust = Type == DustEffect;
        const int32 Tier = Frame.QualityTier;
        const float Range = bRain ? RainDistance[Tier] : TierDistance[Tier];
        const float RatePerSecond = bRain ? RainRates[Tier] * (1.0f + 0.34f * Frame.Thunder) :
            Rate[Type] * (bSnow && Tier >= 2 ? 1.20f * TierDensity[Tier] : TierDensity[Tier]);
        const float Day = FMath::SmoothStep(-0.16f, 0.62f, Frame.SunHeight);
        const float Exposure = FMath::Clamp(FMath::Exp2((Frame.EnvBaseEV - 8.25f) * 0.20f), 0.48f, 1.8f);
        const float Flash = FMath::Max(Frame.SkyFlash, Frame.LightningIntensity);
        const float MoonLit = 0.5f + 0.5f * FMath::Cos(Frame.MoonPhase * (UE_TWO_PI / 8.0f));
        const FLinearColor MoonTint = FMath::Lerp(FLinearColor(0.51f, 0.67f, 0.94f), FLinearColor(0.68f, 0.82f, 1.0f), MoonLit);
        const FLinearColor DayTint = FMath::Lerp(FLinearColor(0.90f, 0.95f, 1.0f), FLinearColor(1.0f, 0.76f, 0.52f), Frame.GoldenHour * (1.0f - Frame.Overcast * 0.75f));
        const FLinearColor Tint = bDust ? FLinearColor(1.0f, 0.69f, 0.42f) :
            FMath::Lerp(FMath::Lerp(MoonTint, DayTint, Day), FLinearColor(0.72f, 0.85f, 0.99f), bRain ? Frame.Thunder : 0.0f);
        const float Ambient = FMath::Lerp(0.55f, 1.7f, Day) * Exposure * (1.0f + 1.85f * Flash) *
            (1.0f + (bRain ? 0.26f * Frame.Thunder : 0.0f));

        Component.SetVariablePosition(TEXT("User.Custom Camera Position"), Frame.CameraTransform.GetLocation());
        Component.SetVariableVec3(TEXT("User.Custom Camera Forward"), Frame.CameraTransform.GetUnitAxis(EAxis::X));
        const FVector Velocity = bRain ? RainVelocity(Frame) : FrameWind(Frame, 55.0, 460.0) - FVector(0.0, 0.0, FallSpeed[Type]);
        Component.SetVariableVec3(TEXT("User.General Velocity"), Velocity);
        Component.SetVariableInt(TEXT("User.Particle Paths Count"), bRain ? RainPaths[Tier] : (bSnow ? SnowPaths[Tier] : 768));
        Component.SetVariableFloat(TEXT("User.Wind Gust Multiplier"), Frame.GustFactor);
        Component.SetVariableFloat(TEXT("User.Max Spawn Distance"), Range);
        Component.SetVariableFloat(TEXT("User.Alpha Scale Max Distance"), Range * 0.94f);
        Component.SetVariableFloat(TEXT("User.CPU Spawn Rate"), FMath::Max(260.0f, RatePerSecond * 0.42f));
        Component.SetVariableFloat(SpawnRate, RatePerSecond * Density);
        const float Alpha = bRain ? FMath::Clamp(Density * (0.48f + 0.10f * Frame.Thunder) + 0.27f, 0.0f, 0.93f) :
            FMath::Clamp(Density * 0.65f + 0.4f, 0.0f, 1.25f);
        Component.SetVariableFloat(TEXT("User.Sprite Alpha"), Alpha);
        Component.SetVariableVec3(SpriteColor, FVector(Tint.R, Tint.G, Tint.B));
        Component.SetVariableFloat(TEXT("User.Ambient Intensity"), Ambient);
        const float FogShare = bRain ? FMath::Lerp(0.34f, 0.49f, Frame.Thunder) : (bSnow ? 0.19f : (bDust ? 0.22f : 0.0f));
        Component.SetVariableFloat(TEXT("User.Fog Particle Percentage"), FogShare * Amount);
        Component.SetVariableFloat(TEXT("User.Fog Draw Distance"), bRain ? Range * 1.17f : Range);
        if (bRain)
        {
            Component.SetVariableFloat(TEXT("User.Wind Velocity Scale"), FMath::Lerp(0.35f, 0.50f, Frame.Thunder));
            Component.SetVariableFloat(TEXT("User.Motion Stretching"), FMath::Lerp(0.50f, 0.90f, Frame.WindStrength));
            Component.SetVariableFloat(TEXT("User.Sprite Scale"), FMath::Lerp(1.52f, 1.74f, Frame.Thunder));
            Component.SetVariableFloat(TEXT("User.Rain Sparkle"), 0.05f + Frame.GoldenHour * 0.13f + Flash * 0.24f);
            Component.SetVariableFloat(TEXT("User.Refraction Intensity"), FMath::Lerp(0.36f, 0.55f, Day));
        }
        else if (bSnow)
        {
            Component.SetVariableFloat(TEXT("User.Twirl Velocity"), FMath::Lerp(42.0f, 185.0f, Frame.WindStrength));
            Component.SetVariableFloat(TEXT("User.Refracted Light Intensity"), 0.26f * Ambient + 0.32f * Flash);
        }
        SetVisibilityAndActivity(Component, true, bCameraJump, Frame.bClockPaused);
    }

    FIntPoint BlockAt(const FVector& World)
    {
        return FIntPoint(FMath::FloorToInt32(-World.Y / BridgeWire::BlockSize), FMath::FloorToInt32(World.X / BridgeWire::BlockSize));
    }

    FVector SampleDisc(FRandomStream& Random, const FVector& Eye, double Radius)
    {
        const double Angle = 2.0 * PI * double(Random.FRand());
        const double Distance = FMath::Sqrt(double(Random.FRand())) * Radius;
        return Eye + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.0) * Distance;
    }

    void ClearEffects(TArray<TWeakObjectPtr<UNiagaraComponent>>& List)
    {
        for (const auto& Handle : List)
        {
            if (UNiagaraComponent* Effect = Handle.Get())
            {
                Effect->DestroyComponent();
            }
        }
        List.Reset();
    }

    void SetWindForce(UNiagaraComponent& Component, const FVoxGlintUdwFrame& Frame)
    {
        const FVector Force = FrameWind(Frame, 0.0, 300.0);
        const UNiagaraSystem& System = *Component.GetAsset();
        if (HasParameter(System, WindForce, FNiagaraTypeDefinition::GetVec3Def()))
        {
            Component.SetVariableVec3(WindForce, Force);
        }
        else if (HasParameter(System, WindForce, FNiagaraTypeDefinition::GetVec2Def()))
        {
            Component.SetVariableVec2(WindForce, FVector2D(Force.X, Force.Y));
        }
        Component.SetVariableFloat(TEXT("User.Wind Intensity"), Frame.WindStrength);
    }

    float SetScaledAssetFloat(UNiagaraComponent& Component, FName Name, float Scale, float Minimum = 0.0f)
    {
        const FNiagaraVariable Parameter(FNiagaraTypeDefinition::GetFloatDef(), Name);
        const auto& Parameters = Component.GetAsset()->GetExposedParameters();
        if (Parameters.IndexOf(Parameter) == INDEX_NONE)
        {
            return 0.0f;
        }
        const float FromAsset = Parameters.GetParameterValue<float>(Parameter);
        const float Value = FMath::Max(FromAsset, Minimum) * Scale;
        Component.SetVariableFloat(Name, Value);
        return Value;
    }

#if !UE_BUILD_SHIPPING
    bool IsTraceEnabled()
    {
        static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeTraceUDW"));
        return bEnabled;
    }
#endif
}

AVoxGlintFabWeatherAdapter::AVoxGlintFabWeatherAdapter()
{
    SetRootComponent(CreateDefaultSubobject<USceneComponent>(TEXT("WeatherRoot")));
    Rain = CreateDefaultSubobject<UNiagaraComponent>(TEXT("UdwRain"));
    Snow = CreateDefaultSubobject<UNiagaraComponent>(TEXT("UdwSnow"));
    Dust = CreateDefaultSubobject<UNiagaraComponent>(TEXT("UdwDust"));
    Debris = CreateDefaultSubobject<UNiagaraComponent>(TEXT("UdwDebris"));
    SheetLightning = CreateDefaultSubobject<UNiagaraComponent>(TEXT("UdwSheetLightning"));
    for (UNiagaraComponent* Effect : {Rain.Get(), Snow.Get(), Dust.Get(), Debris.Get(), SheetLightning.Get()})
    {
        Effect->SetupAttachment(GetRootComponent());
        Effect->SetAutoActivate(false);
        Effect->SetVisibility(false);
        Effect->SetAllowScalability(false);
    }
    SheetLightning->SetAbsolute(true, true, true);
}

bool AVoxGlintFabWeatherAdapter::InitializeMinecraftWeather_Implementation(UMinecraftWeatherSubsystem* Weather, AActor* ViewCamera)
{
    if (!Weather || !ViewCamera || !FApp::CanEverRender())
    {
        return false;
    }
    const FNiagaraTypeDefinition MaterialType(UMaterialInterface::StaticClass());
    const TCHAR* SystemNames[] = {TEXT("Rain"), TEXT("Snow"), TEXT("Dust"), TEXT("Debris")};
    UNiagaraSystem* PrecipitationSystems[UE_ARRAY_COUNT(SystemNames)]{};
    UNiagaraSystem* SheetSystem = LoadDerived<UNiagaraSystem>(TEXT("NS_VoxGlintUdw"), TEXT("SheetLightning"));
    Lightning = LoadDerived<UNiagaraSystem>(TEXT("NS_VoxGlintUdw"), TEXT("Lightning"));
    SplashSystem = LoadDerived<UNiagaraSystem>(TEXT("NS_VoxGlintUdw"), TEXT("Splash"));
    DripSystem = LoadDerived<UNiagaraSystem>(TEXT("NS_VoxGlintUdw"), TEXT("Drip"));
    auto* RainbowSource = LoadDerived<UMaterial>(TEXT("M_VoxGlintUdw"), TEXT("Rainbow"));
    // The same texture referenced and cooked by the generated SDR material.
    auto* RainbowGradient = LoadObject<UTexture2D>(nullptr,
        TEXT("/Game/UltraDynamicSky/Textures/Weather/Rainbow_gradient.Rainbow_gradient"));
    TargetCamera = ViewCamera->FindComponentByClass<UCameraComponent>();
    bool bReady = Lightning && SheetSystem && SplashSystem && DripSystem && TargetCamera.IsValid() &&
        RainbowGradient && RainbowSource && RainbowSource->MaterialDomain == MD_PostProcess;
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(SystemNames); ++Index)
    {
        auto* System = LoadDerived<UNiagaraSystem>(TEXT("NS_VoxGlintUdw"), SystemNames[Index]);
        PrecipitationSystems[Index] = System;
        bReady &= System && RequiresParameter(*System, SpriteParameters[Index], MaterialType) &&
            RequiresParameter(*System, SpawnRate, FNiagaraTypeDefinition::GetFloatDef());
    }
    for (const TCHAR* Name : GridMaterialNames)
    {
        auto* Material = LoadDerived<UMaterialInterface>(TEXT("M_VoxGlintUdw"), Name);
        bReady &= Material != nullptr;
        GridMaterials.Add(Material ? UMaterialInstanceDynamic::Create(Material, this) : nullptr);
    }
    bReady &= Lightning && RequiresParameter(*Lightning, TargetOffset, FNiagaraTypeDefinition::GetVec3Def()) &&
        RequiresParameter(*Lightning, BoltSeed, FNiagaraTypeDefinition::GetIntDef());
    bReady &= SheetSystem && RequiresParameter(*SheetSystem, SpawnRate, FNiagaraTypeDefinition::GetFloatDef()) &&
        RequiresParameter(*SheetSystem, TEXT("User.Use Custom Position"), FNiagaraTypeDefinition::GetBoolDef());
    bReady &= DripSystem && RequiresParameter(*DripSystem, SpriteParameters[DripEffect], MaterialType) &&
        RequiresParameter(*DripSystem, SplinePoints, FNiagaraTypeDefinition(UNiagaraDataInterfaceArrayPosition::StaticClass())) &&
        RequiresParameter(*DripSystem, DeathHeights, FNiagaraTypeDefinition(UNiagaraDataInterfaceArrayFloat::StaticClass()));
    bReady &= SplashSystem && RequiresParameter(*SplashSystem, SpriteParameters[SplashEffect], MaterialType) &&
        RequiresParameter(*SplashSystem, SpriteParameters[DropletEffect], MaterialType);
    if (!bReady)
    {
        UE_LOG(LogVoxGlintFabWeather, Warning,
            TEXT("Fab V10 weather assets are missing or incompatible. Run install_fab_uds_udw_suite.py or install_fab_weather_materials.py in the editor."));
        return false;
    }

    UNiagaraComponent* Components[] = {Rain.Get(), Snow.Get(), Dust.Get(), Debris.Get()};
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(Components); ++Index)
    {
        ConfigurePrecipitation(*Components[Index], *PrecipitationSystems[Index], EGridEffect(Index), *GridMaterials[Index]);
    }
    for (UNiagaraSystem* EventSystem : {Lightning.Get(), SheetSystem, SplashSystem.Get(), DripSystem.Get()})
    {
#if WITH_EDITOR
        EventSystem->WaitForCompilationComplete(true, false);
#endif
        EventSystem->PrecacheAssetPSOs();
    }
    SheetLightning->SetAsset(SheetSystem);
#if WITH_EDITORONLY_DATA
    SheetLightning->bWaitForCompilationOnActivate = true;
#endif
    SheetLightning->SetVariableBool(TEXT("User.Use Custom Position"), true);
    SheetLightning->SetVariableBool(TEXT("User.Hide with Local Cloud Coverage"), false);
    SheetLightning->SetVariableBool(TEXT("User.Force Rain Effect"), false);
    SheetLightning->SetVariableBool(TEXT("User.Allow Glow"), true);
    SheetLightning->SetVariableFloat(TEXT("User.Spawn Radius"), 0.0f);
    SheetLightning->SetVariableFloat(TEXT("User.Spawn Height"), 0.0f);
    RainbowMaterial = UBridgeDisplayEffect::Create(this, RainbowSource, RainbowGradient);
    WeatherSource = Weather;
    UE_LOG(LogVoxGlintFabWeather, Display, TEXT("Fab V10 UDW bound: grid rain, snow, dust, debris, dripping, splash, bolts, sheet lightning and rainbow."));
    return true;
}

bool AVoxGlintFabWeatherAdapter::SetRainbow(const FVector3f& SunDirection, float Weight)
{
    UCameraComponent* Camera = TargetCamera.Get();
    if (!Camera || !RainbowMaterial)
    {
        return false;
    }
    auto& Blendables = Camera->PostProcessSettings.WeightedBlendables.Array;
    const int32 Index = Blendables.IndexOfByPredicate([this](const FWeightedBlendable& Entry)
    {
        return Entry.Object == RainbowMaterial;
    });
    if (Weight <= 0.002f)
    {
        if (Index != INDEX_NONE)
        {
            Blendables.RemoveAt(Index);
        }
        return false;
    }
    const FVector3f Antisolar = -SunDirection.GetSafeNormal();
    RainbowMaterial->SetRainbow(Antisolar, Weight);
    if (Index == INDEX_NONE)
    {
        Blendables.Emplace(1.0f, RainbowMaterial.Get());
    }
    return true;
}

bool AVoxGlintFabWeatherAdapter::ApplyMinecraftWeather_Implementation(const FVoxGlintUdwFrame& Frame)
{
    const FVector Eye = Frame.CameraTransform.GetLocation();
    const bool bCameraJump = !bHasCameraLocation || FVector::DistSquared(LastCameraLocation, Eye) > FMath::Square(6000.0);
    if (bCameraJump || Frame.WeatherFade < 0.02f || Frame.bPhoto)
    {
        ClearEffects(ActiveBolts);
    }
    if (bCameraJump)
    {
        bHasSheetLocation = false;
    }
    SetActorLocation(Eye);
    LastCameraLocation = Eye;
    bHasCameraLocation = true;
    LastFrame = Frame;
    UpdateSheetLightning(Frame, bCameraJump);

    const float RainbowWeight = !Frame.CameraWeather.bCovered && Frame.WeatherFade > 0.01f ? Frame.Rainbow : 0.0f;
    [[maybe_unused]] const bool bShowRainbow = SetRainbow(Frame.SunDirection, RainbowWeight);

    const auto& Grid = Frame.PrecipitationGrid;
    const bool bHasGrid = Grid.bValid && Grid.Texture && Grid.SizeInBlocks > 0;
    const float BelowCloud = FMath::SmoothStep(0.0f, 11000.0f, Frame.CloudBaseCm - float(Eye.Z));
    const float GroundDistance = float(Eye.Z - Frame.CameraWeather.ColumnTopY * BridgeWire::BlockSize);
    const float DustHeight = 1.0f - FMath::SmoothStep(2800.0f, 12000.0f, GroundDistance);
    const float DebrisHeight = 1.0f - FMath::SmoothStep(1200.0f, 6000.0f, GroundDistance);
    const float Precip = bHasGrid ? Frame.Overcast * Frame.WeatherFade * BelowCloud : 0.0f;
    if (bHasGrid && Frame.PrecipitationScale > 0.001f &&
        (BoundGridTexture.Get() != Grid.Texture.Get() || BoundGridOrigin != Grid.OriginXZ || BoundGridSize != Grid.SizeInBlocks))
    {
        BindGrid(GridMaterials, Grid);
        BoundGridTexture = Grid.Texture.Get();
        BoundGridOrigin = Grid.OriginXZ;
        BoundGridSize = Grid.SizeInBlocks;
    }
    if (Precip > 0.03f && Frame.PrecipitationScale > 0.001f && (bCameraJump || (SearchColumnsIn -= Frame.DeltaSeconds) <= 0.0f))
    {
        SearchColumnsIn = 0.27f;
        bRainColumns = bSnowColumns = false;
        if (const UMinecraftWeatherSubsystem* Weather = WeatherSource.Get())
        {
            const FIntPoint Center = BlockAt(Eye);
            const int32 Radius = Frame.QualityTier >= 3 ? 49 : 37;
            const uint8 Mask = Weather->GetNearbyPrecipitationMask(Center, Radius);
            bRainColumns = (Mask & 1u) != 0;
            bSnowColumns = (Mask & 2u) != 0;
        }
    }
    else if (Precip <= 0.03f || Frame.PrecipitationScale <= 0.001f)
    {
        SearchColumnsIn = 0.0f;
        bRainColumns = bSnowColumns = false;
    }

    if (bRainColumns)
    {
        const FVector Velocity = RainVelocity(Frame);
        GridMaterials[RainEffect]->SetVectorParameterValue(TEXT("VoxGlintRainSlope"),
            FLinearColor(float(Velocity.X / -Velocity.Z), float(Velocity.Y / -Velocity.Z), 0.0f, 0.0f));
    }
    UpdatePrecipitation(*Rain, Frame, RainEffect, bRainColumns ? Precip : 0.0f, bCameraJump);
    UpdatePrecipitation(*Snow, Frame, SnowEffect, bSnowColumns ? Precip : 0.0f, bCameraJump);
    UpdatePrecipitation(*Dust, Frame, DustEffect, bHasGrid ? Frame.Dust * DustHeight : 0.0f, bCameraJump);
    UpdatePrecipitation(*Debris, Frame, DebrisEffect, bHasGrid ? Frame.Debris * DebrisHeight : 0.0f, bCameraJump);
    UpdateSurfaceEffects(Frame, bCameraJump, BelowCloud);

#if !UE_BUILD_SHIPPING
    if (IsTraceEnabled() && FPlatformTime::Seconds() >= NextDiagnostic)
    {
        NextDiagnostic = FPlatformTime::Seconds() + 0.25;
        const FVector Velocity = RainVelocity(Frame);
        const double RainTilt = Rain->IsActive() ? FMath::RadiansToDegrees(FMath::Atan2(Velocity.Size2D(), -Velocity.Z)) : 0.0;
        UE_LOG(LogVoxGlintFabWeather, Display,
            TEXT("Fab UDW frame scene=%lld time=%.3f grid=%d covered=%d rainActive=%d snowActive=%d dustActive=%d debrisActive=%d rainbow=%d rainbowStrength=%.3f sheet=%d splashes=%d drips=%d waterSkips=%d roofSkips=%d rainTilt=%.1f rainPaths=%d"),
            Frame.Weather.SceneSerial, Frame.Weather.GameTimeSeconds, bHasGrid, Frame.CameraWeather.bCovered,
            Rain->IsActive(), Snow->IsActive(), Dust->IsActive(), Debris->IsActive(), bShowRainbow, Frame.Rainbow, bSheetWasPresented,
            SplashSpawns, DripSpawns, WaterSkips, RoofSkips, RainTilt, Rain->IsActive() ? RainPaths[Frame.QualityTier] : 0);
        SplashSpawns = DripSpawns = WaterSkips = RoofSkips = 0;
        bSheetWasPresented = false;
    }
#endif
    return bHasGrid;
}

bool AVoxGlintFabWeatherAdapter::SpawnSplash(const FVector& Location, float Strength)
{
    UNiagaraComponent* Effect = UNiagaraFunctionLibrary::SpawnSystemAtLocation(this, SplashSystem, Location,
        FRotator::ZeroRotator, FVector(Strength), false, false, ENCPoolMethod::None, false);
    if (!Effect)
    {
        return false;
    }
    Effect->SetVariableMaterial(SpriteParameters[SplashEffect], GridMaterials[SplashEffect]);
    Effect->SetVariableMaterial(SpriteParameters[DropletEffect], GridMaterials[DropletEffect]);
    Effect->Activate(true);
    ActiveSplashes.Add({Effect, 0.31f});
    return true;
}

bool AVoxGlintFabWeatherAdapter::SpawnDrip(const FVector& Location, const FVector& Span, float FloorCm, float Strength)
{
    UNiagaraComponent* Effect = UNiagaraFunctionLibrary::SpawnSystemAtLocation(this, DripSystem, Location,
        FRotator::ZeroRotator, FVector::OneVector, false, false, ENCPoolMethod::None, false);
    if (!Effect)
    {
        return false;
    }
    const TArray<FVector> Curve{Location - Span, Location + Span};
    UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayPosition(Effect, SplinePoints, Curve);
    if (HasParameter(*DripSystem, StartPositions, FNiagaraTypeDefinition(UNiagaraDataInterfaceArrayPosition::StaticClass())))
    {
        UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayPosition(Effect, StartPositions, Curve);
    }
    UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayFloat(Effect, DeathHeights, TArray<float>{FloorCm, FloorCm});
    Effect->SetVariableMaterial(SpriteParameters[DripEffect], GridMaterials[DripEffect]);
    SetRateNumber(*Effect, TEXT("User.Collision Point Count"), 2.0f);
    SetRateNumber(*Effect, TEXT("User.Constant Spawn Count"), FMath::Lerp(3.0f, 13.0f, Strength));
    SetRateNumber(*Effect, TEXT("User.Raining Spawn Count"), 0.0f);
    SetRateNumber(*Effect, TEXT("User.Wet Spawn Count"), 0.0f);
    Effect->SetVariableFloat(TEXT("User.Spline Radius"), 2.0f);
    Effect->SetVariableFloat(TEXT("User.Drop Scale"), FMath::Lerp(0.48f, 1.05f, Strength));
    Effect->SetVariableFloat(TEXT("User.Sprite Scale"), 1.15f);
    Effect->SetVariableFloat(TEXT("User.Splash Percentage"), 0.0f);
    Effect->Activate(true);
    ActiveDrips.Add({Effect, 1.0f});
    return true;
}

void AVoxGlintFabWeatherAdapter::UpdateSurfaceEffects(const FVoxGlintUdwFrame& Frame, bool bCameraJump, float BelowCloud)
{
    const UMinecraftWeatherSubsystem* Weather = WeatherSource.Get();
    const bool bValidGrid = Weather && Frame.PrecipitationGrid.bValid && Frame.PrecipitationGrid.Texture;
    const float RainAmount = Frame.Overcast * Frame.WeatherFade;
    const float Scale = Frame.PrecipitationScale * Frame.WeatherFade;
    const bool bAllowed = bValidGrid && !Frame.CameraWeather.bCovered && Scale > 0.001f && BelowCloud > 0.01f && !Frame.bPhoto;
    if (bCameraJump || !bAllowed)
    {
        ClearSurfaceEffects();
    }
    if (!bAllowed)
    {
#if !UE_BUILD_SHIPPING
        if (Frame.CameraWeather.bCovered)
        {
            ++RoofSkips;
        }
#endif
        return;
    }

    const auto Expired = [&Frame](FTimedSurfaceEffect& Surface)
    {
        UNiagaraComponent* Effect = Surface.Effect.Get();
        if (!Effect)
        {
            return true;
        }
        Surface.Remaining -= Frame.DeltaSeconds;
        if (Surface.Remaining <= 0.0f)
        {
            Effect->DestroyComponent();
            return true;
        }
        if (Effect->IsPaused() != Frame.bClockPaused)
        {
            Effect->SetPaused(Frame.bClockPaused);
        }
        return false;
    };
    ActiveSplashes.RemoveAllSwap(Expired);
    ActiveDrips.RemoveAllSwap(Expired);
    if (Frame.bClockPaused)
    {
        return;
    }

    const FVector Eye = Frame.CameraTransform.GetLocation();
    const float Intensity = FMath::SmoothStep(0.03f, 0.9f, RainAmount);
    const int32 Tier = Frame.QualityTier;
    const double SplashRange = Tier >= 2 ? 1800.0 : SplashRadiusCm;
    const float GustSplashes = Tier >= 2 ? FMath::Lerp(4.0f, 5.0f, Frame.Thunder) : 1.0f;
    SplashCarry += bRainColumns ? (10.0f + 3.0f * Tier) * GustSplashes * Scale * Intensity * Frame.DeltaSeconds : 0.0f;
    const int32 RequestedSplashes = FMath::FloorToInt32(SplashCarry);
    SplashCarry -= RequestedSplashes;
    const int32 Splashes = FMath::Min3(RequestedSplashes, MaxSplashesPerFrame[Tier],
        FMath::Max(0, MaxActiveSplashes[Tier] - ActiveSplashes.Num()));
    for (int32 Index = 0; Index < Splashes; ++Index)
    {
        for (int32 Attempt = 0; Attempt < 5; ++Attempt)
        {
            FVector Location = SampleDisc(SurfaceRandom, Eye, SplashRange) + FrameWind(Frame, 0.0, 300.0);
            int32 Top = 0;
            bool bWater = false;
            EMinecraftPrecipitation Type;
            if (!Weather->SampleWeatherSurfaceColumn(BlockAt(Location), Top, Type, bWater) || Type != EMinecraftPrecipitation::Rain)
            {
                continue;
            }
            if (bWater)
            {
#if !UE_BUILD_SHIPPING
                ++WaterSkips;
#endif
                continue;
            }
            Location.Z = double(Top) * BridgeWire::BlockSize + 1.0;
            if (FVector::DistSquared(Eye, Location) > FMath::Square(SplashRange) || Location.Z > Eye.Z + 580.0)
            {
                continue;
            }
            const float Size = SurfaceRandom.FRandRange(0.80f, 1.18f) * (1.0f + 0.14f * Frame.Thunder);
            if (SpawnSplash(Location, Size))
            {
#if !UE_BUILD_SHIPPING
                ++SplashSpawns;
#endif
                break;
            }
        }
    }

    const float DripStrength = FMath::Max(Intensity, Frame.RecentRainEnergy *
        (1.0f - FMath::SmoothStep(14.0f, 30.0f, Frame.TimeSinceRainStop))) * (0.66f + 0.34f * Frame.Climate.Humid);
    if (DripStrength <= 0.10f || (DripAttemptIn -= Frame.DeltaSeconds) > 0.0f || ActiveDrips.Num() >= MaxActiveDrips[Tier])
    {
        return;
    }
    DripAttemptIn = FMath::Lerp(0.64f, Tier >= 2 ? 1.0f / MaxActiveDrips[Tier] : 0.17f, DripStrength);
    const FIntPoint Neighbors[] = {FIntPoint(1, 0), FIntPoint(-1, 0), FIntPoint(0, 1), FIntPoint(0, -1)};
    for (int32 Attempt = 0; Attempt < 22; ++Attempt)
    {
        const FIntPoint Block = BlockAt(SampleDisc(SurfaceRandom, Eye, DripRadiusCm));
        int32 Top = 0;
        bool bOpenWater = false;
        EMinecraftPrecipitation Type;
        if (!Weather->SampleWeatherSurfaceColumn(Block, Top, Type, bOpenWater) || Type != EMinecraftPrecipitation::Rain || bOpenWater)
        {
            continue;
        }
        const double TopCm = double(Top) * BridgeWire::BlockSize;
        if (TopCm < Eye.Z - 90.0 || TopCm > Eye.Z + 1000.0)
        {
            continue;
        }
        for (int32 Neighbor = 0; Neighbor < UE_ARRAY_COUNT(Neighbors); ++Neighbor)
        {
            const FIntPoint Offset = Neighbors[(Neighbor + Attempt) % UE_ARRAY_COUNT(Neighbors)];
            int32 Lower = 0;
            EMinecraftPrecipitation LowerType;
            bool bLowerWater = false;
            if (!Weather->SampleWeatherSurfaceColumn(Block + Offset, Lower, LowerType, bLowerWater) || Top - Lower < 2)
            {
                continue;
            }
            const FVector EdgeDirection(Offset.Y, -Offset.X, 0.0);
            const FVector At = BridgeWire::ToUnreal(Block.X + 0.5, Top, Block.Y + 0.5) * BridgeWire::BlockSize + EdgeDirection * 59.0;
            const FVector Span = FVector::CrossProduct(FVector::UpVector, EdgeDirection) * 29.0;
            if (SpawnDrip(At, Span, float(Lower * BridgeWire::BlockSize), DripStrength))
            {
#if !UE_BUILD_SHIPPING
                ++DripSpawns;
#endif
                return;
            }
        }
    }
}

void AVoxGlintFabWeatherAdapter::UpdateSheetLightning(const FVoxGlintUdwFrame& Frame, bool bCameraJump)
{
    if (bCameraJump || Frame.WeatherFade < 0.02f || Frame.bPhoto)
    {
        SheetTimeLeft = 0.0f;
        SetVisibilityAndActivity(*SheetLightning, false, false, false);
        return;
    }
    const bool bNew = Frame.bSheetLightning && Frame.LightningIntensity > 0.0f && !Frame.bClockPaused &&
        (!bHasSheetLocation || FVector::DistSquared2D(LastSheetLocation, Frame.LightningLocation) > FMath::Square(10.0));
    if (bNew)
    {
        LastSheetLocation = Frame.LightningLocation;
        bHasSheetLocation = true;
        SheetTimeLeft = 0.55f;
        SheetLightning->SetWorldLocation(Frame.LightningLocation);
        SheetLightning->SetSystemFixedBounds(FBox(FVector(-50000.0), FVector(50000.0)));
        const float Exposure = FMath::SmoothStep(3.0f, 11.2f, Frame.EnvBaseEV);
        SetScaledAssetFloat(*SheetLightning, TEXT("User.Daytime Intensity"), FMath::Lerp(1.0f, 1.5f, Exposure), 1.0f);
        SetScaledAssetFloat(*SheetLightning, TEXT("User.Nighttime Intensity"), 0.84f, 1.0f);
        SetScaledAssetFloat(*SheetLightning, TEXT("User.Intensity Scale"), Frame.LightningIntensity, 1.0f);
        SetScaledAssetFloat(*SheetLightning, TEXT("User.Card Scale"), 1.0f);
        SetScaledAssetFloat(*SheetLightning, TEXT("User.Lifetime Scale"), 0.85f, 1.0f);
        SheetLightning->SetVariableFloat(SpawnRate, 28.0f);
        SetVisibilityAndActivity(*SheetLightning, true, true, false);
        bSheetWasPresented = SheetLightning->IsActive();
#if !UE_BUILD_SHIPPING
        UE_CLOG(IsTraceEnabled(), LogVoxGlintFabWeather, Display,
            TEXT("Fab UDW sheet scene=%lld time=%.3f active=%d pos=(%.3f,%.3f,%.3f) intensity=%.3f"),
            Frame.Weather.SceneSerial, Frame.Weather.GameTimeSeconds, bSheetWasPresented,
            Frame.LightningLocation.X, Frame.LightningLocation.Y, Frame.LightningLocation.Z, Frame.LightningIntensity);
#endif
    }
    else if (SheetTimeLeft > 0.0f)
    {
        SheetTimeLeft -= Frame.DeltaSeconds;
        SheetLightning->SetVariableFloat(SpawnRate, SheetTimeLeft > 0.47f ? 28.0f : 0.0f);
        SetVisibilityAndActivity(*SheetLightning, SheetTimeLeft > 0.0f, false, Frame.bClockPaused);
    }
}

bool AVoxGlintFabWeatherAdapter::RenderMinecraftLightning_Implementation(const FMinecraftLightningEvent& Event)
{
    if (!Lightning || LastFrame.bPhoto || LastFrame.WeatherFade < 0.02f)
    {
        return false;
    }
    const FVector Impact = Event.WorldLocation;
    const FVector Root(Impact.X, Impact.Y, FMath::Max(double(LastFrame.CloudBaseCm), Impact.Z + 5000.0));
    UNiagaraComponent* Bolt = UNiagaraFunctionLibrary::SpawnSystemAtLocation(this, Lightning, Root,
        FRotator::ZeroRotator, FVector::OneVector, true, false, ENCPoolMethod::None, false);
    if (!Bolt)
    {
        return false;
    }
#if WITH_EDITORONLY_DATA
    Bolt->bWaitForCompilationOnActivate = true;
#endif
    const float Exposure = FMath::SmoothStep(3.0f, 11.2f, LastFrame.EnvBaseEV);
    const FVector Path = Impact - Root;
    Bolt->SetSystemFixedBounds(FBox(FVector(-42000.0, -42000.0, Path.Z - 4000.0), FVector(42000.0, 42000.0, 4000.0)));
    Bolt->SetVariableVec3(TargetOffset, Path);
    Bolt->SetVariableInt(BoltSeed, int32(Event.Seed));
    Bolt->SetVariableFloat(TEXT("User.Sun Z"), LastFrame.SunHeight);
    [[maybe_unused]] const float Thickness = SetScaledAssetFloat(*Bolt, TEXT("User.Bolt Thickness"), FMath::Lerp(1.18f, 1.42f, LastFrame.Thunder));
    SetScaledAssetFloat(*Bolt, TEXT("User.Daytime Intensity"), FMath::Lerp(2.2f, 4.2f, Exposure), 1.0f);
    SetScaledAssetFloat(*Bolt, TEXT("User.Nighttime Intensity"), 1.0f, 1.0f);
    SetScaledAssetFloat(*Bolt, TEXT("User.Intensity Scale"), FMath::Lerp(3.2f, 5.5f, Exposure) * LastFrame.WeatherFade, 1.0f);
    Bolt->SetVariableBool(TEXT("User.Use Rays"), true);
    Bolt->SetVariableBool(TEXT("User.Allow Impact"), false);
    Bolt->SetVariableBool(TEXT("User.Force Rain Effect"), false);
    Bolt->SetVariableBool(TEXT("User.Path Tracer"), false);
    SetWindForce(*Bolt, LastFrame);
    Bolt->Activate(true);
#if !UE_BUILD_SHIPPING
    static const bool bCaptureBoltFrames = FParse::Param(FCommandLine::Get(), TEXT("BridgeCaptureBoltFrames"));
    if (bCaptureBoltFrames && GIsDumpingMovie == 0)
    {
        GIsDumpingMovie = 24;
    }
    UE_CLOG(IsTraceEnabled(), LogVoxGlintFabWeather, Display,
        TEXT("Fab UDW bolt scene=%lld entity=%lld active=%d originZ=%.2f impactZ=%.2f thickness=%.3f"),
        Event.SceneSerial, Event.EntityId, Bolt->IsActive(), Root.Z, Impact.Z, Thickness);
#endif

    ActiveBolts.RemoveAllSwap([](const auto& Existing) { return !Existing.IsValid(); });
    ActiveBolts.Add(Bolt);
    return true;
}

void AVoxGlintFabWeatherAdapter::ClearSurfaceEffects()
{
    for (auto* Active : {&ActiveSplashes, &ActiveDrips})
    {
        for (const FTimedSurfaceEffect& Surface : *Active)
        {
            if (UNiagaraComponent* Effect = Surface.Effect.Get())
            {
                Effect->DestroyComponent();
            }
        }
        Active->Reset();
    }
    SplashCarry = 0.0f;
    DripAttemptIn = 0.0f;
}

void AVoxGlintFabWeatherAdapter::EndPlay(const EEndPlayReason::Type Reason)
{
    ClearEffects(ActiveBolts);
    ClearSurfaceEffects();
    for (UNiagaraComponent* Effect : {Rain.Get(), Snow.Get(), Dust.Get(), Debris.Get(), SheetLightning.Get()})
    {
        SetVisibilityAndActivity(*Effect, false, false, false);
    }
    SetRainbow(FVector3f::ZeroVector, 0.0f);
    Super::EndPlay(Reason);
}
