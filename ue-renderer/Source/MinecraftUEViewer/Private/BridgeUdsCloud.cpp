#include "BridgeUdsCloud.h"

#include "BridgeAtmosphereBus.h"
#include "BridgeQuality.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Components/PostProcessComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "MaterialCachedData.h"
#include "MaterialShared.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "SceneInterface.h"
#include "ShaderPlatformCachedIniValue.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxGlintCloud, Log, All);

namespace
{
    TAutoConsoleVariable<int32> CVarCloudBackend(TEXT("r.VoxGlint.CloudBackend"), 0,
        TEXT("VoxGlint cloud backend. 0 = Default; 1 = UDS if a compatible cloud material is available."));

    constexpr TCHAR ConfigSection[] = TEXT("VoxGlint.UDSCloud");
    constexpr TCHAR AssetRoot[] = TEXT("/Game/UltraDynamicSky");
    constexpr TCHAR FabDefault[] = TEXT("/Game/UltraDynamicSky/Materials/Material_Instances/Volumetric_Clouds_default.Volumetric_Clouds_default");
    constexpr TCHAR FabCollection[] = TEXT("/Game/UltraDynamicSky/Materials/Material_Functions/UDS_VolumetricClouds_MPC.UDS_VolumetricClouds_MPC");
    constexpr TCHAR CloudSingle[] = TEXT("/Game/UltraDynamicSky/VoxGlint/MI_VoxGlintUdsClouds.MI_VoxGlintUdsClouds");
    constexpr TCHAR CloudDouble[] = TEXT("/Game/UltraDynamicSky/VoxGlint/MI_VoxGlintUdsClouds_2L.MI_VoxGlintUdsClouds_2L");
    constexpr TCHAR FogSingle[] = TEXT("/Game/UltraDynamicSky/VoxGlint/MI_VoxGlintUdsCloudFog.MI_VoxGlintUdsCloudFog");
    constexpr TCHAR FogDouble[] = TEXT("/Game/UltraDynamicSky/VoxGlint/MI_VoxGlintUdsCloudFog_2L.MI_VoxGlintUdsCloudFog_2L");
    constexpr TCHAR LightRaysPath[] = TEXT("/Game/UltraDynamicSky/VoxGlint/NS_VoxGlintUdsCloudLightRays.NS_VoxGlintUdsCloudLightRays");
    constexpr float CmPerKm = 100000.0f;

    const FName RayColor(TEXT("User.Light Color"));
    const FName RayCloudHeight(TEXT("User.Cloud Height"));
    const FName RayCloudThickness(TEXT("User.Cloud Layer Thickness"));
    const FName RayCoverage(TEXT("User.Cloud Coverage Factor"));
    const FName RayGridSpacing(TEXT("User.Grid Distance"));
    const FName RayDistance(TEXT("User.Max Distance"));

    struct FCloudQuality
    {
        float ViewSamples;
        float ReflectionSamples;
        float ShadowViewSamples;
        float TraceKm;
        float ShadowTraceKm;
    };

    // The component scales are still bounded by the renderer's per-tier sample budgets.
    constexpr FCloudQuality CloudQuality[] = {
        {0.00f, 0.00f, 0.00f,   0.0f,  0.0f},
        {0.75f, 0.35f, 0.60f,  65.0f, 15.0f},
        {1.25f, 0.55f, 1.00f,  85.0f,  8.0f},
        {2.25f, 0.85f, 2.20f, 150.0f, 10.0f},
        {3.00f, 1.00f, 2.80f, 190.0f, 10.0f},
    };

    struct FCloudOptics
    {
        FLinearColor Albedo;
        float Extinction;
        float PhaseG;
        float PhaseG2;
        float PhaseBlend;
        float MultiScatter;
        float MultiOcclusion;
        float Erosion;
        float HighFrequency;
        float FloorVariation;
    };

    constexpr FCloudOptics Fair{{0.93f, 0.94f, 0.96f}, 1.02f, 0.81f, -0.25f, 0.72f, 0.85f, 0.48f, 1.20f, 0.31f,  0.15f};
    constexpr FCloudOptics Golden{{0.96f, 0.94f, 0.91f}, 1.03f, 0.85f, -0.18f, 0.78f, 0.84f, 0.49f, 1.18f, 0.30f, 0.20f};
    constexpr FCloudOptics Overcast{{0.66f, 0.70f, 0.76f}, 1.25f, 0.56f, -0.10f, 0.55f, 0.69f, 0.59f, 1.16f, 0.32f, 0.68f};
    constexpr FCloudOptics Storm{{0.58f, 0.63f, 0.70f}, 1.58f, 0.32f, -0.05f, 0.48f, 0.49f, 0.84f, 1.20f, 0.38f, 0.68f};

    bool SupportsClouds(const UWorld& World)
    {
        if (!FApp::CanEverRender() || !World.Scene || World.GetFeatureLevel() < ERHIFeatureLevel::SM5)
        {
            return false;
        }
        static FShaderPlatformCachedIniValue<int32> Support(TEXT("r.VolumetricCloud.Support"));
        return Support.Get(World.Scene->GetShaderPlatform()) > 0;
    }

    bool HasCompleteCloudShaders(const UMaterialInterface& Material, EShaderPlatform Platform)
    {
        const FMaterialResource* Resource = Material.GetMaterialResource(Platform);
        return Resource && Resource->GetGameThreadShaderMap() && Resource->IsGameThreadShaderMapComplete();
    }

    FString ReadSetting(const TCHAR* Key, const TCHAR* Default = TEXT(""))
    {
        FString Value(Default);
        GConfig->GetString(ConfigSection, Key, Value, GEngineIni);
        return Value.TrimStartAndEnd();
    }

    float ReadFiniteFloat(const TCHAR* Key, float Default)
    {
        float Value = Default;
        GConfig->GetFloat(ConfigSection, Key, Value, GEngineIni);
        return FMath::IsFinite(Value) ? Value : Default;
    }

    template <class T>
    T* LoadOptionalAsset(const FSoftObjectPath& Path)
    {
        return !Path.IsNull() && FPackageName::DoesPackageExist(Path.GetLongPackageName()) ? Cast<T>(Path.TryLoad()) : nullptr;
    }

    UMaterialInstanceConstant* LoadCloudSource(const FSoftObjectPath& Path)
    {
        auto* Source = LoadOptionalAsset<UMaterialInstanceConstant>(Path);
        UMaterial* Base = Source ? Source->GetMaterial() : nullptr;
        if (!Base || Base->MaterialDomain != MD_Volume || !Source->GetUsageByFlag(MATUSAGE_VolumetricCloud))
        {
            UE_LOG(LogVoxGlintCloud, Warning,
                TEXT("UDS volume unavailable: %s must be a material instance in the Volume domain with Volumetric Cloud usage."),
                *Path.ToString());
            return nullptr;
        }
        Source->EnsureIsComplete();
        return Source;
    }

