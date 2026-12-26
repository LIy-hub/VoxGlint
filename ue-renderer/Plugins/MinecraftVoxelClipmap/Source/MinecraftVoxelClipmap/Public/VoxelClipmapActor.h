#pragma once

#include "GameFramework/Actor.h"
#include "ClipmapExternalLod.h"
#include "MinecraftVoxelClipmap.h"
#include "Templates/PimplPtr.h"
#include "VoxelClipmapActor.generated.h"

class UMaterialInterface;
class UMaterialInstanceDynamic;
class UTexture;
class UTexture2DArray;
struct FClipmapStreamState;
namespace MinecraftAnvil { struct FCanonicalBlockVisualProps; }

namespace MinecraftVoxelClipmap
{
struct FAnvilSourceSettings;
MINECRAFTVOXELCLIPMAP_API FString GetPyramidCacheDirectory(const FAnvilSourceSettings& Settings, const FString& RegionDirectory);
MINECRAFTVOXELCLIPMAP_API uint64 GetStaticPyramidMaterialLutHash();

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
    int32 CommittedRefreshes = 0;
    int32 LastRefreshMaskedColumns = 0;
    bool bSavedTerrainPending = false;
    bool bBuilding = false;
};

struct FLodLayoutStatus
{
    FBuildSettings EffectiveBuild;
    FBuildSettings CommittedBuild;
    ELodFallbackFlags FallbackFlags = ELodFallbackFlags::None;
    int64 StagingMemoryBytes = 0;
    int64 GpuMemoryBytes = 0;
    FSourceStats Source;
    FSourceStats LastRefreshSource;
    bool bLayoutCacheHit = false;
    int32 LastRefreshTiles = 0;
    int64 LastRefreshUploadBytes = 0;
    int32 CommittedOuterVoxel = 0;
    bool bLayoutLocked = false;
    FPackedClipmapStatus Packed;
    bool bIncrementalStreaming = false, bIncrementalFinalReady = false;
    int64 StagingMemoryCurrentBytes = 0, CpuStagingPeakBytes = 0;
    int64 ArenaEvictionCount = 0, CancelledTaskCount = 0, MeshCacheHits = 0, MeshedPages = 0;
    int64 StreamUploadedTiles = 0, StreamUploadedBytes = 0;
    uint64 StreamSlotPlan = 0, StreamSlotIssued = 0, StreamSlotApplied = 0;
    uint32 StreamSlotRenderFrame = 0;
    int32 StreamDisplayedCoarseTiles = 0;
    int32 PendingIoTasks = 0, PendingMeshTasks = 0, PendingUploadTasks = 0;
    int32 CoarsePages = 0, ReadyCoarsePages = 0, FinalPages = 0, ReadyFinalPages = 0;
    double FirstCommitAt = 0.0, CoarseCompleteAt = 0.0, CoverageT95At = 0.0, FullCoverageAt = 0.0;
    double TileReuseRate = 0.0;
    double PeakScheduleMs = 0.0;
    int64 ScheduleOverruns = 0;
};

struct FGeometryStatus
{
    int64 ActiveTriangles = 0;
    int64 ActiveBufferBytes = 0;
    int64 ResidentBufferBytes = 0; // Includes staged and retiring vertex and index buffers.
    FSourceStats Source;
};

struct FClipmapRing0FaceLutGpu
{
    uint32 TopAndSideSlices = 0xFFFFFFFFu;       // low 16 = TopSlice, high 16 = SideSlice (0xFFFF = untextured)
    uint32 BottomAndOverlaySlices = 0xFFFFFFFFu; // low 16 = BottomSlice, high 16 = OverlaySlice
    uint32 TintAndFlags = 0u;                    // bits 0..3: TintFaceMask (Top/Side/Bot/Overlay), bit 4: IsLeaves, bit 5: HasOverlay
    uint32 Reserved = 0u;
};
static_assert(sizeof(FClipmapRing0FaceLutGpu) == 16);
}

UCLASS()
class MINECRAFTVOXELCLIPMAP_API AVoxelClipmapActor final : public AActor
{
    GENERATED_BODY()

public:
    AVoxelClipmapActor();
    ~AVoxelClipmapActor() override;

    // Supply an offline snapshot whose Visit method can run on the mesh worker. A null source stops streaming.
    void SetVoxelSource(TSharedPtr<MinecraftVoxelClipmap::IVoxelSource, ESPMode::ThreadSafe> InSource, uint64 WorldEpoch = 0);
    void SetExternalLodStream(TSharedPtr<MinecraftVoxelClipmap::FExternalLodStream, ESPMode::ThreadSafe> InStream,
        int64 ArenaBudgetBytes);
    void SetExternalLodCoverageMaxVoxel(int32 MaxVoxel);
    MinecraftVoxelClipmap::FExternalLodStatus GetExternalLodStatus() const;
    // Enable before supplying a live Anvil source. The mask uses Minecraft chunk X/Z.
    void EnableLoadedChunkMask();
    void SetLoadedChunks(const TSet<FIntPoint>& Chunks);
    void ApplyLoadedChunkChanges(const TMap<FIntPoint, bool>& Changes);
    void SetLoadedChunkSections(const TMap<FIntPoint, uint32>& ColumnSectionMasks);
    void ApplyLoadedChunkSectionChanges(const TMap<FIntPoint, uint32>& Changes);
    // The live mask's Minecraft block origin, minimum Y and width in chunk texels.
    UTexture* GetWaterHandoffMask(FLinearColor& Info) const;
    void SetNightLighting(float BlockLightEnergy, const FLinearColor& MoonIlluminance, const FLinearColor& MoonDirection);
    void SetEndKeyLighting(const FLinearColor& DirectionAndIlluminance, const FLinearColor& Color);
    void SetWaterSimulationTextures(UTexture* DerivativesTex, UTexture* SlopeMomentsTex,
        float Ready, float WindStrength, float WaterP2 = 1.0f, float ReflectionHaze = 1.0f,
        float Rain = 0.0f, FVector2f OpticalScale = FVector2f(1.0f, 1.0f), UMaterialInstanceDynamic* NearWater = nullptr,
        UTexture* BoundaryTint = nullptr, const FLinearColor& BoundaryInfo = FLinearColor::Transparent,
        const FLinearColor& BoundaryBounds = FLinearColor::Transparent);
    void SetRing0TextureAtlas(UTexture2DArray* AtlasArray,
        TConstArrayView<MinecraftVoxelClipmap::FClipmapRing0FaceLutGpu> FaceLut, UTexture* SourceRects = nullptr);
    void SetWaterbedLighting(const UMaterialInstanceDynamic* NearSolid);
    void SetAllLodTextures(bool bEnabled);
    void QueueSavedColumns(TConstArrayView<FIntPoint> Chunks);
    void RefreshMaterialLut(TConstArrayView<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicProps);
    void SetRenderRadius(int32 Radius);
    void SetStreamingSettings(const MinecraftVoxelClipmap::FStreamingSettings& Settings);
    void SetLayoutLocked(bool bLocked);
    bool IsLayoutLocked() const;
    MinecraftVoxelClipmap::FLodLayoutStatus GetLodLayoutStatus() const;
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

    void Tick(float DeltaSeconds) override;

protected:
    void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
    TPimplPtr<FClipmapStreamState> Stream;
};
