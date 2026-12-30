#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class UDirectionalLightComponent;
class ULightComponent;
class ULocalLightComponent;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class USkyAtmosphereComponent;
class UTexture2D;

class FBridgeGlassLighting
{
public:
    struct FLocalShadowCounts
    {
        int32 RayTraced = 0;
        int32 ShadowMapped = 0;
    };

    // Section-local glass volume matching FVolume's internal convention:
    // UE axis orientation (X = +MC.Z, Y = -MC.X, Z = +MC.Y), measured in block units relative to the section origin
    // (1 unit = 1 block; X in [0,16], Y in [-16,0], Z in [0,16]).
    // Extinction is base-2 log extinction per block (-log2(T) / ReferenceDepth); negative values mean exact zero transmission.
    struct FSectionGlassVolume
    {
        FVector3f MinUE = FVector3f::ZeroVector;
        FVector3f MaxUE = FVector3f::ZeroVector;
        FVector3f Extinction = FVector3f::ZeroVector;
    };

    bool Receive(const FIntVector& Section, BridgeWire::FReader Reader, int32 Size, bool bDefer);
    void BindDeferredSection(const FIntVector& Section);
    void CommitDeferredSection(const FIntVector& Section, const FBox& WindowBounds);
    void Drop(const FIntVector& Section);
    void Reset();
    void CopySectionVolumes(const FIntVector& Section, TArray<FSectionGlassVolume>& Out) const;
#if VOXGLINT_NATIVE_LIGHTS
    void Update(AActor& Owner, const FVector& CameraCm);
    bool NeedsTransmissionUpdate() const { return PublishedScene || (IsEnabled() && !Sections.IsEmpty()); }
    bool NeedsUpdate() const { return NeedsTransmissionUpdate(); }
    int32 PendingHandoffCount() const { return Pending.Num() + AwaitingMesh.Num() + Staged.Num(); }
    FLocalShadowCounts LocalShadowCounts() const { return {}; }
    bool FiltersSun(const UDirectionalLightComponent*) const { return PublishedScene.IsValid(); }
#else
    void Update(AActor& Owner, const FVector& CameraCm, UDirectionalLightComponent& Sun,
        const USkyAtmosphereComponent* Atmosphere, TConstArrayView<ULocalLightComponent*> Lights,
        uint64 LocalLightsRevision, bool bHardwareShadows);
    bool NeedsTransmissionUpdate() const
    {
        return (UsesPhysical() && !Sections.IsEmpty()) || !Replacements.IsEmpty() || VolumeTexture.IsValid();
    }
    bool NeedsUpdate() const
    {
        return NeedsTransmissionUpdate() || (IsEnabled() && !Sections.IsEmpty()) || Lite.IsValid() || GlassSun.IsValid() || LocalLodQuarters != INDEX_NONE || bCubePressure;
    }
    bool Replaces(ULightComponent& Light) const;
    int32 PendingHandoffCount() const { return PendingHandoffs; }
    FLocalShadowCounts LocalShadowCounts() const;
    void Forget(ULocalLightComponent& Light);
    void UpdateLocalIntensity(ULocalLightComponent& Light) const;
    bool FiltersSun(UDirectionalLightComponent* Sun) const;
    TArray<FVector> ExtraGlassOrigins;
    TArray<float> ExtraGlassRadii;
    int32 ExtraGlassShadows = 0;
    int32 ClusterShadowMaps = 0;
    int32 ClusterScreenEquivalents = 0;
    void UpdateLocalMotion(TConstArrayView<FSphere> Motion);
#endif
    bool IsEnabled() const;
    bool UsesPhysical() const;
    int32 ProjectionMode() const;
#if !VOXGLINT_NATIVE_LIGHTS
    TArray<FSphere> ProjectedApiLights;
#endif
    bool MayIntersect(const FBox& Bounds) const;
    // Clear windows can have a specular surface but no absorption volume.
    bool HasWindowSurfaces() const { return !WindowSections.IsEmpty(); }
    bool WindowInView(const FTransform& AbsoluteView, double HorizontalFov, double Aspect);
    bool HasSections() const
    {
        return HasWindowSurfaces() || !Sections.IsEmpty() || !Pending.IsEmpty() || !AwaitingMesh.IsEmpty() || !Staged.IsEmpty();
    }
    int32 PlanarGridCount() const { return PackedPlanes; }

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeShadowBudgetTest;
#endif
    struct FVolume
    {
        FVector3f Min, Max, Extinction;
        int32 GridAxis = INDEX_NONE;
        int32 FirstGridCell = INDEX_NONE;
        bool operator==(const FVolume& Other) const = default;
    };

    struct FPendingSection
    {
        uint16 Next = 0;
        uint16 Parts = 0;
        TArray<FVolume> Volumes;
    };