    FSoftObjectPath ResolveMaterialPath()
    {
        const FString ConfiguredPath = ReadSetting(TEXT("Material"));
        if (!ConfiguredPath.IsEmpty())
        {
            return FSoftObjectPath(ConfiguredPath);
        }

        IAssetRegistry& Registry = IAssetRegistry::GetChecked();
#if WITH_EDITOR
        Registry.ScanPathsSynchronous({AssetRoot});
#endif
        TArray<FAssetData> Assets;
        Registry.GetAssetsByPath(FName(AssetRoot), Assets, true);
        FSoftObjectPath Result;
        for (const FAssetData& Asset : Assets)
        {
            if (Asset.AssetName != TEXT("MI_VolumetricClouds") ||
                Asset.AssetClassPath != UMaterialInstanceConstant::StaticClass()->GetClassPathName())
            {
                continue;
            }
            if (!Result.IsNull())
            {
                UE_LOG(LogVoxGlintCloud, Warning,
                    TEXT("CloudBackend effective=0: multiple MI_VolumetricClouds assets under %s; set [%s] Material."),
                    AssetRoot, ConfigSection);
                return {};
            }
            Result = Asset.GetSoftObjectPath();
        }
        if (Result.IsNull())
        {
            UE_LOG(LogVoxGlintCloud, Warning,
                TEXT("CloudBackend effective=0: MI_VolumetricClouds not found under %s; set [%s] Material."),
                AssetRoot, ConfigSection);
        }
        return Result;
    }

    bool HasNiagaraParameter(const UNiagaraSystem& System, FName Name, const FNiagaraTypeDefinition& Type)
    {
        return System.GetExposedParameters().IndexOf(FNiagaraVariableBase(Type, Name)) != INDEX_NONE;
    }

    float NightWeight(float SunAltitude)
    {
        return 1.0f - FMath::SmoothStep(-0.15643447f, -0.03489950f, SunAltitude);
    }

    float CloudCVar(const IConsoleVariable* Setting, float Default, float Min, float Max)
    {
        return FMath::Clamp(Setting ? Setting->GetFloat() : Default, Min, Max);
    }

    float SceneLuminanceScale(const FBridgeAtmosphereBus& Bus)
    {
        return FMath::Exp2(FMath::Clamp(Bus.EnvBaseEV, -2.0f, 12.6f));
    }
}

bool FBridgeUdsCloud::IsRequested()
{
    return CVarCloudBackend.GetValueOnGameThread() == 1;
}

FBridgeUdsCloud::FBridgeUdsCloud(AActor& Owner)
{
    UWorld* World = Owner.GetWorld();
    if (!World || !SupportsClouds(*World))
    {
        UE_LOG(LogVoxGlintCloud, Warning,
            TEXT("CloudBackend effective=0: volumetric clouds are unavailable on this rendering platform."));
        return;
    }

    FSoftObjectPath MaterialPath = ResolveMaterialPath();
    if (MaterialPath.IsNull())
    {
        return;
    }
    bDerivedMaterial = MaterialPath == FSoftObjectPath(FabDefault) || MaterialPath == FSoftObjectPath(CloudSingle);
#if !UE_BUILD_SHIPPING
    if (bDerivedMaterial && FParse::Param(FCommandLine::Get(), TEXT("BridgeUdsOriginalSource")))
    {
        MaterialPath = FSoftObjectPath(FabDefault);
        bDerivedMaterial = false;
    }
#endif
    if (bDerivedMaterial)
    {
        MaterialPath = FSoftObjectPath(CloudSingle);
        if (!FPackageName::DoesPackageExist(MaterialPath.GetLongPackageName()))
        {
            UE_LOG(LogVoxGlintCloud, Display,
                TEXT("CloudBackend effective=0: %s is not installed. Using the built-in clouds."), *MaterialPath.ToString());
            return;
        }
    }
    UMaterialInstanceConstant* Source = LoadCloudSource(MaterialPath);
    if (!Source)
    {
        return;
    }

    CoverageParameter.Name = FName(ReadSetting(TEXT("CoverageParameter"), TEXT("CloudCoverage")));
    WindOffsetParameter.Name = FName(ReadSetting(TEXT("WindOffsetParameter"), TEXT("WindOffset")));
    RainParameter.Name = FName(ReadSetting(TEXT("RainParameter")));
    ThunderParameter.Name = FName(ReadSetting(TEXT("ThunderParameter")));
    TimeOfDayParameter.Name = FName(ReadSetting(TEXT("TimeOfDayParameter")));
    WindOffsetScale = ReadFiniteFloat(TEXT("WindOffsetScale"), 1.0f);
    CoverageAtClear = ReadFiniteFloat(TEXT("CoverageAtClear"), 0.0f);
    CoverageAtFull = ReadFiniteFloat(TEXT("CoverageAtFull"), 1.0f);
    DayLength = ReadFiniteFloat(TEXT("TimeOfDayRange"), 24.0f);

    UMaterialParameterCollection* Parameters = nullptr;
    const FString CollectionPath = ReadSetting(TEXT("ParameterCollection"));
    if (!CollectionPath.IsEmpty())
    {
        Parameters = LoadOptionalAsset<UMaterialParameterCollection>(FSoftObjectPath(CollectionPath));
        const bool bUsedByCloud = Parameters && Source->GetCachedExpressionData().ParameterCollectionInfos.ContainsByPredicate(
            [Parameters](const FMaterialParameterCollectionInfo& Info) { return Info.ParameterCollection == Parameters; });
        if (!bUsedByCloud)
        {
            UE_LOG(LogVoxGlintCloud, Warning,
                TEXT("CloudBackend effective=0: %s is not a parameter collection used by %s."),
                *CollectionPath, *MaterialPath.ToString());
            return;
        }
    }

    bFabV10 = Parameters && Parameters->GetPathName() == FabCollection;
    bRequiresCollection = bFabV10;
    if (bFabV10)
    {
        const FCollectionScalarParameter* Extinction = Parameters->GetScalarParameterByName(TEXT("Extinction Scale"));
        if (!Extinction || Extinction->DefaultValue <= 0.0f)
        {
            UE_LOG(LogVoxGlintCloud, Warning, TEXT("CloudBackend effective=0: the Fab cloud collection is missing its extinction calibration."));
            return;
        }
        ExtinctionScaleBase = Extinction->DefaultValue;
    }

    TSet<FName> ScalarNames;
    for (FParameterBinding* Binding : {&CoverageParameter, &RainParameter, &ThunderParameter, &TimeOfDayParameter})
    {
        const FName Name = Binding->Name;
        if (Name.IsNone() && Binding != &CoverageParameter)
        {
            continue;
        }
        float Value = 0.0f;
        Binding->bCollection = Parameters && Parameters->GetScalarParameterByName(Name);
        if (Name.IsNone() || ScalarNames.Contains(Name) ||
            (!Binding->bCollection && !Source->GetScalarParameterValue(FMaterialParameterInfo(Name), Value)))
        {
            UE_LOG(LogVoxGlintCloud, Warning,
                TEXT("CloudBackend effective=0: missing or duplicate cloud scalar '%s' for %s. Check [%s]."),
                *Name.ToString(), *MaterialPath.ToString(), ConfigSection);
            return;
        }
        ScalarNames.Add(Name);
        bRequiresCollection |= Binding->bCollection;
    }

    const FName WindName = WindOffsetParameter.Name;
    const FCollectionVectorParameter* CollectionWind = Parameters ? Parameters->GetVectorParameterByName(WindName) : nullptr;
    if (WindName.IsNone() || (!CollectionWind && !Source->GetVectorParameterValue(FMaterialParameterInfo(WindName), WindOffsetBase)))
    {
        UE_LOG(LogVoxGlintCloud, Warning,
            TEXT("CloudBackend effective=0: missing cloud wind vector '%s' for %s. Check [%s]."),
            *WindName.ToString(), *MaterialPath.ToString(), ConfigSection);
        return;
    }
    if (CollectionWind)
    {
        WindOffsetParameter.bCollection = true;
        WindOffsetBase = CollectionWind->DefaultValue;
        bRequiresCollection = true;
    }
    if (bRequiresCollection)
    {
        Collection = World->GetParameterCollectionInstance(Parameters);
        if (!Collection.IsValid())
        {
            UE_LOG(LogVoxGlintCloud, Warning, TEXT("CloudBackend effective=0: could not obtain the collection instance for %s."),
                *CollectionPath);
            return;
        }
    }

    FActorSpawnParameters Spawn;
    Spawn.Owner = &Owner;
    Spawn.ObjectFlags |= RF_Transient;
    Spawn.bDeferConstruction = true;
    auto* NewActor = World->SpawnActor<AVolumetricCloud>(FVector::ZeroVector, FRotator::ZeroRotator, Spawn);
    auto* Component = NewActor ? NewActor->FindComponentByClass<UVolumetricCloudComponent>() : nullptr;
    auto* Instance = Component ? UMaterialInstanceDynamic::Create(Source, NewActor) : nullptr;
    if (!Instance)
    {
        if (NewActor)
        {
            NewActor->Destroy();
        }
        UE_LOG(LogVoxGlintCloud, Warning, TEXT("CloudBackend effective=0: could not create the UDS cloud actor and material."));
        return;
    }

    Component->SetVisibility(false);
    Component->SetMobility(EComponentMobility::Movable);
    Component->TracingMaxDistanceMode = EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
    Component->SetbUsePerSampleAtmosphericLightTransmittance(true);
    Component->SetMaterial(Instance);
    NewActor->FinishSpawning(FTransform::Identity);
    Actor = NewActor;
    Cloud = Component;
    Materials[0].Reset(Instance);
}

