#include "BridgeCameraPostEffects.h"
#include "BridgeDisplayEffect.h"
#include "BridgeAtmosphereBus.h"
#include "BridgeEndSky.h"
#include "BridgeNetherAtmosphere.h"
#include "BridgeExposureSimulation.h"
#include "BridgeWaterOptics.h"
#include "BridgeQuality.h"
#include "Engine/Scene.h"
#include "Materials/MaterialInstanceDynamic.h"

void FBridgeCameraPostEffects::WriteGrade(FPostProcessSettings& Post, const FGradeInput& In) const
{
    const float Contrast = BridgeQuality::ColorContrast() *
        (1.0f + (In.bOverworld && In.bAir ? 0.025f * In.Thunder * In.AtmosphereBus.LiquidWeather * In.OutdoorScattering * (1.0f - In.SpaceFactor) : 0.0f));
    Post.ColorContrast = FVector4(Contrast, Contrast, Contrast, 1.0f);
    Post.bOverride_SceneColorTint = !In.bAir;
    Post.SceneColorTint = In.bWater ? FLinearColor(0.74f, 0.92f, 1.0f)
        : ((In.bNetherModern && In.NetherAtmosphere) ? In.NetherAtmosphere->GetInLavaSceneColorTint()
            : FMath::Lerp(FLinearColor(1.0f, 0.62f, 0.31f), FLinearColor(1.0f, 0.80f, 0.56f),
                FMath::Clamp(In.State.FireResistance, 0.0f, 1.0f)));
    if (In.State.bFluidAppearance)
        Post.SceneColorTint = In.bWater ? FLinearColor::White :
            FLinearColor(In.State.FogRgb.X, In.State.FogRgb.Y, In.State.FogRgb.Z);
    // Give the End black hole's incandescent accretion core and psychedelic Nether emissives calibrated optical bloom
    // without disturbing Overworld daylight bloom calibration.
    float SupernovaBloomBoost = 0.0f;
    if (In.bEnd && In.EndSky && In.EndSky->GetSupernova().bActive)
    {
        const FBridgeEndSupernovaState& Sn = In.EndSky->GetSupernova();
        const float BloomScale = FMath::Clamp(Sn.MasterIntensity, 0.0f, 2.0f);
        SupernovaBloomBoost = BloomScale * (0.035f * Sn.Ignition + 0.085f * Sn.PeakFlash + 0.025f * Sn.Afterglow);
    }
    Post.bOverride_BloomIntensity = true;
    Post.BloomIntensity = ((In.bEnd ? 0.20f : (In.bNetherModern ? 0.17f : 0.11f)) + SupernovaBloomBoost) * BridgeQuality::BloomScale();
    Post.bOverride_BloomThreshold = true;
    Post.BloomThreshold = In.bEnd ? 1.25f : (In.bNetherModern ? 0.95f : 0.90f);
    // Fold Minecraft's subtle ambient light vignette into UE's built-in tonemapper vignette so normal gameplay
    // does not activate the full-resolution post-tonemap Minecraft.GameplayVision pass every frame.
    const float McAmbientVignette = (In.bHasVisualEffects && In.VisualEffects.WorldSerial == In.ReadScene() &&
        In.VisualEffects.WorldBorderWarning <= 1e-4f)
        ? FMath::Clamp(In.VisualEffects.VignetteDarkness, 0.0f, 1.0f) : 0.0f;
    Post.bOverride_VignetteIntensity = true;
    Post.VignetteIntensity = FMath::Clamp(BridgeQuality::VignetteIntensity() + McAmbientVignette * 0.35f, 0.0f, 1.0f);
}

