#include "BridgeDisplayEffect.h"

#include "BridgeDisplayColor.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "SceneView.h"

UBridgeDisplayEffect* UBridgeDisplayEffect::Create(UObject* Outer, UMaterialInterface* Source, UTexture2D* Gradient)
{
    auto* Effect = NewObject<UBridgeDisplayEffect>(Outer);
    Effect->Material = UMaterialInstanceDynamic::Create(Source, Effect);
    Effect->RainbowGradient = Gradient;
    return Effect;
}

void UBridgeDisplayEffect::SetNight(const FLinearColor& Weights)
{
    Values = FVector4f(Weights.R, Weights.G, Weights.B, 0.f);
    Material->SetVectorParameterValue(TEXT("NightPostWeights"), Weights);
}

void UBridgeDisplayEffect::SetRainbow(FVector3f Direction, float Opacity)
{
    Values = FVector4f(Direction, Opacity);
    Material->SetVectorParameterValue(TEXT("VoxGlintAntisolar"), FLinearColor(Direction.X, Direction.Y, Direction.Z, 0.f));
    Material->SetScalarParameterValue(TEXT("VoxGlintRainbowOpacity"), Opacity);
}

void UBridgeDisplayEffect::OverrideBlendableSettings(FSceneView& View, float Weight) const
{
    const FRenderTarget* Target = View.Family ? View.Family->RenderTarget : nullptr;
    if (!View.bIsGameView || View.bIsSceneCapture || !Target ||
        BridgeDisplayColor::Encoding(Target->GetDisplayOutputFormat()) == BridgeDisplayColor::EEncoding::SDR)
    {
        Material->OverrideBlendableSettings(View, Weight);
        return;
    }
    auto& Effects = View.FinalPostProcessSettings.BlendableManager.GetSingleFinalData<FBridgeHdrSkyEffects>();
    if (RainbowGradient)
    {
        Effects.Rainbow = Values;
        Effects.Rainbow.W *= Weight;
        Effects.Gradient = &RainbowGradient->TextureReference;
    }
    else
    {
        Effects.Night = FVector3f(Values.X, Values.Y, Values.Z) * Weight;
    }
}