bool FBridgeUdsCloud::IsReady(int32 Tier)
{
    UVolumetricCloudComponent* Component = Cloud.Get();
    if (!Component || !Component->IsRegistered() || Tier <= 0)
    {
        return false;
    }
    const int32 ClampedTier = FMath::Clamp(Tier, 1, int32(UE_ARRAY_COUNT(CloudQuality)) - 1);
    const int32 Layer = bDerivedMaterial && ClampedTier >= 2 && BridgeQuality::CloudLayers() >= 2 ? 1 : 0;
    if (Layer == 1 && !bTriedTwoLayers)
    {
        bTriedTwoLayers = true;
        if (UMaterialInstanceConstant* Source = LoadCloudSource(FSoftObjectPath(CloudDouble)))
        {
            Materials[1].Reset(UMaterialInstanceDynamic::Create(Source, Actor.Get()));
        }
    }

    UMaterialInstanceDynamic* Instance = Materials[Layer].Get();
    static const IConsoleVariable* RenderClouds = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricCloud"));
    const UWorld* World = Component->GetWorld();
    const FSceneInterface* Scene = World ? World->Scene : nullptr;
    const bool bEnabled = RenderClouds && RenderClouds->GetInt() > 0;
    const bool bHasCollection = !bRequiresCollection || (Collection.IsValid() && Collection->IsCollectionValid());
    const bool bReady = bEnabled && bHasCollection && Scene && Instance && HasCompleteCloudShaders(*Instance, Scene->GetShaderPlatform());
    const bool bWasReady = PreviousReadiness.Get(false);
    const FCloudQuality& Quality = CloudQuality[ClampedTier];
    if (!PreviousReadiness.IsSet() || PreviousReadiness.GetValue() != bReady || ActiveTier != ClampedTier || ActiveLayer != Layer)
    {
        PreviousReadiness = bReady;
        if (bReady)
        {
            UE_LOG(LogVoxGlintCloud, Display,
                TEXT("CloudBackend effective=1: %s layers=%d tier=%d viewScale=%.2f reflectionScale=%.2f shadowViewScale=%.2f traceMaxKm=%.0f"),
                *GetPathNameSafe(Instance->Parent), Layer + 1, ClampedTier, Quality.ViewSamples,
                Quality.ReflectionSamples, Quality.ShadowViewSamples, Quality.TraceKm);
        }
        else
        {
            UE_LOG(LogVoxGlintCloud, Display,
                TEXT("CloudBackend effective=0: UDS inactive (r.VolumetricCloud=%d, collection=%d, requested variant=%d, tier=%d)."),
                int32(bEnabled), int32(bHasCollection), int32(Instance != nullptr), ClampedTier);
        }
    }
    if (bReady && (!bWasReady || ActiveTier != ClampedTier || Component->GetMaterial() != Instance))
    {
        Component->SetViewSampleCountScale(Quality.ViewSamples);
        Component->SetReflectionViewSampleCountScale(Quality.ReflectionSamples);
        Component->SetShadowViewSampleCountScale(Quality.ShadowViewSamples);
        Component->SetShadowReflectionViewSampleCountScale(Quality.ReflectionSamples);
        Component->SetTracingStartMaxDistance(Quality.TraceKm);
        Component->SetTracingMaxDistance(Quality.TraceKm);
        Component->SetShadowTracingDistance(Quality.ShadowTraceKm);
        Component->SetStopTracingTransmittanceThreshold(ClampedTier >= 2 ? 0.002f : 0.005f);
        Component->SetVisibleInRealTimeSkyCaptures(ClampedTier >= 2);
        Component->SetMaterial(Instance);
    }
    ActiveTier = ClampedTier;
    ActiveLayer = Layer;
    return bReady;
}

