#pragma once
#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "BridgeWire.h"
#include "BridgeShmProtocol.h"
#include "BridgeCameraPostEffects.generated.h"

class FBridgeWaterOptics;
class FBridgeEndSky;
class FBridgeNetherAtmosphere;
class FBridgeExposureSimulation;
class UBridgeDisplayEffect;
class UTexture2D;
struct FBridgeAtmosphereBus;
struct FPostProcessSettings;

// GT-only reflected owner of camera post presentation state, distinct from
// authoritative camera/visual-effect packet state and exposure simulation.
USTRUCT()
struct FBridgeCameraPostEffects
{
    GENERATED_BODY()
public:
    struct FGradeInput
    {
        const BridgeWire::FEnvironmentState& State;
        const FBridgeAtmosphereBus& AtmosphereBus;
        const FBridgeEndSky* EndSky;
        const FBridgeNetherAtmosphere* NetherAtmosphere;
        const BridgeShm::FVisualEffectsState& VisualEffects;
        bool bHasVisualEffects;
        TFunctionRef<uint32()> ReadScene;
        bool bOverworld, bAir, bWater, bEnd, bNetherModern;
        float Thunder, OutdoorScattering, SpaceFactor;
    };
    struct FScreenInput
    {
        const BridgeWire::FEnvironmentState& State;
        const BridgeShm::FVisualEffectsState& VisualEffects;
        bool bHasVisualEffects;
        TFunctionRef<uint32()> ReadScene;
        int32 ViewDistance;
        bool bPowderSnow, bWater, bPaused;
        float AnimationDt, Dt;
        TFunctionRef<UTexture2D*()> ReadBlockAtlas;
    };
    void WriteGrade(FPostProcessSettings& Post, const FGradeInput& In) const;
    void WriteScreenEffects(FBridgeWaterOptics* WaterOptics, const FScreenInput& In);
    void WriteNightPost(FPostProcessSettings& Post, UObject& Outer, const BridgeWire::FEnvironmentState& State,
        const FBridgeExposureSimulation& ExposureSim, bool bOverworld, float NightWeight,
        TFunctionRef<int32()> ReadShadowTint, TFunctionRef<int32()> ReadHighlightRolloff, TFunctionRef<int32()> ReadSoftBloom);
    void ResetVisualClock() { VisualEffectClock = 0.0f; }
    void ResetEnvironment(FPostProcessSettings& Post);
private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeCameraPostEffectsTest;
#endif
    UPROPERTY(Transient)
    TObjectPtr<UBridgeDisplayEffect> NightPostInstance;
    bool bNightPostBound = false;
    float VisualEffectClock = 0.0f;
};
