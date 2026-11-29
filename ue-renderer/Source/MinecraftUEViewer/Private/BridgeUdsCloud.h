#pragma once

#include "CoreMinimal.h"

class AActor;
class AVolumetricCloud;
class UMaterialInstanceDynamic;
class UMaterialParameterCollectionInstance;
class UVolumetricCloudComponent;

class FBridgeUdsCloud
{
public:
    static bool IsRequested();

    explicit FBridgeUdsCloud(AActor& Owner);
    ~FBridgeUdsCloud();

    bool IsReady();
    void Update(float Fade, float Coverage, float Rain, float Thunder, float SunAngle, float WindSpeed, float DeltaSeconds);
    void SetVisible(bool bVisible);

private:
    struct FParameterBinding
    {
        FName Name;
        bool bCollection = false;
    };

    void RestoreCollectionParameters();

    TWeakObjectPtr<AVolumetricCloud> Actor;
    TWeakObjectPtr<UVolumetricCloudComponent> Cloud;
    TWeakObjectPtr<UMaterialInstanceDynamic> Material;
    TWeakObjectPtr<UMaterialParameterCollectionInstance> Collection;
    FParameterBinding CoverageParameter;
    FParameterBinding WindOffsetParameter;
    FParameterBinding RainParameter;
    FParameterBinding ThunderParameter;
    FParameterBinding TimeOfDayParameter;
    FLinearColor WindOffsetBase = FLinearColor::Transparent;
    TMap<FName, float> PreviousScalars;
    TOptional<FLinearColor> PreviousWindOffset;
    double WindTravel = 0.0;
    float WindOffsetScale = 1.0f;
    float CoverageAtClear = 0.0f;
    float CoverageAtFull = 1.0f;
    float DayLength = 24.0f;
    TOptional<bool> PreviousReadiness;
    bool bRequiresCollection = false;
    bool bCloudPassOverride = false;
};