FBridgeUdsCloud::~FBridgeUdsCloud()
{
    SetVisible(false);
    if (AVolumetricCloud* CloudActor = Actor.Get())
    {
        CloudActor->Destroy();
    }
}

void FBridgeUdsCloud::Update(float Fade, float Coverage, float Rain, float Thunder, float SunAngle, float WindSpeed,
    float DeltaSeconds, const FBridgeAtmosphereBus& Bus)
{
    const auto* const Profile = ActiveTier > 0 ? &CloudQuality[ActiveTier] : nullptr;
    UVolumetricCloudComponent* Component = Cloud.Get();
    UMaterialInstanceDynamic* Mid = Materials[ActiveLayer].Get();
    if (!Profile || !Component || !Mid)
    {
        SetVisible(false);
        return;
    }

    WindTravel += FVector2D(Bus.WindDir2D) * (double(WindSpeed) * DeltaSeconds);
    // Integrate the speed on the clock so a gust also changes velocity in the B noise without jumping phase.
    CloudAnimationTime += double(DeltaSeconds) * FMath::Lerp(0.65f, 1.35f, Bus.WindStrength);
    const float TraceFade = 1.0f - FMath::SmoothStep(Profile->TraceKm * 0.24f, Profile->TraceKm * 0.80f, Bus.HeightKm);
    Fade *= TraceFade;
    if (Fade <= KINDA_SMALL_NUMBER || Coverage <= KINDA_SMALL_NUMBER)
    {
        SetVisible(false);
        return;
    }

    // Snap cloud geometry to 5 m increments to bound render-proxy recreation as the weather interpolates.
    const float LayerBottomKm = FMath::GridSnap(Bus.LayerBottomKm, 0.005f);
    const float LayerHeightKm = FMath::GridSnap(Bus.LayerHeightKm, 0.005f);
    if (Component->LayerBottomAltitude != LayerBottomKm)
    {
        Component->SetLayerBottomAltitude(LayerBottomKm);
    }
    if (Component->LayerHeight != LayerHeightKm)
    {
        Component->SetLayerHeight(LayerHeightKm);
    }
    const float GroundTint = Bus.CloudDeckView * (1.0f - FMath::Max(Rain, Thunder));
    const FLinearColor FairGround = FMath::Lerp(FLinearColor(FColor(170, 170, 170)),
        FLinearColor(FColor(143, 153, 170)), GroundTint);
    const FColor GroundAlbedo = FMath::Lerp(FairGround, FLinearColor(FColor(148, 160, 168)), Thunder).ToFColorSRGB();
    if (Component->GroundAlbedo != GroundAlbedo)
    {
        Component->SetGroundAlbedo(GroundAlbedo);
    }
    if (ActiveTier >= 2)
    {
        static const IConsoleVariable* Limit = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricCloud.ViewRaySampleMaxCount"));
        const float FlightScale = Limit ? Limit->GetFloat() / UVolumetricCloudComponent::BaseViewRaySampleCount : Profile->ViewSamples;
        const float ViewSamples = FMath::Lerp(Profile->ViewSamples, FMath::Max(Profile->ViewSamples, FlightScale), Bus.CloudDeckView);
        if (!FMath::IsNearlyEqual(Component->ViewSampleCountScale, ViewSamples, 0.02f))
        {
            Component->SetViewSampleCountScale(ViewSamples);
        }
    }

    const auto SetScalar = [&](const FParameterBinding& Binding, float Value)
    {
        if (Binding.Name.IsNone())
        {
            return;
        }
        if (Binding.bCollection)
        {
            SetCollectionScalar(Binding.Name, Value);
        }
        else
        {
            Mid->SetScalarParameterValue(Binding.Name, Value);
        }
    };
    const float StormWeight = FMath::SmoothStep(0.12f, 0.90f, FMath::Max(Rain, Thunder)) * Bus.LiquidWeather;
    const float Night = NightWeight(Bus.SunDirection.Z);
    const float NightClear = Night * (1.0f - StormWeight);
    // Fab's normalized density response is concentrated around the middle of the slider.
    // Keep clear weather broken even at the standard 50%, then give storm cloud fields more coverage.
    const float Twilight = Bus.GoldenHour * FMath::SmoothStep(-0.04f, 0.04f, Bus.SunDirection.Z);
    const float ClearCoverage = FMath::Pow(FMath::Clamp(Coverage, 0.0f, 1.0f), 1.32f) * (1.0f - 0.28f * Twilight);
    const float MappedCoverage = FMath::Min(0.94f, FMath::Lerp(ClearCoverage, Coverage, StormWeight)) *
        (1.0f - 0.31f * NightClear);
    const float UncappedDensity = FMath::Lerp(CoverageAtClear, CoverageAtFull,
        bDerivedMaterial ? MappedCoverage : Coverage * Fade);
    const float WetDensityLimit = FMath::Lerp(1.82f, 2.40f, Thunder);
    const float Density = bDerivedMaterial ? FMath::Lerp(UncappedDensity,
        FMath::Min(UncappedDensity, WetDensityLimit), StormWeight) : UncappedDensity;
    SetScalar(CoverageParameter, Density);
    UE_CLOG(!bVisible, LogVoxGlintCloud, Verbose,
        TEXT("UDS cloud controls layers=%d coverage=%.3f effectiveCoverage=%.3f density=%.3f fade=%.3f baseKm=%.3f heightKm=%.3f cameraKm=%.3f"),
        ActiveLayer + 1, Coverage, bDerivedMaterial ? MappedCoverage : Coverage * Fade, Density, Fade,
        LayerBottomKm, LayerHeightKm, Bus.HeightKm);
    SetScalar(RainParameter, Rain);
    SetScalar(ThunderParameter, Thunder);
    // The bridge sun angle is zero at solar noon.
    SetScalar(TimeOfDayParameter, DayLength * FMath::Frac(0.5f + SunAngle / UE_TWO_PI));
    const FLinearColor WindOffset(float(-WindTravel.X * WindOffsetScale), float(-WindTravel.Y * WindOffsetScale), 0.0f, 0.0f);
    const double BottomCm = Bus.CameraLocation.Z + double(LayerBottomKm - Bus.HeightKm) * CmPerKm;
    if (WindOffsetParameter.bCollection)
    {
        const FLinearColor* Previous = PreviousVectors.Find(WindOffsetParameter.Name);
        const FLinearColor Base = bFabV10 ? FLinearColor(0.0f, 0.0f, float(-BottomCm + 150.0), 1.0f) :
            (Previous ? *Previous : WindOffsetBase);
        SetCollectionVector(WindOffsetParameter.Name, Base + WindOffset);
    }
    else
    {
        Mid->SetVectorParameterValue(WindOffsetParameter.Name, WindOffsetBase + WindOffset);
    }

    if (bFabV10)
    {
        UpdateFabOptics(Coverage, Rain, Thunder, NightClear, Bus);
    }
    if (bDerivedMaterial)
    {
        Mid->SetScalarParameterValue(TEXT("VoxGlintCloudFade"), Fade);
        Mid->SetScalarParameterValue(TEXT("VoxGlintCloudTraceKm"), Profile->TraceKm);
        const float MoonLit = 0.5f + 0.5f * FMath::Cos(Bus.MoonPhase * (UE_TWO_PI / 8.0f));
        const float MoonReach = Night * FMath::SmoothStep(0.0f, 0.15f, Bus.MoonDirection.Z);
        static const IConsoleVariable* PearlCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mcue.Clouds.NightCloudIridescenceStrength"));
        static const IConsoleVariable* StrengthCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mcue.Clouds.NightCloudSHStrength"));
        static const IConsoleVariable* CeilingCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mcue.Clouds.NightCloudSHLumaCeiling"));
        const float PearlStrength = CloudCVar(PearlCVar, 0.68f, 0.0f, 1.0f);
        Mid->SetVectorParameterValue(TEXT("VoxGlintCloudMoon"), FLinearColor(
            Bus.MoonDirection.X, Bus.MoonDirection.Y, Bus.MoonDirection.Z, MoonReach * MoonLit * PearlStrength));

        const FBridgeAuroraCloudLight& Light = Bus.AuroraLight;
        if (Light.bValid && Night > 0.0f)
        {
            const FName Names[] = {TEXT("VoxGlintCloudSH0"), TEXT("VoxGlintCloudSHX"),
                TEXT("VoxGlintCloudSHY"), TEXT("VoxGlintCloudSHZ")};
            for (int32 Band = 0; Band < UE_ARRAY_COUNT(Names); ++Band)
            {
                const FVector3f& SH = Light.Bands[Band];
                Mid->SetVectorParameterValue(Names[Band], FLinearColor(SH.X, SH.Y, SH.Z, 0.0f));
            }
        }
        Mid->SetScalarParameterValue(TEXT("VoxGlintCloudSHStrength"), Light.bValid ?
            0.62f * Night * CloudCVar(StrengthCVar, 0.48f, 0.0f, 2.0f) : 0.0f);
        Mid->SetScalarParameterValue(TEXT("VoxGlintCloudSHCeiling"), CloudCVar(CeilingCVar, 0.70f, 0.01f, 8.0f));
        Mid->SetScalarParameterValue(TEXT("VoxGlintCloudNightAmbient"),
            0.022f * Night * (1.0f - MoonLit) * FMath::Lerp(1.0f, 0.56f, Rain));

        const double StrikeDepth = FMath::Lerp(ActiveLayer == 1 ? 0.25 : 0.46, 0.14,
            bFabV10 && !Bus.bSheetLightning ? double(Thunder) : 0.0);
        const double StrikeHeightCm = BottomCm + StrikeDepth * LayerHeightKm * CmPerKm;
        const FVector Strike(Bus.LightningLocation.X, Bus.LightningLocation.Y, StrikeHeightCm);
        const FVector3f High(Strike);
        const FVector3f Low(Strike - FVector(High));
        Mid->SetVectorParameterValue(TEXT("VoxGlintCloudLightningHigh"), FLinearColor(
            High.X, High.Y, High.Z, FMath::Clamp(Bus.LightningIntensity, 0.0f, 1.0f) * Bus.SkyRadiance));
        Mid->SetVectorParameterValue(TEXT("VoxGlintCloudLightningLow"), FLinearColor(Low.X, Low.Y, Low.Z, 0.0f));

        const float Outdoors = Bus.bExposed ? Bus.OutdoorScattering * Fade : 0.0f;
        const float RelativeHeight = (Bus.HeightKm - LayerBottomKm) / LayerHeightKm;
        const float Lower = FMath::SmoothStep(0.0f, 0.075f, RelativeHeight) *
            (1.0f - FMath::SmoothStep(0.32f, 0.50f, RelativeHeight));
        const float Upper = FMath::SmoothStep(0.68f, 0.76f, RelativeHeight) *
            (1.0f - FMath::SmoothStep(0.88f, 0.98f, RelativeHeight));
        const float Single = FMath::SmoothStep(0.0f, 0.08f, RelativeHeight) *
            (1.0f - FMath::SmoothStep(0.91f, 1.0f, RelativeHeight));
        // The native fog material supplies the local 3D density inside either deck.
        UpdateCloudFog(Outdoors * (ActiveLayer == 1 ? Lower + 0.24f * Upper : Single), Bus);

        const float SunWeight = FMath::SmoothStep(0.02f, 0.15f, Bus.SunDirection.Z);
        const float BrokenClouds = FMath::SmoothStep(0.1f, 0.38f, Coverage) *
            (1.0f - FMath::SmoothStep(0.72f, 0.98f, Coverage));
        const bool bCloudShadows = BridgeQuality::CloudShadowsEnabled(ActiveTier);
        const float BelowLayer = 1.0f - FMath::SmoothStep(LayerBottomKm - 0.55f, LayerBottomKm + 0.45f, Bus.HeightKm);
        AtmosphereShadowStrength = bCloudShadows ?
            FMath::Lerp(0.55f, 0.85f, Bus.GoldenHour) * SunWeight * Bus.OutdoorScattering * Fade * BelowLayer : 0.0f;
        const float RaysWeight = ActiveTier >= 3 && bCloudShadows && BridgeQuality::CloudLightRaysEnabled() ?
            Outdoors * SunWeight * BrokenClouds * (1.0f - FMath::SmoothStep(LayerBottomKm - 0.1f, LayerBottomKm, Bus.HeightKm)) : 0.0f;
        UpdateLightRays(RaysWeight, MappedCoverage, Bus);
    }
    SetVisible(true);
}