    struct FNode
    {
        FBox3f Bounds{ForceInit};
        int32 Escape = 0;
        int32 Volume = INDEX_NONE;
        int32 GridAxis = INDEX_NONE;
        int32 FirstGridCell = INDEX_NONE;
    };

#if !VOXGLINT_NATIVE_LIGHTS
    struct FEmitterSample
    {
        TStrongObjectPtr<ULightComponent> Light;
        TStrongObjectPtr<UMaterialInstanceDynamic> Filter;
        FVector4f LastRay{ForceInit};
        uint64 UploadedRevision = MAX_uint64;
        float IntensityFactor = 0.0f;
    };

    struct FReplacement
    {
        TArray<FEmitterSample> Samples;
        bool bSun = false;
        bool bSingle = false;
        bool bSourceSuppressed = false;
        uint8 ChannelMask = 0;
        bool bHardwareShadows = false;
        float IndirectIntensity = 0.0f;
        float DiffuseScale = 1.0f;
        float SpecularScale = 1.0f;
        bool bAffectsTranslucency = false;
        bool bAffectsReflection = false;
        bool bAffectsGi = false;
    };
#endif

    void SetSection(const FIntVector& Section, TArray<FVolume>&& Volumes);
    void Rebuild(const FVector& CameraCm);
    void BuildNodes(FVolume* Begin, FVolume* End, FVolume* Root);
    bool AppendPlanarGrid(const TArray<FVolume>& Section, const FVector3f& Offset,
        TArray<FVolume>& Gathered, TArray<FVector4f>& GridData);
#if !VOXGLINT_NATIVE_LIGHTS
    bool OverlapsLocalLight(const ULocalLightComponent& Light) const;
    bool OverlapsGridCell(const FNode& Node, const FVector3f& Center, float RadiusSquared) const;
    bool UpdateReplacement(AActor& Owner, ULightComponent& Source, bool bSun, bool bHardwareShadows,
        const FLinearColor& AtmosphereTransmission = FLinearColor::White);
    static bool TryActivateReplacement(ULightComponent& Source, FReplacement& Replacement);
    static void Release(ULightComponent& Source, FReplacement& Replacement, bool bRestore);
#endif

    TMap<FIntVector, FBox> WindowSections;
    int32 WindowGraceFrames = 0;
    TMap<FIntVector, TArray<FVolume>> Sections;
    TMap<FIntVector, FPendingSection> Pending;
    TMap<FIntVector, TArray<FVolume>> AwaitingMesh;
    TMap<FIntVector, TArray<FVolume>> Staged;
#if VOXGLINT_NATIVE_LIGHTS
    TSharedPtr<class FBridgeGlassScene, ESPMode::ThreadSafe> PublishedScene;
    FIntVector WorldOrigin = FIntVector::ZeroValue;
    TArray<FVector4f> Previous;
#else
    TSharedPtr<class FBridgeGlassSun, ESPMode::ThreadSafe> GlassSun;
    FIntVector WorldOrigin = FIntVector::ZeroValue;
    TMap<ULightComponent*, FReplacement> Replacements;
    TSharedPtr<struct FBridgeGlassLiteCache> Lite;
    void PrepareLite(int32 Mode, const FVector& AbsoluteCamera);
    void PublishLite(const FVector& CameraCm, const FVector& OriginCm,
        const UDirectionalLightComponent& Sun, TConstArrayView<ULocalLightComponent*> Lights);
    TBitArray<> GridOccupancy;
    TStrongObjectPtr<UMaterialInterface> Base;
#endif
    TArray<FNode> Nodes;
    TStrongObjectPtr<UTexture2D> VolumeTexture;
    FVector AnchorCm = FVector::ZeroVector;
    uint64 Revision = 0;
    uint64 BuiltRevision = MAX_uint64;
#if !VOXGLINT_NATIVE_LIGHTS
    uint64 LastLocalLightsRevision = MAX_uint64;
    uint64 LastLocalVolumesRevision = MAX_uint64;
    int32 PendingHandoffs = 0;
    int32 LastLocalRayShadowBudget = MAX_int32;
    bool bLocalHardwareShadows = false;
    bool bLocalUsesRayShadows = false;
    void ApplyPageBudget(int32 ProjectedLights, const UWorld* World = nullptr);
    void ApplyCubeBudget(int32 Lights);
    bool bCubePressure = false;
    bool bSuspendedShadowCache = false;
    int32 CubeCap = 0;
    int32 CubeHeadroomFrames = 0;
    int32 LocalLodQuarters = INDEX_NONE;
    int32 LocalHeadroomFrames = 0;
    bool bTriedMaterial = false;
#endif
    int32 PackedPlanes = 0;
    bool bReportedVolumeLimit = false;
};
