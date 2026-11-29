#pragma once

#include "BridgeEndSkyContract.h"
#include "Components/MeshComponent.h"
#include "DynamicMeshBuilder.h"
#include "McEndShellMeshComponent.generated.h"

class FEndShellMeshBuffers;
using FEndShellMeshPtr = TSharedPtr<FEndShellMeshBuffers, ESPMode::ThreadSafe>;

FEndShellMeshPtr CookEndShellMesh(TConstArrayView<FDynamicMeshVertex> Vertices, const TArray<uint32>& Indices,
    ERHIFeatureLevel::Type FeatureLevel);

// Written on the render thread before visibility tasks read it. All tiles share one pose.
struct FEndShellRenderView
{
    BridgeEndSkyContract::FShellFrame Frame;
    double VisibleArcCm = 0.0;
};

UCLASS(Transient)
class UMcEndShellMeshComponent final : public UMeshComponent
{
    GENERATED_BODY()

public:
    UMcEndShellMeshComponent();
    void Initialize(FEndShellMeshPtr InMesh, const FBox& InSourceBounds,
        TSharedRef<FEndShellRenderView, ESPMode::ThreadSafe> InRenderView);

private:
    void OnComponentDestroyed(bool bDestroyingHierarchy) override;
    FPrimitiveSceneProxy* CreateSceneProxy() override;
    FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;
    bool ShouldCreatePhysicsState() const override { return false; }
    bool SupportsWorldPositionOffsetVelocity() const override { return false; }
    int32 GetNumMaterials() const override { return 1; }

    FEndShellMeshPtr Mesh;
    FBox SourceBounds{ForceInit};
    TSharedPtr<FEndShellRenderView, ESPMode::ThreadSafe> RenderView;
};
