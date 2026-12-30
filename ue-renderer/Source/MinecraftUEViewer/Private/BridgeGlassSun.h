#pragma once

#include "CoreMinimal.h"
#include "Misc/EngineVersionComparison.h"

#define MC_GLASS_RGB (PLATFORM_WINDOWS && !VOXGLINT_NATIVE_LIGHTS && VOXGLINT_GI_DELEGATE && \
    ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION == 8 && ENGINE_PATCH_VERSION == 4)

#if MC_GLASS_RGB
#include "SceneViewExtension.h"
#include "ScreenPass.h"
#include "RHIGPUReadback.h"
class FTextureResource;
struct FBridgeGlassLiteData
{
    TArray<FVector4f> Vertices;
    FVector AbsoluteCm;
};
class FBridgeGlassSun final : public FWorldSceneViewExtension
{
public:
    FBridgeGlassSun(const FAutoRegister& AutoRegister, UWorld* World, bool bInShadowOnly, float InViewTag, int32 InLiteMode = 0)
        : FWorldSceneViewExtension(AutoRegister, World), bShadowOnly(bInShadowOnly), ViewTag(InViewTag), LiteMode(InLiteMode) {}
    bool Matches(UWorld* InWorld, bool bInShadowOnly, float InViewTag, int32 InLiteMode = 0) const
    {
        return GetWorld() == InWorld && bShadowOnly == bInShadowOnly && ViewTag == InViewTag && LiteMode == InLiteMode;
    }
    void PublishLite(TSharedPtr<const FBridgeGlassLiteData, ESPMode::ThreadSafe> Input,
        TArray<FVector4f>&& Meta, FVector3f Dir, FVector RelativeCm);
    static bool Enabled();
    static bool LocalShadows();
    static int32 DeepResolution();
    static bool Sparse();
    struct FCostNode
    {
        FBox3f Bounds;
        int32 Escape;
        bool Leaf;
    };
    bool bHadMotionGT = false;
    TArray<FSphere> MovingBounds; // Render thread only, in world centimeters.
    uint64 CostVersionGT = MAX_uint64;
    TArray<FCostNode> CostTree;
    TArray<FVector4f> Candidates;
    TArray<FVector3f> DeepOrigins; // Render thread only. Positions relative to Anchor in block units.
    static void AppendSpatialIndex(TArray<FVector4f>& Data, int32 NodeCount, int32 MaxRows);
    int32 GetPriority() const override { return 8; }
    void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
        FPostProcessingPassDelegateArray& Callbacks, bool bIsPassEnabled) override;
    static void InstallShaders();
    void Publish(FTextureResource* Resource, FVector InAnchor, uint32 InNodes, FVector3f InDirection,
        FVector3f InTint, uint64 Revision);
    void SetupViewFamily(FSceneViewFamily&) override {}
    void SetupView(FSceneViewFamily&, FSceneView&) override {}
    void BeginRenderViewFamily(FSceneViewFamily&) override {}
    void PostRenderBasePassDeferred_RenderThread(FRDGBuilder&, FSceneView&,
        const FRenderTargetBindingSlots&, TRDGUniformBufferRef<FSceneTextureUniformParameters>) override;

private:
    FScreenPassTexture FilterView(FRDGBuilder&, const FSceneView&, const FPostProcessMaterialInputs&);
    void UpdateDeep(FRDGBuilder&, FSceneView&, FRDGTextureRef, bool);
    void PlanSparse(FRDGBuilder&, FSceneView&, FRDGTextureRef Depth);
    TUniquePtr<FRHIGPUBufferReadback> Feedback;
    FVector FeedbackAnchor = FVector::ZeroVector;
    uint64 FeedbackFrame = 0;
    TArray<FVector3f> Receivers;
    TArray<FVector4f> Rects, BuiltRects;
    int32 PageCapacity = 0;
    int32 UsedPages = 0;
    TArray<FVector3f> BuiltOrigins;
    void WriteMotion(FRDGBuilder& Graph, const FSceneView& View, FRDGTextureRef Atlas);
    bool bClearMotion = false;
    const bool bShadowOnly;
    const float ViewTag;
    const int32 LiteMode;
    TSharedPtr<const FBridgeGlassLiteData, ESPMode::ThreadSafe> LiteData;
    TArray<FVector4f> LiteMeta;
    TRefCountPtr<IPooledRenderTarget> LiteSun;
    bool bLiteMetaDirty = false;
    void DrawLite(FRDGBuilder&, FSceneView&);
    FTextureRHIRef Tree;
    TRefCountPtr<IPooledRenderTarget> Index;
    FVector Anchor = FVector::ZeroVector;
    FVector3f Direction = FVector3f::ZeroVector;
    FVector3f Tint = FVector3f::OneVector;
    FIntPoint Tile = FIntPoint::ZeroValue;
    uint64 TreeRevision = MAX_uint64;
    uint32 NodeCount = 0;
};
bool BridgeUseGlassDeferredLights();
#else
inline bool BridgeUseGlassDeferredLights() { return false; }
#endif
