#include "VoxGlintFabWeatherAssets.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "NiagaraEmitter.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "Stateless/Modules/NiagaraStatelessModule_AddVelocity.h"
#include "Stateless/Modules/NiagaraStatelessModule_GravityForce.h"
#include "Stateless/Modules/NiagaraStatelessModule_InitializeParticle.h"
#include "Stateless/Modules/NiagaraStatelessModule_ShapeLocation.h"
#include "Stateless/Modules/NiagaraStatelessModule_SolveVelocitiesAndForces.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace
{
    UNiagaraSystem* LoadOrDuplicateSystem(const TCHAR* SourcePath, const TCHAR* Name, bool& bCreated)
    {
        const FString PackagePath = FString(TEXT("/Game/UltraDynamicSky/VoxGlint/")) + Name;
        const FString ObjectPath = PackagePath + TEXT(".") + Name;
        if (UNiagaraSystem* AlreadyInstalled = LoadObject<UNiagaraSystem>(nullptr, *ObjectPath, nullptr, LOAD_NoWarn))
        {
            bCreated = false;
            return AlreadyInstalled;
        }
        UNiagaraSystem* Source = LoadObject<UNiagaraSystem>(nullptr, SourcePath);
        if (!Source)
        {
            UE_LOG(LogTemp, Error, TEXT("Fab weather asset missing Niagara system %s"), SourcePath);
            return nullptr;
        }
        bCreated = true;
        UNiagaraSystem* System = DuplicateObject<UNiagaraSystem>(Source, CreatePackage(*PackagePath), FName(Name));
        System->ClearFlags(RF_Transient);
        System->SetFlags(RF_Public | RF_Standalone);
        return System;
    }

    bool SaveSystem(UNiagaraSystem& System, bool bValidate = false)
    {
        System.PostEditChange();
        System.RequestCompile(true);
        System.WaitForCompilationComplete(true, false);
        if (bValidate && !System.IsValid())
        {
            UE_LOG(LogTemp, Error, TEXT("Could not compile %s for Niagara runtime."), *System.GetPathName());
            return false;
        }
        FAssetRegistryModule::AssetCreated(&System);
        UPackage* Package = System.GetOutermost();
        const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
        FSavePackageArgs Options;
        Options.TopLevelFlags = RF_Public | RF_Standalone;
        return UPackage::SavePackage(Package, &System, *Filename, Options);
    }

    FNiagaraVariable MaterialParameter(FName Name)
    {
        return FNiagaraVariable(FNiagaraTypeDefinition(UMaterialInterface::StaticClass()), Name);
    }

    void BindMaterial(UNiagaraSystem& System, UNiagaraSpriteRendererProperties& Renderer,
        UMaterialInterface& Material, FName ParameterName)
    {
        const FNiagaraVariable Parameter = MaterialParameter(ParameterName);
        System.GetExposedParameters().AddParameter(Parameter);
        System.GetExposedParameters().SetUObject(&Material, Parameter);
        Renderer.Material = &Material;
        Renderer.MaterialUserParamBinding.Parameter = Parameter;
    }

    bool ConfigureSplashEmitter(UNiagaraSystem& System, UNiagaraStatelessEmitter& Emitter,
        UMaterialInterface& Material, bool bDroplet)
    {
        FNiagaraStatelessSpawnInfo* Spawn = Emitter.GetSpawnInfoByIndex(0);
        if (!Spawn)
        {
            Spawn = &Emitter.AddSpawnInfo();
        }
        Spawn->Type = ENiagaraStatelessSpawnInfoType::Burst;
        Spawn->Amount = FNiagaraDistributionRangeInt(bDroplet ? 5 : 1);
        Spawn->SpawnTime = 0.0f;
        Spawn->bEnabled = true;
        Spawn->bSpawnProbabilityEnabled = false;
        Spawn->bLoopCountLimitEnabled = true;
        Spawn->LoopCountLimit = FNiagaraDistributionRangeInt(1);
        for (int32 Index = 1; Index < Emitter.GetNumSpawnInfos(); ++Index)
        {
            Emitter.GetSpawnInfoByIndex(Index)->bEnabled = false;
        }

        bool bInitialized = false;
        bool bVelocity = false;
        for (UNiagaraStatelessModule* Module : Emitter.GetModules())
        {
            if (auto* Init = Cast<UNiagaraStatelessModule_InitializeParticle>(Module))
            {
                Init->LifetimeDistribution = bDroplet ? FNiagaraDistributionRangeFloat(0.14f, 0.25f) : FNiagaraDistributionRangeFloat(0.21f);
                Init->SpriteSizeDistribution.InitConstant(bDroplet ? FVector2f(1.7f, 3.3f) : FVector2f(12.0f, 8.0f));
                Init->ColorDistribution = FNiagaraDistributionColor(FLinearColor(0.83f, 0.91f, 1.0f, 0.85f));
                Init->InitialPositionDistribution = FNiagaraDistributionPosition(FVector3f(0.0f, 0.0f, bDroplet ? 3.0f : 4.4f));
                Init->SetIsModuleEnabled(true);
                bInitialized = true;
            }
            else if (auto* Velocity = Cast<UNiagaraStatelessModule_AddVelocity>(Module))
            {
                Velocity->CoordinateSpace = ENiagaraCoordinateSpace::Local;
                Velocity->VelocityType = ENSM_VelocityType::InCone;
                Velocity->ConeRotationType = ENSM_ConeRotationType::Direction;
                Velocity->ConeDirection.InitConstant(FVector3f::UpVector);
                Velocity->ConeAngle = 119.0f;
                Velocity->InnerCone = 0.16f;
                Velocity->ConeVelocityDistribution = FNiagaraDistributionRangeFloat(39.0f, 79.0f);
                Velocity->SetIsModuleEnabled(bDroplet);
                bVelocity = true;
            }
            else if (auto* Gravity = Cast<UNiagaraStatelessModule_GravityForce>(Module))
            {
                Gravity->GravityDistribution.InitConstant(FVector3f(0.0f, 0.0f, -456.0f));
                Gravity->SetIsModuleEnabled(bDroplet);
            }
            else
            {
                Module->SetIsModuleEnabled(Module->IsA<UNiagaraStatelessModule_SolveVelocitiesAndForces>());
            }
        }

        bool bHasRenderer = false;
        for (UNiagaraRendererProperties* Renderer : Emitter.GetRenderers())
        {
            if (auto* Sprite = Cast<UNiagaraSpriteRendererProperties>(Renderer))
            {
                BindMaterial(System, *Sprite, Material, bDroplet ? TEXT("User.VoxGlint Splash Droplets") : TEXT("User.VoxGlint Splash Crown"));
                bHasRenderer = true;
            }
        }
        Emitter.PostEditChange();
        return bInitialized && bVelocity && bHasRenderer;
    }

    bool BuildSplash(UMaterialInterface& Splash, UMaterialInterface& Droplet)
    {
        bool bCreated = false;
        UNiagaraSystem* System = LoadOrDuplicateSystem(
            TEXT("/Niagara/DefaultAssets/Templates/Systems/FountainLightweight.FountainLightweight"),
            TEXT("NS_VoxGlintUdwSplash"), bCreated);
        if (!System)
        {
            return false;
        }
        if (!bCreated)
        {
            return System->GetNumEmitters() == 2 &&
                System->GetExposedParameters().IndexOf(MaterialParameter(TEXT("User.VoxGlint Splash Crown"))) != INDEX_NONE &&
                System->GetExposedParameters().IndexOf(MaterialParameter(TEXT("User.VoxGlint Splash Droplets"))) != INDEX_NONE;
        }
        if (System->GetNumEmitters() != 1)
        {
            return false;
        }

        const FNiagaraEmitterHandle Crown = System->GetEmitterHandle(0);
        UNiagaraStatelessEmitter* CrownEmitter = Crown.GetStatelessEmitter();
        const FNiagaraEmitterHandle Spray = System->DuplicateEmitterHandle(Crown, TEXT("SplashDroplets"));
        UNiagaraStatelessEmitter* SprayEmitter = Spray.GetStatelessEmitter();
        return CrownEmitter && SprayEmitter && CrownEmitter != SprayEmitter && CrownEmitter->IsIn(System) && SprayEmitter->IsIn(System) &&
            ConfigureSplashEmitter(*System, *CrownEmitter, Splash, false) && ConfigureSplashEmitter(*System, *SprayEmitter, Droplet, true) && SaveSystem(*System);
    }

    bool BuildDrip(UMaterialInterface& Drip)
    {
        bool bCreated = false;
        UNiagaraSystem* System = LoadOrDuplicateSystem(TEXT("/Game/UltraDynamicSky/Particles/Dripping_Curve.Dripping_Curve"),
            TEXT("NS_VoxGlintUdwDrip"), bCreated);
        if (!System)
        {
            return false;
        }
        if (!bCreated)
        {
            return System->GetExposedParameters().IndexOf(MaterialParameter(TEXT("User.VoxGlint Drip Material"))) != INDEX_NONE;
        }
        bool bHasRenderer = false;
        for (FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
        {
            if (Handle.GetName().ToString().Contains(TEXT("Splash")))
            {
                Handle.SetIsEnabled(false, *System, false);
            }
            else if (FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData())
            {
                for (UNiagaraRendererProperties* Render : Data->GetRenderers())
                {
                    if (auto* Sprite = Cast<UNiagaraSpriteRendererProperties>(Render))
                    {
                        BindMaterial(*System, *Sprite, Drip, TEXT("User.VoxGlint Drip Material"));
                        bHasRenderer = true;
                    }
                }
            }
        }
        return bHasRenderer && SaveSystem(*System);
    }
}
#endif

bool UVoxGlintFabWeatherAssets::BuildSurfaceSystems(UMaterialInterface* Drip, UMaterialInterface* Splash, UMaterialInterface* Droplet)
{
#if WITH_EDITOR
    if (Drip && Splash && Droplet && BuildSplash(*Splash, *Droplet) && BuildDrip(*Drip))
    {
        return true;
    }
    UE_LOG(LogTemp, Error, TEXT("Could not assemble VoxGlint Fab splash and dripping Niagara systems."));
#endif
    return false;
}

bool UVoxGlintFabWeatherAssets::BuildCloudLightRays()
{
#if WITH_EDITOR
    bool bCreated = false;
    UNiagaraSystem* System = LoadOrDuplicateSystem(
        TEXT("/Game/UltraDynamicSky/Particles/VolumetricCloud_LightRays.VolumetricCloud_LightRays"),
        TEXT("NS_VoxGlintUdsCloudLightRays"), bCreated);
    return System && ((!bCreated && System->IsValid()) || SaveSystem(*System, true));
#else
    return false;
#endif
}