void FBridgeUdsCloud::UpdateFabOptics(float Coverage, float Rain, float Thunder, float NightClear, const FBridgeAtmosphereBus& Bus)
{
    const UVolumetricCloudComponent* Component = Cloud.Get();
    const float GoldenWeight = Bus.GoldenHour * FMath::SmoothStep(-0.14f, 0.02f, Bus.SunDirection.Z);
    const float LowSunWeight = FMath::SmoothStep(-0.025f, 0.035f, Bus.SunDirection.Z) *
        (1.0f - FMath::SmoothStep(0.14f, 0.32f, Bus.SunDirection.Z)) *
        (1.0f - FMath::SmoothStep(0.45f, 0.80f, Bus.HeightKm));
    FCloudOptics GoldenOptics = Golden;
    GoldenOptics.PhaseG = FMath::Lerp(Golden.PhaseG, 0.87f, LowSunWeight);
    GoldenOptics.Albedo = FMath::Lerp(Golden.Albedo, FLinearColor(1.0f, 0.94f, 0.86f), LowSunWeight);
    const auto Optics = [&](auto Member)
    {
        return FMath::Lerp(
            FMath::Lerp(FMath::Lerp(Fair.*Member, GoldenOptics.*Member, GoldenWeight), Overcast.*Member, Rain),
            Storm.*Member, Thunder);
    };
    const float Dry = Bus.Climate.Dry;
    const float Cold = Bus.Climate.Cold;
    const float Humid = Bus.Climate.Humid;
    const float Bottom = float(Bus.CameraLocation.Z + double(Component->LayerBottomAltitude - Bus.HeightKm) * CmPerKm - 150.0);
    const float Thickness = Component->LayerHeight * CmPerKm;
    const float OpticalColumn = FMath::Lerp(1.0f, 0.86f, Thunder);
    const bool bCloudShadows = BridgeQuality::CloudShadowsEnabled(ActiveTier);
    const TPair<const TCHAR*, float> Values[] = {
        {TEXT("PhaseG"), Optics(&FCloudOptics::PhaseG)},
        {TEXT("PhaseG2"), Optics(&FCloudOptics::PhaseG2)},
        {TEXT("Phase Blend"), Optics(&FCloudOptics::PhaseBlend)},
        {TEXT("MultiScattering Contribution"), Optics(&FCloudOptics::MultiScatter)},
        {TEXT("MultiScattering Occlusion"), Optics(&FCloudOptics::MultiOcclusion)},
        {TEXT("Eccentricity"), FMath::Lerp(0.38f, 0.24f, Rain)},
        {TEXT("Extinction Scale"), ExtinctionScaleBase * Optics(&FCloudOptics::Extinction) * OpticalColumn *
            FMath::Lerp(1.0f, 0.60f, NightClear) * (1.0f - 0.12f * Dry + 0.09f * Humid)},
        {TEXT("Floor Variation Color"), FMath::Lerp(0.96f, 0.84f, Thunder)},
        {TEXT("Inner Emit Limit"), 0.20f},
        {TEXT("Outer Emit Limit"), 0.07f},
        {TEXT("Ambient Occlusion"), FMath::Lerp(0.88f, 0.50f, Thunder)},
        {TEXT("Clouds Scale"), FMath::Lerp(2800000.0f, 1850000.0f, Thunder)},
        {TEXT("Clouds B Speed"), 0.70f},
        {TEXT("Clouds B Time"), float(CloudAnimationTime)},
        {TEXT("Macro Scale"), FMath::Lerp(1.10f, 3.0f, Thunder)},
        {TEXT("Macro Variation"), FMath::Lerp(0.60f, 0.34f, Thunder)},
        {TEXT("Floor Variation Clear"), FMath::Lerp(0.08f, 0.31f, Thunder)},
        {TEXT("Floor Variation Cloudy"), Optics(&FCloudOptics::FloorVariation)},
        // Preserve erosion at high coverage so the bottom still shows individual folds.
        {TEXT("HF Octave Zero Distance"), FMath::Lerp(240000.0f, 370000.0f, Thunder)},
        {TEXT("3D Erosion"), Optics(&FCloudOptics::Erosion)},
        {TEXT("3D Erosion Power"), FMath::Lerp(3.0f, 1.04f, Thunder)},
        {TEXT("Minimum Erosion"), 0.815f * Thunder},
        {TEXT("HF Distortion"), 0.25f * Thunder},
        {TEXT("High Frequency Noise"), Optics(&FCloudOptics::HighFrequency)},
        {TEXT("2D Overcast Turbulence"), 0.69f * Thunder},
        {TEXT("Z Formation Shift"), 0.47f * Thunder},
        {TEXT("Bottom Altitude"), Bottom},
        {TEXT("Top Altitude"), Bottom + Thickness},
        {TEXT("Cloud Layer Height"), Thickness / 0.7f},
        {TEXT("Shadows Altitude"), Bottom + Thickness * 0.38f},
        {TEXT("Cloud Shadow Falloff"), FMath::Lerp(16000.0f, 30000.0f, Coverage)},
        {TEXT("Cloud Shadows Cancel"), bCloudShadows ? 0.0f : 1.0f},
    };
    for (const auto& [Name, Value] : Values)
    {
        SetCollectionScalar(Name, Value);
    }

    const FLinearColor Albedo = Optics(&FCloudOptics::Albedo) * FMath::Lerp(1.0f, 0.91f, NightClear);
    SetCollectionVector(TEXT("Albedo"), Albedo * FLinearColor(1.0f - 0.03f * Cold, 1.0f - 0.05f * Dry,
        1.0f - 0.12f * Dry + 0.025f * Cold, 1.0f));
    const float NoiseXY = FMath::Lerp(135000.0f, 88000.0f, Thunder);
    SetCollectionVector(TEXT("3D Noise Scale"), FLinearColor(NoiseXY, NoiseXY, FMath::Lerp(78000.0f, 126000.0f, Thunder), 1.0f));
    SetCollectionVector(TEXT("Cloud Shadows Light Vector"), FLinearColor(
        -Bus.SunDirection.X, -Bus.SunDirection.Y, -Bus.SunDirection.Z, 0.0f));
    const float Daylight = FMath::SmoothStep(-0.10f, 0.14f, Bus.SunDirection.Z);
    const float EmissionScale = FMath::Lerp(0.12f, FMath::Lerp(0.16f, 0.18f, LowSunWeight), GoldenWeight) *
        Daylight * (1.0f - 0.65f * Rain);
    const FLinearColor Top = FMath::Lerp(FLinearColor(0.036f, 0.050f, 0.071f),
        FMath::Lerp(FLinearColor(0.073f, 0.051f, 0.028f), FLinearColor(0.086f, 0.054f, 0.026f), LowSunWeight), GoldenWeight);
    const FLinearColor BottomTint = FMath::Lerp(FLinearColor(0.023f, 0.031f, 0.044f),
        FMath::Lerp(FLinearColor(0.053f, 0.038f, 0.025f), FLinearColor(0.050f, 0.039f, 0.033f), LowSunWeight), GoldenWeight);
    SetCollectionVector(TEXT("Top Emissive Color"),
        FMath::Lerp(Top * EmissionScale, FLinearColor(0.0008f, 0.0016f, 0.0028f), Thunder).CopyWithNewOpacity(1.45f));
    // Keep the storm emission floor faint so volume lighting shapes the cloud base.
    const float StormFill = FMath::SmoothStep(0.0f, 0.25f, Bus.SunDirection.Z);
    const FLinearColor StormBottom = FMath::Lerp(FLinearColor(0.0004f, 0.0009f, 0.0015f),
        FLinearColor(0.01f, 0.012f, 0.016f), StormFill);
    SetCollectionVector(TEXT("Bottom Emissive Color"),
        FMath::Lerp(BottomTint * EmissionScale, StormBottom, Thunder).CopyWithNewOpacity(0.45f));
}