void FBridgeCameraPostEffects::WriteScreenEffects(FBridgeWaterOptics* WaterOptics, const FScreenInput& In)
{
    if (WaterOptics)
    {
        const float Range = In.ViewDistance > 0 ? float(In.ViewDistance) * 16.0f : 128.0f;
        FBridgeScreenEffects ScreenEffects;
        ScreenEffects.Strengths = FVector4f(In.State.NightVision, In.State.Blindness, In.State.Darkness, In.State.BossFog);
        ScreenEffects.bPowderSnow = In.bPowderSnow;
        ScreenEffects.bUnderwater = In.bWater;
        ScreenEffects.FogRangeBlocks = FMath::Max(16.0f, Range);
        ScreenEffects.BlockAtlasTexture = In.ReadBlockAtlas();
        if (In.bHasVisualEffects && In.VisualEffects.WorldSerial == In.ReadScene())
        {
            const bool bVfxPaused = (In.VisualEffects.Flags & BridgeShm::VfxFlagIsPaused) != 0 || In.bPaused;
            if (!bVfxPaused)
            {
                VisualEffectClock += In.AnimationDt;
            }
            if (In.VisualEffects.NightVisionFrame >= 0.0f) ScreenEffects.Strengths.X = FMath::Clamp(In.VisualEffects.NightVisionFrame, 0.0f, 1.0f);
            if (In.VisualEffects.BlindnessFrame >= 0.0f) ScreenEffects.Strengths.Y = FMath::Clamp(In.VisualEffects.BlindnessFrame, 0.0f, 1.0f);
            if (In.VisualEffects.DarknessFrame >= 0.0f) ScreenEffects.Strengths.Z = FMath::Clamp(In.VisualEffects.DarknessFrame, 0.0f, 1.0f);
            if (In.VisualEffects.BossFogFrame >= 0.0f) ScreenEffects.Strengths.W = FMath::Clamp(In.VisualEffects.BossFogFrame, 0.0f, 1.0f);
            // Ambient vignette is applied directly via UE's Post.VignetteIntensity above; keep GameplayVision for actual status/overlay effects.
            ScreenEffects.VignetteDarkness = 0.0f;
            ScreenEffects.WorldBorderWarning = FMath::Clamp(In.VisualEffects.WorldBorderWarning, 0.0f, 1.0f);
            ScreenEffects.PortalIntensity = FMath::Clamp(In.VisualEffects.PortalIntensity, 0.0f, 1.0f);
            ScreenEffects.NauseaIntensity = FMath::Clamp(In.VisualEffects.NauseaIntensity, 0.0f, 1.0f);
            ScreenEffects.ScreenEffectScale = FMath::Clamp(In.VisualEffects.ScreenEffectScale, 0.0f, 1.0f);
            ScreenEffects.SpinningPhaseRad = In.VisualEffects.SpinningPhaseRad;
            ScreenEffects.MenuBlurRadius = FMath::Clamp(In.VisualEffects.MenuBlurRadius, 0.0f, 10.0f);
            ScreenEffects.HurtFlash = FMath::Clamp(In.VisualEffects.HurtFlash, 0.0f, 1.0f);
            ScreenEffects.FireOpacity = (In.VisualEffects.Flags & BridgeShm::VfxFlagOnFire) != 0
                ? FMath::Clamp(In.VisualEffects.FireOpacity, 0.0f, 1.0f) : 0.0f;
            ScreenEffects.FireUV = FVector4f(In.VisualEffects.FireU0, In.VisualEffects.FireV0, In.VisualEffects.FireU1, In.VisualEffects.FireV1);
            if ((In.VisualEffects.Flags & BridgeShm::VfxFlagSuffocating) != 0)
            {
                ScreenEffects.SuffocateUV = FVector4f(In.VisualEffects.SuffocateU0, In.VisualEffects.SuffocateV0,
                    In.VisualEffects.SuffocateU1, In.VisualEffects.SuffocateV1);
            }
            ScreenEffects.PostFilterId = In.VisualEffects.PostFilterId <= BridgeShm::PostFilterInvert
                ? In.VisualEffects.PostFilterId : BridgeShm::PostFilterNone;
            ScreenEffects.EffectClock = VisualEffectClock;
            ScreenEffects.bCustomFluidFog = (In.VisualEffects.Flags & BridgeShm::VfxFlagCustomFluidFog) != 0
                && !In.bWater && !In.bPowderSnow && In.State.Medium == BridgeWire::ECameraMedium::Other;
            ScreenEffects.CustomFluidColor = In.State.FogRgb;
        }
        WaterOptics->SetScreenEffects(ScreenEffects, In.Dt);
    }
}

void FBridgeCameraPostEffects::WriteNightPost(FPostProcessSettings& Post, UObject& Outer,
    const BridgeWire::FEnvironmentState& State, const FBridgeExposureSimulation& ExposureSim,
    bool bOverworld, float NightWeight, TFunctionRef<int32()> ReadShadowTint,
    TFunctionRef<int32()> ReadHighlightRolloff, TFunctionRef<int32()> ReadSoftBloom)
{
    const bool bShadowTint = ReadShadowTint() != 0;
    const bool bHighlightRolloff = ReadHighlightRolloff() != 0;
    const bool bSoftBloom = ReadSoftBloom() != 0;
    const bool bNightPost = bOverworld && State.Medium == BridgeWire::ECameraMedium::Other &&
        NightWeight > 0.0f && (bShadowTint || bHighlightRolloff || bSoftBloom) &&
        ExposureSim.GetUnderRoofBlend() < 0.22f && ExposureSim.GetCaveOutdoorLighting() > 0.78f &&
        ExposureSim.GetRoofTarget() < 0.22f;
    if (bNightPost && !NightPostInstance)
    {
        UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McNightPost.M_McNightPost"));
        if (Material)
        {
            NightPostInstance = UBridgeDisplayEffect::Create(&Outer, Material);
        }
    }
    if (bNightPost && NightPostInstance)
    {
        const float Weight = NightWeight * (1.0f - FMath::SmoothStep(0.0f, 0.22f, ExposureSim.GetUnderRoofBlend()));
        NightPostInstance->SetNight(FLinearColor(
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
}

void FBridgeCameraPostEffects::ResetEnvironment(FPostProcessSettings& Post)
{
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
