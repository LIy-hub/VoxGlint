#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

class AActor;
class ACameraActor;
class UExponentialHeightFogComponent;
class UMaterialInstanceDynamic;
class UProceduralMeshComponent;
class UWorld;

class FBridgeNetherAtmosphere final
{
public:
    explicit FBridgeNetherAtmosphere(AActor* InOwner);
    ~FBridgeNetherAtmosphere();

    static bool IsEnabled();
    static bool IsLavaMergeEnabled();
    static float EmissiveScale();
    static const TCHAR* BiomeName(BridgeWire::ENetherBiome Biome);
    static BridgeWire::ENetherBiome ClassifyBiome(BridgeWire::ENetherBiome WireBiome, const FVector3f& FogRgb);

    // Phase 1: advance biome interpolation, roof-sky weight, and Fire Resistance state.
    void UpdateState(const BridgeWire::FEnvironmentState& State, const FVector& CameraPositionMC, float DeltaSeconds);

    // Phase 2: apply layered height/volumetric fog, ambient glowing particles, and RDG post-processing.
    void ApplyEffects(const BridgeWire::FEnvironmentState& State, const ACameraActor* Camera,
        const FVector& CameraPositionMC, float AnimationDt, float Clock, float EnvBaseEV,
        int32 ViewDistance, int32 QualityTier, bool bHardwareLighting, bool bLumenGi,
        UExponentialHeightFogComponent& TerrainFog);

    // Cleanly disable all Nether visuals and restore fog defaults so Overworld/End stay untouched.
    void Deactivate(UExponentialHeightFogComponent* TerrainFog);

    bool IsActive() const { return bActive; }
    BridgeWire::ENetherBiome GetEffectiveBiome() const { return EffectiveBiome; }
    FLinearColor GetAmbientFloorColor(bool bHardwareLighting) const;
    FLinearColor GetCaveGlowTint() const;
    float GetCaveGlowStrength(bool bHardwareLighting) const;
    float GetRoofSkyWeight() const { return RoofSkyWeight; }
    float GetFireResistance() const { return FireResistance; }
    FLinearColor GetInLavaSceneColorTint() const;

private:
    struct FBiomeStyle
    {
        FLinearColor UpperFogColor = FLinearColor(0.48f, 0.06f, 0.16f);
        float UpperFogDensity = 0.0072f;
        FLinearColor LowerHazeColor = FLinearColor(1.25f, 0.24f, 0.05f);
        float LowerHazeDensity = 0.032f;
        float LowerHazeFalloff = 0.11f;
        FLinearColor VolumetricAlbedo = FLinearColor(0.95f, 0.34f, 0.42f);
        FLinearColor VolumetricEmissive = FLinearColor(0.0085f, 0.0014f, 0.0028f);
        float VolumetricPhaseG = 0.58f;
        float VolumetricExtinction = 0.90f;
        FLinearColor AmbientFloorHardware = FLinearColor(0.055f, 0.015f, 0.032f);
        FLinearColor AmbientFloorFallback = FLinearColor(0.22f, 0.075f, 0.105f);
        FLinearColor CaveGlowTint = FLinearColor(0.95f, 0.24f, 0.56f);
        FLinearColor ShadowSplitColor = FLinearColor(0.42f, 0.08f, 0.55f);
        FLinearColor HighlightSplitColor = FLinearColor(1.18f, 0.62f, 0.22f);
        FLinearColor HeatGlowColor = FLinearColor(1.35f, 0.30f, 0.10f);
        FLinearColor FarGlowColor = FLinearColor(0.58f, 0.08f, 0.24f);
        FLinearColor ParticlePrimaryColor = FLinearColor(1.0f, 0.48f, 0.08f);
        FLinearColor ParticleAccentColor = FLinearColor(1.0f, 0.16f, 0.52f);
        float ParticleVelocityZ = 95.0f;
        float ParticleDriftXY = 48.0f;
        float ParticleSize = 4.6f;
        float VibranceAmount = 0.32f;
    };

    struct FAmbientParticle
    {
        FVector OffsetUE = FVector::ZeroVector;
        float SpeedScale = 1.0f;
        float Phase = 0.0f;
        float SizeScale = 1.0f;
        bool bAccent = false;
    };

    static FBiomeStyle GetBiomeStyle(BridgeWire::ENetherBiome Biome);
    static FBiomeStyle LerpStyle(const FBiomeStyle& A, const FBiomeStyle& B, float Alpha);

    void EnsureParticlesCreated();
    void TickParticles(const ACameraActor* Camera, float AnimationDt, float Clock, float EnvBaseEV,
        int32 QualityTier, bool bVisible);

    class FPostView;
    TWeakObjectPtr<AActor> OwnerActor;
    TSharedPtr<FPostView, ESPMode::ThreadSafe> PostView;
    TStrongObjectPtr<UProceduralMeshComponent> ParticleMesh;
    TStrongObjectPtr<UMaterialInstanceDynamic> ParticleMaterial;
    TArray<FAmbientParticle> Particles;

    BridgeWire::ENetherBiome EffectiveBiome = BridgeWire::ENetherBiome::Wastes;
    FBiomeStyle CurrentStyle;
    float RoofSkyWeight = 0.0f;
    float FireResistance = 0.0f;
    float InLavaWeight = 0.0f;
    FVector LastParticleCamUE = FVector::ZeroVector;
    bool bHasParticleCam = false;
    bool bStyleInitialized = false;
    bool bActive = false;
    bool bFogDirty = false;
};