void FBridgeUdsCloud::UpdateCloudFog(float Weight, const FBridgeAtmosphereBus& Bus)
{
    UPostProcessComponent* Component = CloudFog.Get();
    if (Weight <= 0.001f)
    {
        if (Component && Component->bEnabled)
        {
            Component->bEnabled = false;
            UE_LOG(LogVoxGlintCloud, Verbose, TEXT("UDS cloud immersion active=0 altitudeKm=%.3f"), Bus.HeightKm);
        }
        return;
    }
    if (!bTriedFogLayer[ActiveLayer])
    {
        bTriedFogLayer[ActiveLayer] = true;
        const FSoftObjectPath Path(ActiveLayer == 0 ? FogSingle : FogDouble);
        UMaterialInstanceConstant* Source = LoadOptionalAsset<UMaterialInstanceConstant>(Path);
        UMaterial* Base = Source ? Source->GetMaterial() : nullptr;
        if (Base && Base->MaterialDomain == MD_PostProcess)
        {
            Source->EnsureIsComplete();
            CloudFogMaterials[ActiveLayer].Reset(UMaterialInstanceDynamic::Create(Source, Actor.Get()));
        }
        else
        {
            UE_LOG(LogVoxGlintCloud, Warning, TEXT("UDS cloud immersion unavailable: %s."), *Path.ToString());
        }
    }
    UMaterialInstanceDynamic* Mid = CloudFogMaterials[ActiveLayer].Get();
    AVolumetricCloud* CloudActor = Actor.Get();
    const UWorld* World = CloudActor ? CloudActor->GetWorld() : nullptr;
    if (!Mid || !World || !World->Scene || !HasCompleteCloudShaders(*Mid, World->Scene->GetShaderPlatform()))
    {
        if (Component)
        {
            Component->bEnabled = false;
        }
        return;
    }
    if (!Component)
    {
        Component = NewObject<UPostProcessComponent>(CloudActor, TEXT("VoxGlintCloudFog"), RF_Transient);
        CloudActor->AddInstanceComponent(Component);
        Component->SetupAttachment(CloudActor->GetRootComponent());
        Component->bUnbound = true;
        Component->BlendWeight = 1.0f;
        Component->bEnabled = false;
        Component->RegisterComponent();
        CloudFog = Component;
    }
    if (AppliedFogLayer != ActiveLayer)
    {
        Component->Settings.WeightedBlendables.Array.Reset();
        Component->Settings.WeightedBlendables.Array.Emplace(1.0f, Mid);
        AppliedFogLayer = ActiveLayer;
    }
    UE_CLOG(!Component->bEnabled, LogVoxGlintCloud, Verbose,
        TEXT("UDS cloud immersion active=1 layers=%d altitudeKm=%.3f"), ActiveLayer + 1, Bus.HeightKm);

    const float Daylight = FMath::SmoothStep(-0.13f, 0.20f, Bus.SunDirection.Z);
    FLinearColor Color = FMath::Lerp(FLinearColor(0.015f, 0.020f, 0.036f),
        FLinearColor(0.27f, 0.31f, 0.38f), Daylight);
    Color = FMath::Lerp(Color, FLinearColor(0.40f, 0.28f, 0.21f), Bus.GoldenHour * Daylight * (1.0f - Bus.Overcast) * 0.45f);
    Color = Color * FMath::Lerp(1.0f, 0.55f, Bus.Thunder);
    Color += FLinearColor(0.13f, 0.20f, 0.32f) * Bus.LightningIntensity;
    // The vendor graph runs in unexposed HDR. At physical daylight EV its legacy RGB constants
    // are near black. Match the scene's luminance scale and keep partial scene transmission.
    const float Luminance = SceneLuminanceScale(Bus);
    Mid->SetScalarParameterValue(TEXT("VoxGlintInCloudWeight"), 0.78f * Weight);
    Mid->SetScalarParameterValue(TEXT("Fog_Distance"), FMath::Lerp(9500.0f, 4600.0f, Bus.Thunder));
    Mid->SetVectorParameterValue(TEXT("Cloud Color"), Color * Luminance);
    Mid->SetVectorParameterValue(TEXT("Directional Inscattering"), FLinearColor(0.32f, 0.24f, 0.16f) * Daylight *
        FMath::Lerp(0.38f, 0.90f, Bus.GoldenHour) * FMath::Lerp(1.0f, 0.16f, Bus.Overcast) * Luminance);
    Component->bEnabled = true;
}

