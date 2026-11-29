#pragma once

#include "Components/PrimitiveComponent.h"
#include "MinecraftVoxelClipmap.h"
#include "ClipmapTileComponent.generated.h"

namespace MinecraftVoxelClipmap
{
inline constexpr double BlockCentimeters = 100.0;

struct FTileRenderResources;
using FTileRenderPtr = TSharedPtr<FTileRenderResources, ESPMode::ThreadSafe>;

struct FTileUpload
{
    FTileUpload(FTileMesh&& Mesh, ERHIFeatureLevel::Type FeatureLevel, bool bVisible);

    FTileRenderPtr Resources;
    FMeshBuffers Solid;
    FMeshBuffers Water;
};

void UploadClipmapTiles(TArray<FTileUpload>&& Tiles);
void SetTileVisibility_RenderThread(const FTileRenderPtr& Resources, bool bVisible);

#if WITH_DEV_AUTOMATION_TESTS
int32 GetLiveTileResources();
#endif
}

UCLASS(Transient)
class UClipmapTileComponent final : public UPrimitiveComponent
{
    GENERATED_BODY()

public:
    UClipmapTileComponent();
    ~UClipmapTileComponent() override;
    void Initialize(const MinecraftVoxelClipmap::FTileMesh& Mesh,
        const MinecraftVoxelClipmap::FTileRenderPtr& InResources, UMaterialInterface& InTerrain,
        UMaterialInterface& InWater, bool bLod0Shadows);
    void OnComponentDestroyed(bool bDestroyingHierarchy) override;
    FPrimitiveSceneProxy* CreateSceneProxy() override;
    FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;
    void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;

    const MinecraftVoxelClipmap::FTileRenderPtr& GetTileResources() const { return Resources; }
    bool UsesMaterials(const UMaterialInterface& InTerrain, const UMaterialInterface& InWater) const;
    bool UsesWaterMaterial(const UMaterialInterface& InWater) const;
    // Rebuild the cached draw commands while retaining the packed vertex and index buffers.
    bool SetTileMaterials(UMaterialInterface& InTerrain, UMaterialInterface& InWater);
    int64 GetTriangleCount() const;
    int64 GetBufferBytes() const;

private:
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> TerrainMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> WaterMaterial;

    MinecraftVoxelClipmap::FTileRenderPtr Resources;
    FBox LocalBounds{ForceInit};
};
