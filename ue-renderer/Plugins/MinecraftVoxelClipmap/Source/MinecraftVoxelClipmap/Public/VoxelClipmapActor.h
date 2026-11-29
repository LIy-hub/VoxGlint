#pragma once

#include "GameFramework/Actor.h"
#include "MinecraftVoxelClipmap.h"
#include "Templates/PimplPtr.h"
#include "VoxelClipmapActor.generated.h"

class UMaterialInterface;
struct FClipmapStreamState;

namespace MinecraftVoxelClipmap
{
struct FStreamingSettings
{
    FBuildSettings Build;
    int32 TilesPerFrame = 6;
    int32 UploadKiBPerFrame = 768;
};

struct FStreamingStatus
{
    FIntPoint CenterChunk = FIntPoint::ZeroValue;
    int32 CommittedLayouts = 0;
    int32 VisibleTiles = 0;
    int32 StagedTiles = 0;
    int32 PendingUploads = 0;
    int32 RetiringTiles = 0;
    int32 UploadedThisFrame = 0;
    int32 PeakUploadsPerFrame = 0;
    int64 PeakUploadBytesPerFrame = 0;
    int32 ReusedTiles = 0;
    int32 MaskedChunks = 0;
    bool bBuilding = false;
};

struct FGeometryStatus
{
    int64 ActiveTriangles = 0;
    int64 ActiveBufferBytes = 0;
    int64 ResidentBufferBytes = 0; // Includes staged and retiring vertex and index buffers.
    FSourceStats Source;
};
}

UCLASS()
class MINECRAFTVOXELCLIPMAP_API AVoxelClipmapActor final : public AActor
{
    GENERATED_BODY()

public:
    AVoxelClipmapActor();
    ~AVoxelClipmapActor() override;

    // Supply an offline snapshot whose Visit method can run on the mesh worker. A null source stops streaming.
    void SetVoxelSource(TSharedPtr<MinecraftVoxelClipmap::IVoxelSource, ESPMode::ThreadSafe> InSource);
    // Enable before supplying a live Anvil source. The mask uses Minecraft chunk X/Z.
    void EnableLoadedChunkMask();
    void SetLoadedChunks(const TSet<FIntPoint>& Chunks);
    void SetRenderRadius(int32 Radius);
    void SetStreamingSettings(const MinecraftVoxelClipmap::FStreamingSettings& Settings);
    int32 GetFullyMaskedTileCount() const;
    MinecraftVoxelClipmap::FStreamingStatus GetStreamingStatus() const;
    MinecraftVoxelClipmap::FGeometryStatus GetGeometryStatus() const;

    UPROPERTY(EditAnywhere, Category = "Clipmap", meta = (ClampMin = "1", ClampMax = "8"))
    int32 MaxTilesPerFrame = 6;

    UPROPERTY(EditAnywhere, Category = "Clipmap")
    bool bCastLod0DynamicShadows = false;

    // When absent, the clipmap follows the first local player's camera manager.
    UPROPERTY(EditInstanceOnly, Category = "Clipmap")
    TObjectPtr<AActor> CameraTarget;

    UPROPERTY(EditAnywhere, Category = "Clipmap")
    TObjectPtr<UMaterialInterface> TerrainMaterial;

    // A masked version of TerrainMaterial for loaded chunks and the far boundary.
    UPROPERTY(EditAnywhere, Category = "Clipmap")
    TObjectPtr<UMaterialInterface> TerrainEdgeMaterial;

    UPROPERTY(EditAnywhere, Category = "Clipmap")
    TObjectPtr<UMaterialInterface> WaterMaterial;

    // Depth-writing water for distant Overworld tiles. Custom water may supply its own paired material.
    UPROPERTY(EditAnywhere, Category = "Clipmap")
    TObjectPtr<UMaterialInterface> FarWaterMaterial;

    void Tick(float DeltaSeconds) override;

protected:
    void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
    TPimplPtr<FClipmapStreamState> Stream;
};