void FBridgeUdsCloud::UpdateLightRays(float Weight, float Coverage, const FBridgeAtmosphereBus& Bus)
{
    UNiagaraComponent* Component = LightRays.Get();
    if (Weight <= 0.005f)
    {
        if (Component && Component->IsActive())
        {
            Component->DeactivateImmediate();
            Component->SetVisibility(false);
        }
        return;
    }
    if (!Component && !bTriedLightRays)
    {
        bTriedLightRays = true;
        PendingLightRaySystem.Reset(LoadOptionalAsset<UNiagaraSystem>(FSoftObjectPath(LightRaysPath)));
        if (UNiagaraSystem* System = PendingLightRaySystem.Get())
        {
            System->EnsureFullyLoaded();
            LightRayCompileStart = FPlatformTime::Seconds();
#if WITH_EDITOR
            // Loading a local Niagara package can invalidate the on-disk VM bytecode. Flush
            // the post-load request before testing validity, and allow an explicit retry.
            System->WaitForCompilationComplete(true, false);
            if (!System->IsValid() && System->RequestCompile(true))
            {
                UE_LOG(LogVoxGlintCloud, Display, TEXT("Recompiling the local UDS light rays for the active renderer."));
            }
#endif
        }
        else
        {
            UE_LOG(LogVoxGlintCloud, Warning, TEXT("UDS Niagara light rays missing at %s."), LightRaysPath);
        }
    }
    if (!Component && PendingLightRaySystem)
    {
        UNiagaraSystem* System = PendingLightRaySystem.Get();
#if WITH_EDITOR
        System->PollForCompilationComplete();
#endif
        const bool bSystemValid = System->IsValid();
        const bool bSystemReady = System->IsReadyToRun();
        if ((!bSystemValid || !bSystemReady) && FPlatformTime::Seconds() - LightRayCompileStart < 10.0)
        {
            return;
        }
        const auto& FloatType = FNiagaraTypeDefinition::GetFloatDef();
        if (bSystemValid && bSystemReady)
        {
            bRayColorIsVector = HasNiagaraParameter(*System, RayColor, FNiagaraTypeDefinition::GetVec3Def());
            const bool bColor = bRayColorIsVector || HasNiagaraParameter(*System, RayColor, FNiagaraTypeDefinition::GetColorDef());
            if (bColor && HasNiagaraParameter(*System, RayCloudHeight, FloatType) &&
                HasNiagaraParameter(*System, RayCloudThickness, FloatType) && HasNiagaraParameter(*System, RayCoverage, FloatType) &&
                HasNiagaraParameter(*System, RayGridSpacing, FloatType) && HasNiagaraParameter(*System, RayDistance, FloatType))
            {
                AVolumetricCloud* CloudActor = Actor.Get();
                Component = NewObject<UNiagaraComponent>(CloudActor, TEXT("VoxGlintCloudLightRays"), RF_Transient);
                CloudActor->AddInstanceComponent(Component);
                Component->SetupAttachment(CloudActor->GetRootComponent());
                Component->SetAutoActivate(false);
                Component->SetVisibility(false);
                System->PrecacheAssetPSOs();
                Component->SetAsset(System);
#if WITH_EDITORONLY_DATA
                Component->bWaitForCompilationOnActivate = true;
#endif
                Component->RegisterComponent();
                LightRays = Component;
                RayGridDistance = System->GetExposedParameters().GetParameterValue<float>(FNiagaraVariableBase(FloatType, RayGridSpacing));
                RayMaxDistance = System->GetExposedParameters().GetParameterValue<float>(FNiagaraVariableBase(FloatType, RayDistance));
                UE_LOG(LogVoxGlintCloud, Display, TEXT("UDS god rays: %s gridCm=%.0f maxDistanceCm=%.0f"),
                    *System->GetPathName(), RayGridDistance, RayMaxDistance);
            }
        }
        if (!Component)
        {
            UE_LOG(LogVoxGlintCloud, Warning, TEXT("UDS Niagara light rays unavailable: %s valid=%d ready=%d."),
                LightRaysPath, int32(bSystemValid), int32(bSystemReady));
        }
        PendingLightRaySystem.Reset();
    }
    if (!Component)
    {
        return;
    }

    // Fab samples the scene camera for each ray. Keep its LWC simulation tile near that camera.
    Component->SetWorldLocation(Bus.CameraLocation);
    const float Bottom = float(Bus.CameraLocation.Z + double(Bus.LayerBottomKm - Bus.HeightKm) * CmPerKm);
    Component->SetVariableFloat(RayCloudHeight, Bottom);
    Component->SetVariableFloat(RayCloudThickness, Bus.LayerHeightKm * CmPerKm);
    Component->SetVariableFloat(RayCoverage, Coverage);
    Component->SetVariableFloat(RayGridSpacing, RayGridDistance * (ActiveTier == 3 ? 1.18f : 1.0f));
    Component->SetVariableFloat(RayDistance, RayMaxDistance * (ActiveTier == 3 ? 0.78f : 1.0f));
    const FLinearColor Tint = FMath::Lerp(FLinearColor(1.0f, 0.95f, 0.88f), FLinearColor(1.0f, 0.72f, 0.42f), Bus.GoldenHour);
    const FLinearColor RayLight = Tint * (0.38f * Weight);
    if (bRayColorIsVector)
    {
        Component->SetVariableVec3(RayColor, FVector(RayLight.R, RayLight.G, RayLight.B));
    }
    else
    {
        Component->SetVariableLinearColor(RayColor, FLinearColor(RayLight.R, RayLight.G, RayLight.B, Weight));
    }
    if (!Component->IsActive())
    {
        Component->SetVisibility(true);
        Component->Activate(true);
    }
    if (Component->IsPaused() != Bus.bPhoto)
    {
        Component->SetPaused(Bus.bPhoto);
    }
}

