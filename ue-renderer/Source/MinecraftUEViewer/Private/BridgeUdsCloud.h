#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

class AActor;
class AVolumetricCloud;
class UNiagaraComponent;
class UNiagaraSystem;
class UMaterialInstanceDynamic;
class UMaterialParameterCollectionInstance;
class UPostProcessComponent;
class UVolumetricCloudComponent;
struct FBridgeAtmosphereBus;

class FBridgeUdsCloud
{
public:
    static bool IsRequested();

    explicit FBridgeUdsCloud(AActor& Owner);
    ~FBridgeUdsCloud();

    bool IsReady(int32 Tier);
    void Update(float Fade, float Coverage, float Rain, float Thunder, float SunAngle, float WindSpeed,
                float DeltaSeconds, const FBridgeAtmosphereBus& Bus);
    void SetVisible(bool bVisible);
    float GetAtmosphereShadowStrength() const { return AtmosphereShadowStrength; }

private:
    struct FParameterBinding
    {
        FName Name;
        bool bCollection = false;
    };

    void SetCollectionScalar(FName Name, float Value);
    void SetCollectionVector(FName Name, FLinearColor Value);
    void UpdateFabOptics(float Coverage, float Rain, float Thunder, float NightClear, const FBridgeAtmosphereBus& Bus);
    void UpdateCloudFog(float Weight, const FBridgeAtmosphereBus& Bus);
    void UpdateLightRays(float Weight, float Coverage, const FBridgeAtmosphereBus& Bus);
    void RestoreCollectionParameters();

    TWeakObjectPtr<AVolumetricCloud> Actor;
    TWeakObjectPtr<UVolumetricCloudComponent> Cloud;
    TStrongObjectPtr<UMaterialInstanceDynamic> Materials[2];
    TStrongObjectPtr<UMaterialInstanceDynamic> CloudFogMaterials[2];
    TStrongObjectPtr<UNiagaraSystem> PendingLightRaySystem;
    TWeakObjectPtr<UMaterialParameterCollectionInstance> Collection;
    TWeakObjectPtr<UPostProcessComponent> CloudFog;
    TWeakObjectPtr<UNiagaraComponent> LightRays;
    FParameterBinding CoverageParameter;
    FParameterBinding WindOffsetParameter;
    FParameterBinding RainParameter;
    FParameterBinding ThunderParameter;
    FParameterBinding TimeOfDayParameter;
    FLinearColor WindOffsetBase = FLinearColor::Transparent;
    TMap<FName, float> PreviousScalars;
    TMap<FName, FLinearColor> PreviousVectors;
    FVector2D WindTravel = FVector2D::ZeroVector;
    double CloudAnimationTime = 0.0;
    double LightRayCompileStart = 0.0;
    float WindOffsetScale = 1.0f;
    float CoverageAtClear = 0.0f;
    float CoverageAtFull = 1.0f;
    float DayLength = 24.0f;
    float ExtinctionScaleBase = 1.0f;
    float AtmosphereShadowStrength = 0.0f;
    float RayGridDistance = 0.0f;
    float RayMaxDistance = 0.0f;
    int32 ActiveTier = INDEX_NONE;
    int32 ActiveLayer = 0;
    int32 AppliedFogLayer = INDEX_NONE;
    TOptional<bool> PreviousReadiness;
    bool bRequiresCollection = false;
    bool bFabV10 = false;
    bool bDerivedMaterial = false;
    bool bTriedTwoLayers = false;
    bool bTriedFogLayer[2] = {};
    bool bTriedLightRays = false;
    bool bRayColorIsVector = false;
    bool bVisible = false;
};
