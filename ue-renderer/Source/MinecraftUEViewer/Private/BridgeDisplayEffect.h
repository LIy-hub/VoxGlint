#pragma once

#include "CoreMinimal.h"
#include "Engine/BlendableInterface.h"
#include "BridgeDisplayEffect.generated.h"

class UMaterialInterface;
class UMaterialInstanceDynamic;
class UTexture2D;
class FTextureReference;

// FBlendableManager copies entries as bytes. All ownership stays on the GT.
struct FBridgeHdrSkyEffects
{
    FVector3f Night = FVector3f::ZeroVector;
    FVector4f Rainbow = FVector4f::Zero();
    const FTextureReference* Gradient = nullptr;

    static FName GetFName() { static const FName Name(TEXT("BridgeHdrSkyEffects")); return Name; }
    void SetBaseValues() { *this = FBridgeHdrSkyEffects{}; }
    bool IsActive() const { return Rainbow.W > 0.f || !Night.IsZero(); }
};

// Keep the existing SDR material (including the independent LDR photo view).
// For HDR game views, send the source parameters to the linear composition pass
// instead of letting a display-referred material run on PQ or scRGB values.
UCLASS(Transient)
class UBridgeDisplayEffect final : public UObject, public IBlendableInterface
{
    GENERATED_BODY()
public:
    static UBridgeDisplayEffect* Create(UObject* Outer, UMaterialInterface* Source, UTexture2D* Gradient = nullptr);
    void SetNight(const FLinearColor& Weights);
    void SetRainbow(FVector3f Direction, float Opacity);
    virtual void OverrideBlendableSettings(FSceneView& View, float Weight) const override;

private:
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> Material;
    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> RainbowGradient;
    FVector4f Values = FVector4f::Zero();
};