void FBridgeUdsCloud::SetCollectionScalar(FName Name, float Value)
{
    if (UMaterialParameterCollectionInstance* Mpc = Collection.Get(); Mpc && Mpc->IsCollectionValid())
    {
        float Previous = 0.0f;
        if (!PreviousScalars.Contains(Name) && Mpc->GetScalarParameterValue(Name, Previous))
        {
            PreviousScalars.Add(Name, Previous);
        }
        Mpc->SetScalarParameterValue(Name, Value);
    }
}

void FBridgeUdsCloud::SetCollectionVector(FName Name, FLinearColor Value)
{
    if (UMaterialParameterCollectionInstance* Mpc = Collection.Get(); Mpc && Mpc->IsCollectionValid())
    {
        FLinearColor Previous;
        if (!PreviousVectors.Contains(Name) && Mpc->GetVectorParameterValue(Name, Previous))
        {
            PreviousVectors.Add(Name, Previous);
        }
        Mpc->SetVectorParameterValue(Name, Value);
    }
}

void FBridgeUdsCloud::RestoreCollectionParameters()
{
    if (UMaterialParameterCollectionInstance* Mpc = Collection.Get(); Mpc && Mpc->IsCollectionValid())
    {
        for (const TPair<FName, float>& Previous : PreviousScalars)
        {
            Mpc->SetScalarParameterValue(Previous.Key, Previous.Value);
        }
        for (const TPair<FName, FLinearColor>& Previous : PreviousVectors)
        {
            Mpc->SetVectorParameterValue(Previous.Key, Previous.Value);
        }
    }
    PreviousScalars.Reset();
    PreviousVectors.Reset();
}

void FBridgeUdsCloud::SetVisible(bool bNewVisible)
{
    UVolumetricCloudComponent* Component = Cloud.Get();
    bNewVisible &= Component != nullptr;
    if (bVisible == bNewVisible)
    {
        return;
    }
    bVisible = bNewVisible;
    if (Component)
    {
        Component->SetVisibility(bVisible);
    }
    if (!bVisible)
    {
        AtmosphereShadowStrength = 0.0f;
        if (UPostProcessComponent* Fog = CloudFog.Get())
        {
            Fog->bEnabled = false;
        }
        if (UNiagaraComponent* Rays = LightRays.Get())
        {
            Rays->DeactivateImmediate();
            Rays->SetVisibility(false);
        }
        RestoreCollectionParameters();
    }
    UE_LOG(LogVoxGlintCloud, Verbose, TEXT("UDS cloud visibility=%d"), int32(bVisible));
}
