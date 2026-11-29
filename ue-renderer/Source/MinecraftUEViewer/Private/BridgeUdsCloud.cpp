#include "BridgeUdsCloud.h"

#include "AssetRegistry/IAssetRegistry.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "MaterialCachedData.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "SceneInterface.h"
#include "ShaderPlatformCachedIniValue.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxGlintCloud, Log, All);

namespace
{
    TAutoConsoleVariable<int32> CVarCloudBackend(TEXT("r.VoxGlint.CloudBackend"), 0,
        TEXT("VoxGlint cloud backend. 0 = Default; 1 = UDS if a compatible cloud material is available."));

    constexpr TCHAR ConfigSection[] = TEXT("VoxGlint.UDSCloud");
    constexpr TCHAR AssetRoot[] = TEXT("/Game/UltraDynamicSky");
    constexpr float TraceDistanceKm = 50.0f;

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
                TEXT("CloudBackend effective=0: MI_VolumetricClouds not found under %s; set [%s] Material to the cloud instance's object path after importing it."),
                AssetRoot, ConfigSection);
        }
        return Result;
    }

    void SetCloudPassOverride(bool bEnabled)
    {
        // These passes are global in UE. Reference-count the override for multiple PIE worlds.
        static int32 Users = 0;
        if (bEnabled ? ++Users != 1 : --Users != 0)
        {
            return;
        }
        static const FName Tag(TEXT("VoxGlintUDS"));
        for (const TCHAR* Name : {TEXT("r.VolumetricCloud.ShadowMap"), TEXT("r.VolumetricCloud.SkyAO")})
        {
            if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name))
            {
                if (bEnabled)
                {
                    Var->Set(0, ECVF_SetByTemp, Tag);
                }
                else
                {
                    Var->Unset(ECVF_SetByTemp, Tag);
                }
            }
        }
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
            TEXT("CloudBackend effective=0: volumetric clouds are unavailable on this rendering platform or disabled by r.VolumetricCloud.Support."));
        return;
    }

    const FSoftObjectPath MaterialPath = ResolveMaterialPath();
    if (MaterialPath.IsNull())
    {
        return;
    }
    auto* Source = Cast<UMaterialInstanceConstant>(MaterialPath.TryLoad());
    UMaterial* Base = Source ? Source->GetMaterial() : nullptr;
    if (!Base || Base->MaterialDomain != MD_Volume || !Source->GetUsageByFlag(MATUSAGE_VolumetricCloud))
    {
        UE_LOG(LogVoxGlintCloud, Warning,
            TEXT("CloudBackend effective=0: %s could not be loaded as a material instance with Volume domain and Volumetric Cloud usage."),
            *MaterialPath.ToString());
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
        Parameters = Cast<UMaterialParameterCollection>(FSoftObjectPath(CollectionPath).TryLoad());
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
                TEXT("CloudBackend effective=0: missing or duplicate cloud scalar '%s' for %s. Check [%s] parameter names."),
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
        UE_LOG(LogVoxGlintCloud, Warning, TEXT("CloudBackend effective=0: missing cloud wind vector '%s' for %s. Check [%s] WindOffsetParameter."),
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

    Source->EnsureIsComplete();
    if (!HasCompleteCloudShaders(*Source, World->Scene->GetShaderPlatform()))
    {
        UE_LOG(LogVoxGlintCloud, Warning, TEXT("CloudBackend effective=0: cloud shaders are incomplete for %s."),
            *MaterialPath.ToString());
        return;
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
        UE_LOG(LogVoxGlintCloud, Warning, TEXT("CloudBackend effective=0: could not create the native UDS cloud actor and material."));
        return;
    }

    Component->SetVisibility(false);
    Component->SetMobility(EComponentMobility::Movable);
    Component->SetLayerBottomAltitude(1.6f);
    Component->SetLayerHeight(1.5f);
    Component->SetViewSampleCountScale(0.65f);
    Component->SetReflectionViewSampleCountScale(0.35f);
    Component->SetTracingStartMaxDistance(TraceDistanceKm);
    Component->TracingMaxDistanceMode = EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
    Component->SetTracingMaxDistance(TraceDistanceKm);
    Component->SetbUsePerSampleAtmosphericLightTransmittance(true);
    Component->SetVisibleInRealTimeSkyCaptures(false);
    Component->SetMaterial(Instance);
    NewActor->FinishSpawning(FTransform::Identity);
    Actor = NewActor;
    Cloud = Component;
    Material = Instance;
}

bool FBridgeUdsCloud::IsReady()
{
    const UVolumetricCloudComponent* Component = Cloud.Get();
    const UMaterialInstanceDynamic* Instance = Material.Get();
    if (!Component || !Component->IsRegistered() || !Instance)
    {
        return false;
    }

    static const IConsoleVariable* RenderClouds = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricCloud"));
    const UWorld* World = Component->GetWorld();
    const FSceneInterface* Scene = World ? World->Scene : nullptr;
    const bool bEnabled = RenderClouds && RenderClouds->GetInt() > 0;
    const bool bHasCollection = !bRequiresCollection || (Collection.IsValid() && Collection->IsCollectionValid());
    const bool bReady = bEnabled && bHasCollection && Scene && HasCompleteCloudShaders(*Instance, Scene->GetShaderPlatform());
    if (!PreviousReadiness.IsSet() || PreviousReadiness.GetValue() != bReady)
    {
        PreviousReadiness = bReady;
        if (bReady)
        {
            UE_LOG(LogVoxGlintCloud, Display,
                TEXT("CloudBackend effective=1: %s (viewScale=0.65 reflectionScale=0.35 traceMaxKm=%.0f)"),
                *GetPathNameSafe(Instance->Parent), TraceDistanceKm);
        }
        else
        {
            UE_LOG(LogVoxGlintCloud, Display,
                TEXT("CloudBackend effective=0: UDS cloud inactive (volume rendering=%d, parameter collection ready=%d). Check shader readiness if both are enabled."),
                int32(bEnabled), int32(bHasCollection));
        }
    }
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
    float DeltaSeconds)
{
    WindTravel += double(WindSpeed) * DeltaSeconds;
    const bool bVisible = Fade > 0.0f && Coverage > 0.0f;
    if (!bVisible && !bCloudPassOverride)
    {
        return;
    }
    UMaterialInstanceDynamic* Mid = Material.Get();
    if (!Mid)
    {
        SetVisible(false);
        return;
    }
    UMaterialParameterCollectionInstance* Mpc = Collection.Get();
    const auto SetScalar = [&](const FParameterBinding& Binding, float Value)
    {
        if (Binding.Name.IsNone())
        {
            return;
        }
        if (!Binding.bCollection)
        {
            Mid->SetScalarParameterValue(Binding.Name, Value);
        }
        else if (Mpc && Mpc->IsCollectionValid())
        {
            float PreviousValue = 0.0f;
            if (!PreviousScalars.Contains(Binding.Name) && Mpc->GetScalarParameterValue(Binding.Name, PreviousValue))
            {
                PreviousScalars.Add(Binding.Name, PreviousValue);
            }
            Mpc->SetScalarParameterValue(Binding.Name, Value);
        }
    };
    SetScalar(CoverageParameter, FMath::Lerp(CoverageAtClear, CoverageAtFull, Coverage * Fade));
    if (!bVisible)
    {
        SetVisible(false);
        return;
    }

    SetScalar(RainParameter, Rain);
    SetScalar(ThunderParameter, Thunder);
    // The bridge sun angle is zero at solar noon. Output wraps from the configured end of day to zero.
    SetScalar(TimeOfDayParameter, DayLength * FMath::Frac(0.5f + SunAngle / (2.0f * UE_PI)));
    const float WindX = float(WindTravel * WindOffsetScale);
    const FLinearColor WindOffset(WindX, WindX * 0.42f, 0.0f, 0.0f);
    if (!WindOffsetParameter.bCollection)
    {
        Mid->SetVectorParameterValue(WindOffsetParameter.Name, WindOffsetBase + WindOffset);
    }
    else if (Mpc && Mpc->IsCollectionValid())
    {
        FLinearColor PreviousValue;
        if (!PreviousWindOffset.IsSet() && Mpc->GetVectorParameterValue(WindOffsetParameter.Name, PreviousValue))
        {
            PreviousWindOffset = PreviousValue;
        }
        Mpc->SetVectorParameterValue(WindOffsetParameter.Name, PreviousWindOffset.Get(WindOffsetBase) + WindOffset);
    }
    SetVisible(true);
}

void FBridgeUdsCloud::RestoreCollectionParameters()
{
    if (UMaterialParameterCollectionInstance* Mpc = Collection.Get(); Mpc && Mpc->IsCollectionValid())
    {
        for (const TPair<FName, float>& Previous : PreviousScalars)
        {
            Mpc->SetScalarParameterValue(Previous.Key, Previous.Value);
        }
        if (PreviousWindOffset.IsSet())
        {
            Mpc->SetVectorParameterValue(WindOffsetParameter.Name, PreviousWindOffset.GetValue());
        }
    }
    PreviousScalars.Reset();
    PreviousWindOffset.Reset();
}

void FBridgeUdsCloud::SetVisible(bool bVisible)
{
    UVolumetricCloudComponent* Component = Cloud.Get();
    bVisible &= Component != nullptr;
    if (bCloudPassOverride != bVisible)
    {
        SetCloudPassOverride(bVisible);
        bCloudPassOverride = bVisible;
        UE_LOG(LogVoxGlintCloud, Verbose, TEXT("UDS cloud visibility=%d"), int32(bVisible));
    }
    if (Component)
    {
        Component->SetVisibility(bVisible);
    }
    if (!bVisible && (!PreviousScalars.IsEmpty() || PreviousWindOffset.IsSet()))
    {
        RestoreCollectionParameters();
    }
}
