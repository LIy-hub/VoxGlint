#include "VoxelClipmapActor.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "ClipmapExternalLodRenderer.h"
#include "ClipmapRingComponent.h"
#include "ClipmapStreamScheduler.h"
#include "ClipmapTileComponent.h"
#include "ClipmapVertexFactory.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "MinecraftAnvil.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "PSOPrecache.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderCommandFence.h"
#include "Rendering/Texture2DResource.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/StrongObjectPtr.h"

using namespace MinecraftVoxelClipmap;

DEFINE_LOG_CATEGORY_STATIC(LogVoxelClipmap, Log, All);

static TAutoConsoleVariable<int32> CVarClipmapWaterbedLighting(TEXT("mcue.Clipmap.WaterbedLighting"), 1,
    TEXT("Render fine water receivers with the live terrain lighting inputs."));

namespace
{
constexpr int32 UploadLimit = 8;
constexpr int32 RetirementLimit = 12;
constexpr int32 RecenterChunks = 4;
constexpr float EdgeFadeStart = 0.86f;
constexpr double ChunkCm = BlockCentimeters * ChunkEdge;

TAutoConsoleVariable<int32> CVarClipmapUploadKiB(TEXT("mcue.Clipmap.UploadKiBPerFrame"), 768,
    TEXT("Process-wide clipmap geometry upload budget in KiB per frame. One oversize tile can advance alone."));
TAutoConsoleVariable<int32> CVarClipmapBackend(TEXT("r.VoxGlint.Clipmap.Backend"), 1,
    TEXT("Distant terrain renderer. 0: Legacy tile components, 1: PackedArena. Capture locks keep the active backend."));
TAutoConsoleVariable<int32> CVarPyramidCache(TEXT("r.VoxGlint.Clipmap.PyramidCache"), 1,
    TEXT("Anvil clipmap storage. 0: legacy MCA reader. 1: voxel pyramid. Capture locks defer switching."));

TAutoConsoleVariable<int32> CVarIncrementalStreaming(TEXT("r.VoxGlint.Clipmap.IncrementalStreaming"), 1,
    TEXT("Pyramid streaming: 0 keeps the complete-layout path; 1 pages through the packed arena."));
TAutoConsoleVariable<float> CVarStreamHysteresis(TEXT("r.VoxGlint.Clipmap.RecenterHysteresis"), 0.5f,
    TEXT("Incremental ring recenter threshold in tile widths, applied before alignment to the parent ring."));

bool GetRequestedIncrementalStreaming()
{
    static const bool bInitialized = []
    {
        FString Value;
        if (FParse::Value(FCommandLine::Get(), TEXT("ClipmapIncrementalStreaming="), Value))
        {
            if (Value == TEXT("0") || Value == TEXT("1"))
                CVarIncrementalStreaming->Set(Value == TEXT("1") ? 1 : 0, ECVF_SetByCommandline);
            else UE_LOG(LogVoxelClipmap, Warning, TEXT("ClipmapIncrementalStreaming expects 0 or 1."));
        }
        return true;
    }();
    (void)bInitialized;
    return CVarIncrementalStreaming.GetValueOnGameThread() != 0;
}

bool GetRequestedPyramidCache()
{
    static const bool bInitialized = []
    {
        FString Value;
        if (FParse::Value(FCommandLine::Get(), TEXT("ClipmapPyramidCache="), Value))
        {
            if (Value == TEXT("0") || Value == TEXT("1"))
                CVarPyramidCache->Set(Value == TEXT("1") ? 1 : 0, ECVF_SetByCommandline);
            else UE_LOG(LogVoxelClipmap, Warning, TEXT("ClipmapPyramidCache expects 0 or 1."));
        }
        return true;
    }();
    (void)bInitialized;
    return CVarPyramidCache.GetValueOnGameThread() != 0;
}

EClipmapBackend GetRequestedBackend()
{
    static const bool bInitialized = []
    {
        FString Value;
        if (FParse::Value(FCommandLine::Get(), TEXT("ClipmapBackend="), Value))
        {
            if (Value == TEXT("0") || Value == TEXT("1"))
            {
                CVarClipmapBackend->Set(Value == TEXT("0") ? 0 : 1, ECVF_SetByCommandline);
            }
            else
            {
                UE_LOG(LogVoxelClipmap, Warning, TEXT("ClipmapBackend expects 0 (Legacy) or 1 (PackedArena)."));
            }
        }
        return true;
    }();
    (void)bInitialized;
    return CVarClipmapBackend.GetValueOnGameThread() == 0 ? EClipmapBackend::Legacy : EClipmapBackend::PackedArena;
}

int32 ChunkDistance(FIntPoint A, FIntPoint B)
{
    return FMath::Max(FMath::Abs(A.X - B.X), FMath::Abs(A.Y - B.Y));
}

FIntRect TileChunkBounds(const FTileKey& Key)
{
    const int32 Width = TileEdge * Key.GetVoxelSize() / ChunkEdge;
    const FIntPoint Base(Key.Coordinate.X * Width, Key.Coordinate.Z * Width);
    return FIntRect(Base, Base + FIntPoint(Width));
}

// Shared by all clipmap actors. A stalled RenderThread cannot accumulate several frames of uploads.
struct FUploadBudget
{
    bool TryClaim(int64 Bytes, int32 PresetKiB, bool bThrottleLoading)
    {
        if (Frame != GFrameCounter)
        {
            Frame = GFrameCounter;
            Remaining = Fence.IsFenceComplete() ? UploadLimit : 0;
            UsedBytes = 0;
        }
        int32 LimitKiB = (CVarClipmapUploadKiB->GetFlags() & ECVF_SetByMask) != ECVF_SetByConstructor
            ? CVarClipmapUploadKiB.GetValueOnGameThread() : PresetKiB;
        if (bThrottleLoading) LimitKiB = FMath::Min(LimitKiB, 768);
        const int64 Limit = int64(FMath::Max(1, LimitKiB)) * 1024;
        if (Remaining == 0 || (UsedBytes > 0 && UsedBytes + Bytes > Limit))
        {
            return false;
        }
        --Remaining;
        UsedBytes += Bytes;
        return true;
    }

    FRenderCommandFence Fence;
    uint64 Frame = MAX_uint64;
    int32 Remaining = 0;
    int64 UsedBytes = 0;
};

FUploadBudget GUploadBudget;

class FClipmapVisibility final : public FWorldSceneViewExtension
{
public:
    FClipmapVisibility(const FAutoRegister& AutoRegister, UWorld* World)
        : FWorldSceneViewExtension(AutoRegister, World) {}

    void SetupViewFamily(FSceneViewFamily&) override {}
    void SetupView(FSceneViewFamily&, FSceneView&) override {}
    void BeginRenderViewFamily(FSceneViewFamily&) override {}

    void PreRenderView_RenderThread(FRDGBuilder&, FSceneView& View) override
    {
        // Staged proxies already have cached draw commands. Keep them out of frustum
        // and HZB visibility until commit so an outgoing tile cannot seed their occlusion history.
        if (!Hidden.IsEmpty())
        {
            View.HiddenPrimitives.Append(Hidden);
        }
        if (!FullyMasked.IsEmpty())
        {
            View.HiddenPrimitives.Append(FullyMasked);
        }
    }

    TSet<FPrimitiveComponentId> Hidden;
    TSet<FPrimitiveComponentId> FullyMasked;
};

struct FResidentTile
{
    UClipmapTileComponent* Component;
    FXxHash128 Hash;
};

struct FResidentPackedTile
{
    FClipmapArenaAllocation Allocation;
    FXxHash128 Hash;
    FBox Bounds{ForceInit};
    TArray<FClipmapRingBrick> Bricks;
    int64 PayloadBytes = 0;
    int32 QuadCount = 0;
};

struct FStreamGpuPage
{
    FClipmapStreamReady Page;
    TOptional<FResidentPackedTile> Tile;
    int32 LogicalFinalDelta = 0;
};

struct FStreamDrawGroup
{
    TArray<FClipmapPageKey> Coarse, Final;
    TSet<FClipmapPageKey> Allocated;
    TSet<FClipmapPageKey> Displayed;
    TArray<FClipmapArenaAllocation> Retired;
    FClipmapRingGeometry DisplayedGeometry;
    uint64 DisplayedRevision = 0;
    uint64 PlanRevision = 0;
    uint64 ContentRevision = 0;
    bool bShowingFine = false;
    bool bNeedsPrune = false;
};

struct FStreamGroupPublication
{
    enum class EStage { TestFine, Collect, Prune };
    FIntPoint At = FIntPoint::ZeroValue;
    uint64 ContentRevision = 0;
    uint64 PlanRevision = 0;
    EStage Stage = EStage::TestFine;
    int32 Cursor = 0;
    bool bFine = false;
    TSet<FClipmapPageKey> Displayed;
    FClipmapRingGeometry Geometry;
    TArray<FClipmapPageKey> Candidates;
    TArray<FClipmapPageKey> Prune;
};

struct FStreamRenderBucket
{
    TArray<FTileKey> Keys[LevelCount];
    TArray<FClipmapRingRoute> Routes[LevelCount];
    TArray<FClipmapArenaAllocation> Retired;
    int32 CoarseTiles = 0;
};

constexpr int32 StreamBucketSpan = TileEdge << (LevelCount - 1);
constexpr int32 StreamBucketSpanChunks = StreamBucketSpan / ChunkEdge;

FIntPoint RenderBucketOfChunk(FIntPoint Column)
{
    return (Column - FIntPoint(FToroidalRingPageTable::PositiveMod(Column.X, StreamBucketSpanChunks),
        FToroidalRingPageTable::PositiveMod(Column.Y, StreamBucketSpanChunks))) / StreamBucketSpanChunks;
}

struct FTileVisibilityChange
{
    FTileRenderPtr Resources;
    FPrimitiveComponentId Id;
    bool bDrawn;
};

bool MatchesSurfaceMaterial(UMaterialInterface* Material)
{
    return Material && Material->GetMaterial()->MaterialDomain == MD_Surface
        && !Material->IsUsingWorldPositionOffset_Concurrent(SP_PCD3D_SM6)
        && Material->CheckMaterialUsage_Concurrent(MATUSAGE_StaticMesh);
}

bool MatchesMaterial(UMaterialInterface* Material, EBlendMode Blend)
{
    return MatchesSurfaceMaterial(Material) && Material->GetBlendMode() == Blend;
}

bool MatchesWaterMaterial(UMaterialInterface* Material)
{
    if (!MatchesSurfaceMaterial(Material)) return false;
    const EBlendMode Blend = Material->GetBlendMode();
    return (Blend == BLEND_Masked || Blend == BLEND_Opaque)
        && Material->GetShadingModels().HasOnlyShadingModel(MSM_SingleLayerWater);
}

struct FClipmapMaterials
{
    FClipmapMaterials() = default;
    explicit FClipmapMaterials(const AVoxelClipmapActor& Owner)
        : Terrain(Owner.TerrainMaterial.Get()), Edge(GetEdgeMaterial(Owner)), Water(Owner.WaterMaterial.Get()),
          bShadows(Owner.bCastLod0DynamicShadows)
    {
    }

    bool Matches(const AVoxelClipmapActor& Owner) const
    {
        return Terrain.Get() == Owner.TerrainMaterial && Edge.Get() == GetEdgeMaterial(Owner)
            && Water.Get() == Owner.WaterMaterial
            && bShadows == Owner.bCastLod0DynamicShadows;
    }

    bool IsUsable() const
    {
        return MatchesMaterial(Terrain.Get(), BLEND_Opaque) && (!Edge || MatchesMaterial(Edge.Get(), BLEND_Masked))
            && MatchesWaterMaterial(Water.Get());
    }

    TStrongObjectPtr<UMaterialInterface> Terrain;
    TStrongObjectPtr<UMaterialInterface> Edge;
    TStrongObjectPtr<UMaterialInterface> Water;
    bool bShadows = false;

private:
    static UMaterialInterface* GetEdgeMaterial(const AVoxelClipmapActor& Owner)
    {
        const AVoxelClipmapActor* Defaults = GetDefault<AVoxelClipmapActor>();
        // Preserve custom opaque terrain overrides unless they also supply a matching masked graph.
        return Owner.TerrainMaterial == Defaults->TerrainMaterial || Owner.TerrainEdgeMaterial != Defaults->TerrainEdgeMaterial
            ? Owner.TerrainEdgeMaterial.Get() : nullptr;
    }

};

UMaterialInstanceDynamic* CreateClipmapMaterial(UMaterialInterface* Parent, AVoxelClipmapActor& Owner,
    bool bOverworld, bool bDetail = true)
{
    UMaterialInstanceDynamic* Material = Parent ? UMaterialInstanceDynamic::Create(Parent, &Owner) : nullptr;
    if (Material && bOverworld)
    {
        Material->SetScalarParameterValue(TEXT("ClipmapOverworld"), 1.0f);
        Material->SetScalarParameterValue(TEXT("ClipmapSurfaceDetail"), bDetail ? 1.0f : 0.0f);
    }
    return Material;
}

struct FClipmapDrawLayout
{
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> MaskedMaterials() const
    {
        TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials{Edge.Get(), CoarseEdge.Get(), Water.Get()};
        Materials.Append(VoxyMaterials);
        return Materials;
    }

    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> SolidMaterials() const
    {
        TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials{Terrain.Get(), CoarseTerrain.Get(), Edge.Get(), CoarseEdge.Get()};
        Materials.Append(VoxyMaterials);
        return Materials;
    }

    FClipmapMaterials Parents;
    TStrongObjectPtr<UMaterialInstanceDynamic> Terrain, CoarseTerrain, Edge, CoarseEdge, Water;
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<4>> VoxyMaterials;
    TStrongObjectPtr<UTexture2D> SaveDistance;
    FIntPoint Center = FIntPoint::ZeroValue;
    int32 Radius = RadiusChunks;
    int32 OuterLod = LevelCount - 1;
    int32 MinY = MinBlockY, Height = MaxBlockY - MinBlockY;
    float SaveEdgeStart = -1.0f;
    float Ring0RadiusCm = float(16 * ChunkCm);
    bool bOpaqueInterior = false;
    bool bUsePackedRing0 = false;
};

void ApplyVisibilityChanges(TSharedRef<FClipmapVisibility, ESPMode::ThreadSafe> Visibility,
    TArray<FTileVisibilityChange>&& Changes)
{
    if (!Changes.IsEmpty())
    {
        ENQUEUE_RENDER_COMMAND(SwitchClipmapTiles)(
            [Visibility = MoveTemp(Visibility), Changes = MoveTemp(Changes)](FRHICommandListImmediate&)
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SwitchVisibility);
                for (const FTileVisibilityChange& Change : Changes)
                {
                    SetTileVisibility_RenderThread(Change.Resources, Change.bDrawn);
                    if (Change.bDrawn)
                    {
                        Visibility->Hidden.Remove(Change.Id);
                    }
                    else
                    {
                        Visibility->Hidden.Add(Change.Id);
                    }
                }
            });
    }
}
}

struct FClipmapStreamState
{
    void UpdateLoadedChunkBounds();

    void Reset()
    {
        Incremental.Reset();
        StreamGroups.Reset();
        PendingStreamGroups.Reset();
        AssignedStreamGroups.Reset();
        RetiringStreamGroupSets.Reset();
        PendingStreamPublication.Reset();
        StreamSlotReceipt.Reset();
        StreamSlotSequence = StreamSlotPlan = 0;
        StreamRenderBuckets.Reset();
        StreamResident.Reset();
        DirtyStreamGroups.Reset();
        DirtyStreamRenderBuckets.Reset();
        for (auto& Batch : StreamSubmitted) Batch.Reset();
        StreamAvailableColumns.Reset();
        StreamLastCamera.Reset();
        StreamLastCameraPosition.Reset();
        bRetainingTransfer = false;
        StreamPressure = {};
        StreamVisibleTiles = StreamDisplayedCoarseTiles = 0;
        StreamFinalBricks = StreamPendingFinalBricks = 0;
        bStreamCoverageReady = bStreamFinalCommitted = bStreamBudgetRejected = bStreamRefreshPending = false;
        StreamRefreshStartTiles = StreamRefreshStartBytes = 0;
        if (Cancellation)
        {
            Cancellation->Store(true);
        }
        Cancellation.Reset();
        BuildFuture = {};
        RequestedMaterials = {};
        for (const TMap<FTileKey, FResidentTile>* Set : {&Active, &Staged})
        {
            for (const auto& Tile : *Set)
            {
                Tile.Value.Component->DestroyComponent();
            }
        }
        for (UClipmapTileComponent* Tile : Retiring)
        {
            Tile->DestroyComponent();
        }
        Active.Reset();
        Staged.Reset();
        DestroyRingComponents();
        PackedActive.Reset();
        PackedStaged.Reset();
        PackedArena.Reset();
        ActiveArena.Reset();
        Retiring.Reset();
        Waiting.Empty();
        Reused.Reset();
        PendingSavedColumns.Reset();
        BuildingSavedColumns.Reset();
        LastRefreshedColumns.Reset();
        RefreshTiles.Reset();
        Visibility.Reset();
        ActiveDraw = {};
        PreparedDraw = {};
        MaskTexture.Reset();
        MaskChanges.Reset();
        MaskPixels.Reset();
        MaskAffected = FIntRect(0, 0, 0, 0);
        RoutedLoadedBounds = FIntRect(0, 0, 0, 0);
        MaskPreviousBounds = MaskCurrentBounds = FIntRect(0, 0, 0, 0);
        LoadedChunkSections.Reset();
        LoadedChunkBounds = FIntRect(0, 0, 0, 0);
        bMaskDirty = true;
        SourceStats = {};
        PreparedSourceStats = {};
        LodStatus = {};
        PlanningFlags = AttemptFlags = CommittedFlags = ELodFallbackFlags::None;
        Cursor = 0;
        bLayoutPending = false;
        bRefreshPending = false;
        bRestoreCached = false;
        bGeometryDirty = true;
        bBuildBlocked = false;
        NextBuild = DesiredBuild;
        RetryAfter = 0.0;
        Status = {};
        FullyMaskedTileCount = 0;
        FullyMaskedPackedTiles = 0;
    }

    void AbandonLayout()
    {
        TArray<FTileVisibilityChange> Hidden;
        for (const auto& Pair : Staged)
        {
            auto* Tile = Pair.Value.Component;
            Hidden.Add({Tile->GetTileResources(), Tile->GetPrimitiveSceneId(), false});
            Retiring.Add(Tile);
        }
        if (!Hidden.IsEmpty())
        {
            ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Hidden));
        }
        Staged.Reset();
        if (!PackedStaged.IsEmpty())
        {
            TArray<FClipmapArenaAllocation> Allocations;
            for (int32 Index = 0; Index < Waiting.Num(); ++Index)
            {
                const FClipmapArenaAllocation& Allocation = PackedStaged.FindChecked(Waiting[Index].Key).Allocation;
                if (Index < Cursor) Allocations.Add(Allocation);
                else PackedArena->FreeUnsubmitted(Allocation);
            }
            PackedArena->Retire(MoveTemp(Allocations));
            PackedStaged.Reset();
        }
        Reused.Reset();
        Waiting.Empty();
        PreparedDraw = {};
        RefreshTiles.Reset();
        Cursor = 0;
        bLayoutPending = false;
        bRefreshPending = false;
        bRestoreCached = false;
    }

    void BlockBuild()
    {
        bBuildBlocked = true;
        BlockedCenter = RequestedCenter;
    }

    void RetryAtLowerDetail(const FBuildSettings& Attempt, const TCHAR* Issue)
    {
        NextBuild = Attempt;
        if (Attempt.Policy == ELodExecutionPolicy::GameMode && NextBuild.ReduceDetail())
        {
            UE_LOG(LogVoxelClipmap, Warning,
                TEXT("Clipmap memory limit: %s requested_radius=%d effective_radius=%d density=%d max_voxel=%d (retry)."),
                Issue, DesiredBuild.Radius, NextBuild.Radius, NextBuild.DensityPercent, NextBuild.MaxVoxelSize);
        }
        else
        {
            BlockBuild();
            UE_LOG(LogVoxelClipmap, Warning,
                TEXT("Clipmap memory limit: %s requested_radius=%d effective_radius=%d (holding current layout)."),
                Issue, DesiredBuild.Radius, Status.CommittedLayouts ? ActiveDraw.Radius : 0);
        }
    }

    void RetireTiles()
    {
        if (Retiring.IsEmpty())
        {
            return;
        }
        TArray<FPrimitiveComponentId> Ids;
        const int32 Count = FMath::Min(RetirementLimit, Retiring.Num());
        for (int32 Index = 0; Index < Count; ++Index)
        {
            UClipmapTileComponent* Tile = Retiring.Pop(EAllowShrinking::No);
            Ids.Add(Tile->GetPrimitiveSceneId());
            Tile->DestroyComponent();
        }
        ENQUEUE_RENDER_COMMAND(ForgetRetiredClipmapTiles)(
            [Visibility = Visibility.ToSharedRef(), Ids = MoveTemp(Ids)](FRHICommandListImmediate&)
            {
                for (FPrimitiveComponentId Id : Ids)
                {
                    Visibility->Hidden.Remove(Id);
                }
            });
    }

    void ApplyNightLighting(UMaterialInstanceDynamic& Material, bool bEnergy, bool bMoon, bool bDirection) const
    {
        static const FName EnergyParam(TEXT("ClipmapBlockLightEnergy"));
        static const FName MoonParam(TEXT("ClipmapMoonIlluminance"));
        static const FName DirectionParam(TEXT("ClipmapMoonDirection"));
        if (bEnergy) Material.SetScalarParameterValue(EnergyParam, BlockLightEnergy);
        if (bMoon) Material.SetVectorParameterValue(MoonParam, MoonIlluminance);
        if (bDirection) Material.SetVectorParameterValue(DirectionParam, MoonDirection);
    }

    void ApplyEndKeyLighting(UMaterialInstanceDynamic& Material) const
    {
        static const FName KeyParam(TEXT("ClipmapEndKey"));
        static const FName ColorParam(TEXT("ClipmapEndKeyColor"));
        Material.SetVectorParameterValue(KeyParam, EndKeyDirectionAndIlluminance);
        Material.SetVectorParameterValue(ColorParam, EndKeyColor);
    }

    void ApplyWaterSimParameters(const FClipmapDrawLayout& Draw) const
    {
        UMaterialInstanceDynamic* Material = Draw.Water.Get();
        if (!WaterSim.bSet || !Material) return;
        if (UTexture* Derivatives = WaterSim.Derivatives.Get())
        {
            Material->SetTextureParameterValue(TEXT("DerivativesTex"), Derivatives);
        }
        if (UTexture* Moments = WaterSim.SlopeMoments.Get())
        {
            Material->SetTextureParameterValue(TEXT("SlopeMomentsTex"), Moments);
        }
        Material->SetScalarParameterValue(TEXT("WaterSimReady"), WaterSim.Ready);
        Material->SetScalarParameterValue(TEXT("WindStrength"), WaterSim.WindStrength);
        Material->SetScalarParameterValue(TEXT("WaterP2"), WaterSim.WaterP2);
        Material->SetScalarParameterValue(TEXT("WaterReflectionHaze"), WaterSim.ReflectionHaze);
        Material->SetScalarParameterValue(TEXT("LocalRain"), WaterSim.Rain);
        Material->SetVectorParameterValue(TEXT("WaterOpticalScale"), FLinearColor(WaterSim.OpticalScale.X, WaterSim.OpticalScale.Y, 0, 0));
        Material->SetVectorParameterValue(TEXT("WaterBoundaryInfo"), WaterSim.BoundaryInfo);
        Material->SetVectorParameterValue(TEXT("WaterBoundaryBounds"), WaterSim.BoundaryBounds);
        if (UTexture* BoundaryTint = WaterSim.BoundaryTint.Get())
        {
            Material->SetTextureParameterValue(TEXT("WaterBoundaryTint"), BoundaryTint);
        }
        if (const UMaterialInstanceDynamic* Near = WaterSim.NearWater.Get())
        {
            static const FName Scalars[] = {TEXT("WaterP1"), TEXT("WaterP3Enabled"), TEXT("WaterEyeInWater"), TEXT("StormWaterTurbidity"),
                TEXT("WaterSkyFallback"), TEXT("WaterNightReflectionEnabled"), TEXT("WaterNightMoonGlintScale"),
                TEXT("MoonAngularDiameterDegrees"), TEXT("SunCaustics"), TEXT("UseSceneCaustics"), TEXT("WaterReflectionHaze"),
                TEXT("PrecipGridValid"), TEXT("GlobalWaterRain"), TEXT("WaterRippleRain")};
            static const FName Vectors[] = {TEXT("WaterStrike"), TEXT("WaterSkyFlash"), TEXT("WaterNightMoon"),
                TEXT("WaterSunDirection"), TEXT("PrecipGridOrigin"), TEXT("WaterGridInfo"), TEXT("WaterRippleInfo")};
            static const FName Textures[] = {TEXT("CausticsTex"), TEXT("WaterNightProjection"), TEXT("PrecipGrid"),
                TEXT("WaterGrid"), TEXT("WaterField"), TEXT("WaterSurface"), TEXT("WaterRipple")};
            for (FName Name : Scalars)
            {
                float Value;
                if (Near->GetScalarParameterValue(FMaterialParameterInfo(Name), Value)) Material->SetScalarParameterValue(Name, Value);
            }
            for (FName Name : Vectors)
            {
                FLinearColor Value;
                if (Near->GetVectorParameterValue(FMaterialParameterInfo(Name), Value)) Material->SetVectorParameterValue(Name, Value);
            }
            for (FName Name : Textures)
            {
                UTexture* Value = nullptr;
                if (Near->GetTextureParameterValue(FMaterialParameterInfo(Name), Value) && Value)
                    Material->SetTextureParameterValue(Name, Value);
            }
        }
    }

    void ApplyRing0AtlasParameters(const FClipmapDrawLayout& Draw) const
    {
        const bool bEnable = Draw.bUsePackedRing0 && Ring0Atlas.IsValid() && !Ring0FaceLut.IsEmpty();
        const float FadeStart = Draw.Ring0RadiusCm * 0.82f;
        const float FadeEnd = Draw.Ring0RadiusCm * 0.98f;
        const FLinearColor FadeParam(FadeStart, FadeEnd, 0.0f, 0.0f);
        const float FineMode = bEnable ? (bAllLodTextures || NativeStream ? 2.0f : 1.0f) : 0.0f;
        // Mode 3 uses the same per-face 1x1 mip as the end of the fine ring fade.
        const float CoarseMode = bEnable ? (bAllLodTextures ? 2.0f : 3.0f) : 0.0f;
        TArray<UMaterialInstanceDynamic*, TInlineAllocator<6>> FineMaterials{Draw.Terrain.Get(), Draw.Edge.Get()};
        FineMaterials.Append(Draw.VoxyMaterials);
        for (UMaterialInstanceDynamic* Material : FineMaterials)
        {
            if (!Material) continue;
            if (Ring0Atlas)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapRing0Atlas"), Ring0Atlas.Get());
            }
            if (Ring0SourceRects)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapRing0SourceRects"), Ring0SourceRects.Get());
            }
            Material->SetScalarParameterValue(TEXT("ClipmapUseSourceRects"), bEnable && Ring0SourceRects ? 1.0f : 0.0f);
            Material->SetScalarParameterValue(TEXT("ClipmapUseRing0Atlas"), FineMode);
            Material->SetVectorParameterValue(TEXT("ClipmapRing0Fade"), FadeParam);
        }
        for (UMaterialInstanceDynamic* Material : {Draw.CoarseTerrain.Get(), Draw.CoarseEdge.Get()})
        {
            if (!Material) continue;
            if (Ring0Atlas)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapRing0Atlas"), Ring0Atlas.Get());
            }
            Material->SetScalarParameterValue(TEXT("ClipmapUseRing0Atlas"), CoarseMode);
            Material->SetVectorParameterValue(TEXT("ClipmapRing0Fade"), FadeParam);
        }
    }

    void ApplyLayoutParameters(const FClipmapDrawLayout& Draw)
    {
        const FVector2D WorldCenter(Draw.Center.Y * ChunkCm, -Draw.Center.X * ChunkCm);
        const FVector2f High(WorldCenter);
        const FVector2f Low(WorldCenter - FVector2D(High));
        const FLinearColor CenterHigh(High.X, High.Y, 0.0f, float(Draw.Radius * ChunkCm * EdgeFadeStart));
        const FLinearColor CenterLow(Low.X, Low.Y, 0.0f, float(Draw.Radius * ChunkCm));
        if (Draw.Terrain)
        {
            Draw.Terrain->SetVectorParameterValue(TEXT("ClipmapCenterHigh"), CenterHigh);
            Draw.Terrain->SetVectorParameterValue(TEXT("ClipmapCenterLow"), CenterLow);
        }
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (Material)
            {
                Material->SetVectorParameterValue(TEXT("ClipmapCenterHigh"), CenterHigh);
                Material->SetVectorParameterValue(TEXT("ClipmapCenterLow"), CenterLow);
                Material->SetScalarParameterValue(TEXT("ClipmapMinY"), float(Draw.MinY));
                Material->SetScalarParameterValue(TEXT("ClipmapSaveEdgeStart"), Draw.SaveEdgeStart);
                if (Draw.SaveDistance)
                {
                    Material->SetTextureParameterValue(TEXT("ClipmapSaveDistance"), Draw.SaveDistance.Get());
                }
            }
        }
        ApplyWaterSimParameters(Draw);
        ApplyRing0AtlasParameters(Draw);
        bMaskDirty = true;
        UploadChunkMask(Draw);
    }

    bool UploadChunkMask(const FClipmapDrawLayout& Draw)
    {
        if (Incremental || NativeStream) return UploadStreamChunkMask(Draw);
        if (!bUseLoadedChunks || !bMaskDirty || (!Draw.Edge && !Draw.Water)) { return false; }
        const int32 Edge = Draw.Radius * 2;
        struct FMaskUpload
        {
            FUpdateTextureRegion2D Region;
            TArray<uint32> Pixels;
        };
        auto* Upload = new FMaskUpload;
        Upload->Region = FUpdateTextureRegion2D(0, 0, 0, 0, Edge, Edge);
        Upload->Pixels.SetNumZeroed(Edge * Edge);
        int32 Count = 0;
        FIntPoint BoundsMin(MAX_int32), BoundsMax(MIN_int32);
        for (const auto& Pair : LoadedChunkSections)
        {
            if (Pair.Value == 0u) { continue; }
            const FIntPoint Relative = Pair.Key - Draw.Center;
            const FIntPoint Local = Relative + FIntPoint(Draw.Radius);
            if (uint32(Local.X) >= uint32(Edge) || uint32(Local.Y) >= uint32(Edge)) { continue; }
            Upload->Pixels[Local.X + Local.Y * Edge] = Pair.Value;
            BoundsMin.X = FMath::Min(BoundsMin.X, Relative.X);
            BoundsMin.Y = FMath::Min(BoundsMin.Y, Relative.Y);
            BoundsMax.X = FMath::Max(BoundsMax.X, Relative.X + 1);
            BoundsMax.Y = FMath::Max(BoundsMax.Y, Relative.Y + 1);
            ++Count;
        }
        if (!MaskTexture || MaskTexture->GetSizeX() != Edge || MaskTexture->GetPixelFormat() != PF_R8G8B8A8)
        {
            MaskTexture.Reset(UTexture2D::CreateTransient(Edge, Edge, PF_R8G8B8A8));
            if (!MaskTexture) { delete Upload; return false; }
            MaskTexture->SRGB = false;
            MaskTexture->NeverStream = true;
            MaskTexture->Filter = TF_Nearest;
            MaskTexture->UpdateResource();
        }
        MaskTexture->UpdateTextureRegions(0, 1, &Upload->Region, uint32(Edge) * sizeof(uint32), sizeof(uint32),
            reinterpret_cast<uint8*>(Upload->Pixels.GetData()),
            [Upload](uint8*, const FUpdateTextureRegion2D*) { delete Upload; });
        const FLinearColor Bounds = Count ? FLinearColor(BoundsMin.X, BoundsMin.Y, BoundsMax.X, BoundsMax.Y)
            : FLinearColor(0, 0, 0, 0);
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (Material)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapLoadedChunks"), MaskTexture.Get());
                Material->SetVectorParameterValue(TEXT("ClipmapLoadedBounds"), Bounds);
                Material->SetScalarParameterValue(TEXT("ClipmapMinY"), float(Draw.MinY));
                Material->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
            }
        }
        Status.MaskedChunks = Count;
        MaskCenter = Draw.Center;
        MaskMinY = Draw.MinY;
        bMaskDirty = false;
        return true;
    }


    bool UploadStreamChunkMask(const FClipmapDrawLayout& Draw)
    {
        if (!bUseLoadedChunks || !bMaskDirty || (!Draw.Edge && !Draw.Water)) return false;
        static const bool bTraceMask = FParse::Param(FCommandLine::Get(), TEXT("ClipmapNearMaskTrace"));
        const int32 Edge = Draw.Radius * 2;
        const FIntPoint Origin = Draw.Center - FIntPoint(Draw.Radius);
        const bool bNewSize = !MaskTexture || MaskTexture->GetSizeX() != Edge
            || MaskTexture->GetPixelFormat() != PF_R8G8B8A8;
        const bool bFull = bNewSize || MaskCenter != Draw.Center || MaskMinY != Draw.MinY || MaskPixels.Num() != Edge * Edge;
        if (bNewSize)
        {
            MaskTexture.Reset(UTexture2D::CreateTransient(Edge, Edge, PF_R8G8B8A8));
            if (!MaskTexture) return false;
            MaskTexture->SRGB = false;
            MaskTexture->NeverStream = true;
            MaskTexture->Filter = TF_Nearest;
            MaskTexture->UpdateResource();
        }
        int32 Count = bFull ? 0 : Status.MaskedChunks;
        FIntPoint Min(Edge), Max(0);
        TArray<FIntPoint> NewlyMasked;
        if (bFull)
        {
            MaskCenter = Draw.Center;
            MaskMinY = Draw.MinY;
            MaskPixels.Empty();
            MaskPixels.SetNumZeroed(Edge * Edge);
            for (const auto& Pair : LoadedChunkSections)
            {
                if (Pair.Value == 0u) continue;
                const FIntPoint Pixel = Pair.Key - Origin;
                if (uint32(Pixel.X) >= uint32(Edge) || uint32(Pixel.Y) >= uint32(Edge)) continue;
                MaskPixels[Pixel.X + Pixel.Y * Edge] = Pair.Value;
                if (bTraceMask) NewlyMasked.Add(Pair.Key);
                ++Count;
            }
            Min = FIntPoint(0);
            Max = FIntPoint(Edge);
        }
        else
        {
            for (FIntPoint Chunk : MaskChanges)
            {
                const FIntPoint Pixel = Chunk - Origin;
                if (uint32(Pixel.X) >= uint32(Edge) || uint32(Pixel.Y) >= uint32(Edge)) continue;
                uint32& Old = MaskPixels[Pixel.X + Pixel.Y * Edge];
                const uint32 Now = LoadedChunkSections.FindRef(Chunk);
                if (Now == Old) continue;
                if ((Old == 0u) != (Now == 0u)) Count += Now ? 1 : -1;
                if (bTraceMask && Old == 0u && Now != 0u) NewlyMasked.Add(Chunk);
                Old = Now;
                Min.X = FMath::Min(Min.X, Pixel.X);
                Min.Y = FMath::Min(Min.Y, Pixel.Y);
                Max.X = FMath::Max(Max.X, Pixel.X + 1);
                Max.Y = FMath::Max(Max.Y, Pixel.Y + 1);
            }
        }
        MaskChanges.Reset();
        bMaskDirty = false;
        if (Max.X <= Min.X || Max.Y <= Min.Y) return false;

        struct FMaskUpload
        {
            FUpdateTextureRegion2D Region;
            TArray<uint32> Pixels;
        };
        auto* Upload = new FMaskUpload;
        const FIntPoint Size = Max - Min;
        Upload->Region = FUpdateTextureRegion2D(Min.X, Min.Y, 0, 0, Size.X, Size.Y);
        Upload->Pixels.SetNumUninitialized(Size.X * Size.Y);
        for (int32 Row = 0; Row < Size.Y; ++Row)
        {
            FMemory::Memcpy(Upload->Pixels.GetData() + Row * Size.X, MaskPixels.GetData() + (Min.Y + Row) * Edge + Min.X,
                size_t(Size.X) * sizeof(uint32));
        }
        MaskTexture->UpdateTextureRegions(0, 1, &Upload->Region, uint32(Size.X) * sizeof(uint32), sizeof(uint32),
            reinterpret_cast<uint8*>(Upload->Pixels.GetData()),
            [Upload](uint8*, const FUpdateTextureRegion2D*) { delete Upload; });
        if (bTraceMask)
        {
            const uint64 SubmitFrame = GFrameCounter, Epoch = SourceEpoch;
            ENQUEUE_RENDER_COMMAND(ClipmapNearMaskPublished)(
                [SubmitFrame, Epoch, Origin, Min, Max, Columns = MoveTemp(NewlyMasked)](FRHICommandListImmediate&)
                {
                    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_NearMaskReadyRT);
                    UE_LOG(LogVoxelClipmap, Display,
                        TEXT("Clipmap near mask ordered: gt=%llu rt=%u origin=(%d,%d) pixels=(%d,%d)-(%d,%d)"),
                        SubmitFrame, GFrameNumberRenderThread, Origin.X, Origin.Y, Min.X, Min.Y, Max.X, Max.Y);
                    for (const FIntPoint Column : Columns)
                    {
                        UE_LOG(LogVoxelClipmap, Display,
                            TEXT("Clipmap near mask set: epoch=%llu gt=%llu rt=%u column=(%d,%d)"),
                            Epoch, SubmitFrame, GFrameNumberRenderThread, Column.X, Column.Y);
                    }
                });
        }
        MaskAffected = bFull ? LoadedChunkBounds : FIntRect(Origin + Min, Origin + Max);
        if (RoutedLoadedBounds != LoadedChunkBounds)
        {
            MaskPreviousBounds = RoutedLoadedBounds;
            MaskCurrentBounds = LoadedChunkBounds;
        }
        RoutedLoadedBounds = LoadedChunkBounds;
        const auto Relative = [&](FIntPoint At)
        {
            At -= Draw.Center;
            return FIntPoint(FMath::Clamp(At.X, -Draw.Radius, Draw.Radius),
                FMath::Clamp(At.Y, -Draw.Radius, Draw.Radius));
        };
        const FIntPoint Begin = Relative(LoadedChunkBounds.Min);
        const FIntPoint End = Relative(LoadedChunkBounds.Max);
        const FLinearColor Bounds = Count ? FLinearColor(Begin.X, Begin.Y, End.X, End.Y) : FLinearColor(0, 0, 0, 0);
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (!Material) continue;
            Material->SetTextureParameterValue(TEXT("ClipmapLoadedChunks"), MaskTexture.Get());
            Material->SetVectorParameterValue(TEXT("ClipmapLoadedBounds"), Bounds);
            Material->SetScalarParameterValue(TEXT("ClipmapMinY"), float(Draw.MinY));
            Material->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
        }
        Status.MaskedChunks = Count;
        if (&Draw == &NativeDraw) ++NativeMaskRevision;
        return true;
    }

    void HideFullyMaskedTiles()
    {
        if (!bUseLoadedChunks || !Visibility) { return; }
        TSet<FPrimitiveComponentId> Hidden;
        for (const auto& Pair : Active)
        {
            if (IsFullyMasked(Pair.Key)) { Hidden.Add(Pair.Value.Component->GetPrimitiveSceneId()); }
        }
        FullyMaskedTileCount = Hidden.Num();
        ENQUEUE_RENDER_COMMAND(ClipmapHideCoveredTiles)(
            [Extension = Visibility.ToSharedRef(), Hidden = MoveTemp(Hidden)](FRHICommandListImmediate&) mutable
            {
                Extension->FullyMasked = MoveTemp(Hidden);
            });
    }

    uint32 RequiredSectionMask(const FTileKey& Key) const
    {
        const int32 SpanBlocks = TileEdge * Key.GetVoxelSize();
        const int32 FirstSection = FMath::Clamp((Key.Coordinate.Y * SpanBlocks) / ChunkEdge, 0, 31);
        const int32 MaxYOffset = FMath::Min((Key.Coordinate.Y + 1) * SpanBlocks, ActiveDraw.Height);
        const int32 EndSection = FMath::Clamp(FMath::DivideAndRoundUp(MaxYOffset, ChunkEdge), FirstSection, 32);
        uint32 Mask = 0u;
        for (int32 Section = FirstSection; Section < EndSection; ++Section)
        {
            Mask |= (1u << uint32(Section));
        }
        return Mask;
    }

    bool IsFullyMasked(const FTileKey& Key) const
    {
        const FIntRect Bounds = TileChunkBounds(Key);
        const int32 Width = Bounds.Width();
        if (!bUseLoadedChunks || Width * Width > LoadedChunkSections.Num() || !Bounds.Intersect(LoadedChunkBounds)) return false;
        const uint32 Required = RequiredSectionMask(Key);
        if (Required == 0u) return false;
        for (int32 Z = Bounds.Min.Y; Z < Bounds.Max.Y; ++Z)
        {
            for (int32 X = Bounds.Min.X; X < Bounds.Max.X; ++X)
            {
                if ((LoadedChunkSections.FindRef(FIntPoint(X, Z)) & Required) != Required) return false;
            }
        }
        return true;
    }

    UMaterialInterface& TerrainFor(const FTileKey& Key, const FClipmapDrawLayout& Draw) const
    {
        UMaterialInterface* Edge = Key.Lod >= 1 && Draw.CoarseEdge ? Draw.CoarseEdge.Get() : Draw.Edge.Get();
        if (Edge && !Draw.bOpaqueInterior && (bUseLoadedChunks || Key.Lod == Draw.OuterLod))
        {
            return *Edge;
        }
        if (Edge)
        {
            const FIntRect Bounds = TileChunkBounds(Key);
            const int32 MaxDistance = FMath::Max(ChunkDistance(Bounds.Min, Draw.Center), ChunkDistance(Bounds.Max, Draw.Center));
            const bool bTouchesLive = bUseLoadedChunks && LoadedChunkBounds.Width() > 0 && Bounds.Intersect(LoadedChunkBounds);
            if (bTouchesLive || MaxDistance > Draw.Radius * EdgeFadeStart
                || (Draw.SaveDistance && MaxDistance > Draw.SaveEdgeStart / ChunkCm))
            {
                return *Edge;
            }
        }
        UMaterialInterface* Terrain = Key.Lod >= 1 && Draw.CoarseTerrain ? Draw.CoarseTerrain.Get() : Draw.Terrain.Get();
        return *(Terrain ? Terrain : Draw.Parents.Terrain.Get());
    }

    UMaterialInterface& WaterFor(const FClipmapDrawLayout& Draw) const
    {
        return *Draw.Water;
    }

    void RefreshActiveMaterials()
    {
        for (const auto& Pair : Active)
        {
            UClipmapTileComponent& Tile = *Pair.Value.Component;
            Tile.SetTileMaterials(TerrainFor(Pair.Key, ActiveDraw), WaterFor(ActiveDraw));
        }
        if (Incremental)
        {
            RefreshStreamRoutes();
            return;
        }
        FullyMaskedPackedTiles = 0;
        for (UClipmapRingComponent* Ring : Rings)
        {
            TArray<FClipmapRingRoute> Routes;
            const TArray<FClipmapRingTile>& Tiles = Ring->GetRingGeometry().Tiles;
            Routes.Reserve(Tiles.Num());
            for (int32 Index = 0; Index < Tiles.Num(); ++Index)
            {
                const FTileKey& Key = Tiles[Index].Key;
                const FClipmapRingRoute Route{Ring->FindMaterial(TerrainFor(Key, ActiveDraw)),
                    Ring->FindMaterial(WaterFor(ActiveDraw)), IsFullyMasked(Key)};
                check(Route.Terrain != INDEX_NONE && Route.Water != INDEX_NONE);
                FullyMaskedPackedTiles += int32(Route.bFullyMasked);
                Routes.Add(Route);
            }
            Ring->SetRoutes(MoveTemp(Routes));
        }
    }

    void DestroyRingComponents(uint32 LodMask = MAX_uint32)
    {
        for (int32 Index = Rings.Num() - 1; Index >= 0; --Index)
        {
            UClipmapRingComponent* Ring = Rings[Index];
            if (!Ring->IsStreamingRing() && !(LodMask & (1u << Ring->GetRingGeometry().Tiles[0].Key.Lod))) continue;
            Ring->DestroyComponent();
            Rings.RemoveAtSwap(Index, EAllowShrinking::No);
        }
        FullyMaskedPackedTiles = 0;
    }

    void RetirePackedLayout()
    {
        DestroyRingComponents();
        if (ActiveArena)
        {
            TArray<FClipmapArenaAllocation> Retire;
            for (const auto& Pair : PackedActive) Retire.Add(Pair.Value.Allocation);
            ActiveArena->Retire(MoveTemp(Retire));
        }
        PackedActive.Reset();
        ActiveArena.Reset();
        PackedArena.Reset();
        LodStatus.Packed = {};
    }

    FResidentPackedTile MakePackedResident(const FTileMesh& Mesh, const FClipmapArenaAllocation& Allocation)
    {
        const double Scale = Mesh.Key.GetVoxelSize() * BlockCentimeters;
        const FVector Origin = FVector(Mesh.Origin.Z, -double(Mesh.Origin.X), Mesh.Origin.Y) * BlockCentimeters;
        const auto WorldBounds = [&Origin, Scale](const FBox3f& Local)
        {
            return FBox(Origin + FVector(Local.Min) * Scale, Origin + FVector(Local.Max) * Scale)
                .ExpandBy(FMath::Max(2.0, Scale / 64.0));
        };
        FResidentPackedTile Resident;
        Resident.Hash = Mesh.MeshHash;
        Resident.Allocation = Allocation;
        Resident.Bounds = WorldBounds(Mesh.LocalBounds);
        Resident.PayloadBytes = Mesh.Packed->GetGpuBytes();
        Resident.QuadCount = Mesh.Packed->Quads.Num();
        Resident.Bricks.Reserve(Mesh.Packed->Bricks.Num());
        for (const FPackedClipmapBrick& Brick : Mesh.Packed->Bricks)
        {
            const uint32 FirstQuad = Allocation.QuadBytes.Start / sizeof(FPackedClipmapQuad) + Brick.FirstQuad;
            Resident.Bricks.Add({WorldBounds(Brick.LocalBounds), FirstQuad, uint32(Brick.QuadCount), Brick.Channel});
        }
        return Resident;
    }

    bool PreparePacked(AVoxelClipmapActor& Owner, const FBuildStats& Stats)
    {
        const int64 Limit = PreparedBuild.MemoryBudgetBytes;
        const int32 BrickCap = PreparedBuild.CandidateTileLimit;
        if (!PackedArena || !PackedArena->Matches(Limit, BrickCap))
        {
            PackedArena = ActiveArena && ActiveArena->Matches(Limit, BrickCap) ? ActiveArena
                : FClipmapArena::Create(Limit, BrickCap, Owner.GetWorld()->Scene->GetFeatureLevel());
            if (PackedArena && PackedArena != ActiveArena)
            {
                if (!DynamicMaterialProps.IsEmpty()) PackedArena->UpdateMaterialLut(DynamicMaterialProps);
                if (!Ring0FaceLut.IsEmpty())
                {
                    PackedArena->UpdateRing0FaceLut(Ring0FaceLut);
                }
            }
        }
        if (!PackedArena)
        {
            AbandonLayout();
            return false;
        }
        int32 Pending = 0;
        for (int32 Index = 0; Index < Waiting.Num(); ++Index)
        {
            FTileMesh& Mesh = Waiting[Index];
            const FResidentPackedTile* Old = PackedArena == ActiveArena ? PackedActive.Find(Mesh.Key) : nullptr;
            if (Old && Old->Hash == Mesh.MeshHash)
            {
                Reused.Add(Mesh.Key);
                Mesh = FTileMesh{};
                continue;
            }
            FClipmapArenaAllocation Allocation;
            if (!PackedArena->Allocate(*Mesh.Packed, Allocation))
            {
                UE_LOG(LogVoxelClipmap, Warning,
                    TEXT("Clipmap arena exhausted: use=%lld reserve=%lld needed_quad=%lld needed_bricks=%d budget=%lld fragmentation=%.4f"),
                    PackedArena->GetUsedBytes(), PackedArena->GetReservedBytes(), Mesh.Packed->GetQuadBytes(),
                    Mesh.Packed->Bricks.Num(), Limit, PackedArena->GetFragmentation());
                for (const auto& Pair : PackedStaged) PackedArena->FreeUnsubmitted(Pair.Value.Allocation);
                PackedStaged.Reset();
                AbandonLayout();
                return false;
            }
            PackedStaged.Add(Mesh.Key, MakePackedResident(Mesh, Allocation));
            if (Index != Pending) Waiting[Pending] = MoveTemp(Mesh);
            ++Pending;
        }
        Waiting.SetNum(Pending, EAllowShrinking::Yes);
        PreparedGpuBytes = Stats.BufferBytes;
        PreparedPackedBricks = Stats.PackedSubBricks;
        PreparedPackedQuads = Stats.PackedQuads;
        return true;
    }

    void RegisterRingComponents(AVoxelClipmapActor& Owner, uint32 LodMask = MAX_uint32)
    {
        TArray<UMaterialInterface*> Materials;
        for (UMaterialInterface* Material : {ActiveDraw.Terrain.Get(), ActiveDraw.CoarseTerrain.Get(), ActiveDraw.Edge.Get(),
            ActiveDraw.CoarseEdge.Get(), ActiveDraw.Water.Get()})
        {
            if (Material) Materials.AddUnique(Material);
        }
        Materials.AddUnique(ActiveDraw.Parents.Terrain.Get());
        FClipmapRingGeometry Geometry[MaxLevelCount];
        TArray<FClipmapRingRoute> Routes[MaxLevelCount];
        for (const auto& Pair : PackedActive)
        {
            const FTileKey& Key = Pair.Key;
            if (!(LodMask & (1u << Key.Lod))) continue;
            const FResidentPackedTile& Tile = Pair.Value;
            FClipmapRingGeometry& Ring = Geometry[Key.Lod];
            Ring.Tiles.Add({Key, Tile.Bounds, Tile.Allocation, Ring.Bricks.Num(), Tile.Bricks.Num()});
            Ring.Bricks.Append(Tile.Bricks);
            Ring.WorldBounds += Tile.Bounds;
            const FClipmapRingRoute Route{Materials.IndexOfByKey(&TerrainFor(Key, ActiveDraw)),
                Materials.IndexOfByKey(&WaterFor(ActiveDraw)), IsFullyMasked(Key)};
            check(Route.Terrain != INDEX_NONE && Route.Water != INDEX_NONE);
            FullyMaskedPackedTiles += Route.bFullyMasked;
            Routes[Key.Lod].Add(Route);
        }
        const FIntVector Origin(ActiveDraw.Center.X * ChunkEdge, 0, ActiveDraw.Center.Y * ChunkEdge);
        for (int32 Lod = 0; Lod < MaxLevelCount; ++Lod)
        {
            if (Geometry[Lod].Tiles.IsEmpty()) continue;
            UClipmapRingComponent* Ring = NewObject<UClipmapRingComponent>(&Owner, NAME_None, RF_Transient);
            Owner.AddInstanceComponent(Ring);
            Ring->Initialize(ActiveArena, Origin, MoveTemp(Geometry[Lod]), Materials, MoveTemp(Routes[Lod]),
                ActiveDraw.Parents.bShadows && Lod == 0);
            Ring->RegisterComponent();
            Rings.Add(Ring);
        }
    }

    bool PrepareRefresh(FBuildResult&& Built, const FVector& Camera, AVoxelClipmapActor& Owner)
    {
        PreparedBuild = Built.Settings;
        PreparedDraw = ActiveDraw;
        Waiting = MoveTemp(Built.Tiles);
        RefreshTiles = MoveTemp(Built.RefreshedTiles);
        PreparedRefreshFlags = Built.FallbackFlags;
        LodStatus.LastRefreshSource = Built.Stats.Source;
        if (!PreparePacked(Owner, Built.Stats)) return false;
        RefreshUploadBytes = 0;
        for (const FTileMesh& Mesh : Waiting) RefreshUploadBytes += Mesh.Packed->GetGpuBytes();
        SortWaiting(Camera);
        bRefreshPending = true;
        bLayoutPending = true;
        return true;
    }

    bool Prepare(FBuildResult&& Built, const FVector& Camera, AVoxelClipmapActor& Owner)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PrepareLayout);
        PreparedBuild = Built.Settings;
        PreparedDraw = ActiveDraw;
        PreparedDraw.Center = RequestedCenter;
        PreparedDraw.Radius = PreparedBuild.Radius;
        PreparedDraw.OuterLod = Built.OuterLod;
        PreparedDraw.MinY = Built.DimensionMinY;
        PreparedDraw.Height = Built.DimensionHeight;
        bRestoreCached = Built.bLayoutCacheHit && !Status.CommittedLayouts
            && (CVarClipmapUploadKiB->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor;
        bPreparedLayoutCacheHit = Built.bLayoutCacheHit;
        bPreparedSavedColumnsDeferred = Built.bDeferredSavedColumns;
        const bool bOverworld = Source->UsesOverworldPresentation();
        PreparedDraw.bUsePackedRing0 = bOverworld && PreparedBuild.Backend == EClipmapBackend::PackedArena;
        if (Incremental)
        {
            const FIntRect& Band0 = Incremental->GetFinalPlan().Bands[0];
            PreparedDraw.Ring0RadiusCm = Band0.Width() > 0
                ? float(Band0.Width()) * 0.5f * BlockCentimeters : float(16 * ChunkCm);
        }
        else
        {
            TArray<int32, TInlineAllocator<MaxLevelCount>> BandRadii;
            GetClipmapBandRadii(PreparedBuild, Source->NeedsFullResolutionJoin(), Source->UsesSaveWaterSurfaces(), BandRadii);
            const int32 Ring0Chunks = BandRadii.IsEmpty() ? 16 : BandRadii[0];
            PreparedDraw.Ring0RadiusCm = float(Ring0Chunks * ChunkCm);
        }
        const AVoxelClipmapActor* Defaults = GetDefault<AVoxelClipmapActor>();
        PreparedDraw.bOpaqueInterior = bOverworld && RequestedMaterials.Terrain.Get() == Defaults->TerrainMaterial
            && RequestedMaterials.Edge.Get() == Defaults->TerrainEdgeMaterial;
        if (RequestedMaterials.Terrain.Get() != ActiveDraw.Parents.Terrain.Get())
        {
            PreparedDraw.Terrain.Reset(CreateClipmapMaterial(RequestedMaterials.Terrain.Get(), Owner, bOverworld));
            PreparedDraw.CoarseTerrain.Reset(bOverworld ? CreateClipmapMaterial(RequestedMaterials.Terrain.Get(), Owner, true, false) : nullptr);
            if (PreparedDraw.bOpaqueInterior && bUseLoadedChunks)
            {
                PreparedDraw.Terrain->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
                PreparedDraw.CoarseTerrain->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
            }
        }
        if (RequestedMaterials.Edge.Get() != ActiveDraw.Parents.Edge.Get())
        {
            PreparedDraw.Edge.Reset(CreateClipmapMaterial(RequestedMaterials.Edge.Get(), Owner, bOverworld));
            PreparedDraw.CoarseEdge.Reset(bOverworld ? CreateClipmapMaterial(RequestedMaterials.Edge.Get(), Owner, true, false) : nullptr);
        }
        if (RequestedMaterials.Water.Get() != ActiveDraw.Parents.Water.Get())
        {
            PreparedDraw.Water.Reset(CreateClipmapMaterial(RequestedMaterials.Water.Get(), Owner, bOverworld));
        }
        const auto ActiveMaterials = ActiveDraw.SolidMaterials();
        for (UMaterialInstanceDynamic* Material : PreparedDraw.SolidMaterials())
        {
            if (Material && !ActiveMaterials.Contains(Material))
            {
                ApplyNightLighting(*Material, true, true, true);
                if (EndKeyDirectionAndIlluminance.A > 0.0f) ApplyEndKeyLighting(*Material);
            }
        }
        ApplyWaterSimParameters(PreparedDraw);
        ApplyRing0AtlasParameters(PreparedDraw);
        PreparedDraw.SaveDistance.Reset();
        PreparedDraw.SaveEdgeStart = -1.0f;
        if (bOverworld && !Built.SaveEdgeDistance.IsEmpty())
        {
            const int32 Width = PreparedBuild.Radius * 2;
            check(Built.SaveEdgeDistance.Num() == Width * Width);
            PreparedDraw.SaveDistance.Reset(UTexture2D::CreateTransient(Width, Width, PF_G8));
            if (PreparedDraw.SaveDistance)
            {
                UTexture2D& Texture = *PreparedDraw.SaveDistance;
                Texture.SRGB = false;
                Texture.NeverStream = true;
                Texture.Filter = TF_Bilinear;
                Texture.AddressX = Texture.AddressY = TA_Clamp;
                FTexture2DMipMap& Mip = Texture.GetPlatformData()->Mips[0];
                FMemory::Memcpy(Mip.BulkData.Lock(LOCK_READ_WRITE), Built.SaveEdgeDistance.GetData(), Built.SaveEdgeDistance.Num());
                Mip.BulkData.Unlock();
                Texture.UpdateResource();
                PreparedDraw.SaveEdgeStart = float(Built.SaveEdgeInnerChunks * ChunkCm);
            }
        }
        PreparedDraw.Parents = MoveTemp(RequestedMaterials);
        PreparedSourceStats = Built.Stats.Source;
        Waiting = MoveTemp(Built.Tiles);
        if (PreparedBuild.Backend == EClipmapBackend::PackedArena)
        {
            if (!PreparePacked(Owner, Built.Stats)) return false;
            SortWaiting(Camera);
            bLayoutPending = true;
            UE_LOG(LogVoxelClipmap, Display,
                TEXT("PackedArena built (%d,%d) worker_ms=%.1f uploads=%d reused=%d quads=%lld sub_bricks=%d payload=%lld used=%lld reserved=%lld"),
                RequestedCenter.X, RequestedCenter.Y, Built.Stats.WorkerMs, Waiting.Num(), Reused.Num(),
                PreparedPackedQuads, PreparedPackedBricks, PreparedGpuBytes, PackedArena->GetUsedBytes(), PackedArena->GetReservedBytes());
            return true;
        }
        int32 Pending = 0;
        int64 WaitingBytes = 0;
        PreparedGpuBytes = 0;
        for (int32 Index = 0; Index < Waiting.Num(); ++Index)
        {
            FTileMesh& Mesh = Waiting[Index];
            check(Mesh.LocalBounds.IsValid);
            const int64 Bytes = Mesh.Solid.GetUploadBytes() + Mesh.Water.GetUploadBytes();
            PreparedGpuBytes += Bytes;
            const FResidentTile* Old = Active.Find(Mesh.Key);
            if (Old && Old->Hash == Mesh.MeshHash
                && bool(Old->Component->bCastDynamicShadow) == (PreparedDraw.Parents.bShadows && Mesh.Key.Lod == 0))
            {
                Reused.Add(Mesh.Key);
                Mesh = FTileMesh{};
            }
            else
            {
                WaitingBytes += Bytes;
                if (Pending != Index) Waiting[Pending] = MoveTemp(Mesh);
                ++Pending;
            }
        }
        Waiting.SetNum(Pending, EAllowShrinking::Yes);
        if (PreparedBuild.bLimitLayoutMemory)
        {
            const int64 ResidentBytes = Owner.GetGeometryStatus().ResidentBufferBytes;
            if (ResidentBytes + WaitingBytes > PreparedBuild.MemoryBudgetBytes)
            {
                UE_LOG(LogVoxelClipmap, Log, TEXT("Clipmap buffer budget: resident=%lld pending=%lld limit=%lld."),
                    ResidentBytes, WaitingBytes, PreparedBuild.MemoryBudgetBytes);
                AbandonLayout();
                return false;
            }
        }
        if (Status.CommittedLayouts == 0)
        {
            ApplyLayoutParameters(PreparedDraw);
        }
        SortWaiting(Camera);
        bLayoutPending = true;
        UE_LOG(LogVoxelClipmap, Log, TEXT("Built (%d,%d) in %.1f ms: %d uploads, %d reused, %lld packed bytes, save edge starts after %.1f chunks"),
            RequestedCenter.X, RequestedCenter.Y, Built.Stats.WorkerMs, Waiting.Num(), Reused.Num(), Built.Stats.BufferBytes,
            PreparedDraw.SaveEdgeStart >= 0.0f ? PreparedDraw.SaveEdgeStart / ChunkCm : -1.0);
        return true;
    }

    void SortWaiting(const FVector& Camera)
    {
        const FVector Eye = FVector(-Camera.Y, Camera.Z, Camera.X) / BlockCentimeters;
        const auto DistanceSquared = [&Eye](const FTileMesh& Mesh)
        {
            const double HalfSpan = 0.5 * TileEdge * Mesh.Key.GetVoxelSize();
            return FVector::DistSquared(Eye, FVector(Mesh.Origin) + FVector(HalfSpan));
        };
        Waiting.Sort([&DistanceSquared](const FTileMesh& A, const FTileMesh& B)
        {
            return DistanceSquared(A) < DistanceSquared(B);
        });
        Cursor = 0;
    }

    void UploadTiles(AVoxelClipmapActor& Owner)
    {
        if (bRestoreCached)
        {
            for (int32 Slot = 0; Slot < ClipmapStagingSlots && Cursor < Waiting.Num(); ++Slot)
            {
                const int32 Before = Cursor;
                UploadPackedTiles(Waiting.Num() - Cursor, false, true);
                if (Before == Cursor) break;
            }
            return;
        }
        const bool bThrottleLoading = PreparedBuild.ShouldThrottleLoading();
        const int32 EffectiveTileLimit = bThrottleLoading ? FMath::Min(Owner.MaxTilesPerFrame, 6)
            : Owner.MaxTilesPerFrame;
        const int32 PerActorRemaining = FMath::Max(0, FMath::Clamp(EffectiveTileLimit, 1, UploadLimit) - Status.UploadedThisFrame);
        const int32 CandidateCount = FMath::Min(Waiting.Num() - Cursor, PerActorRemaining);
        if (!CandidateCount)
        {
            return;
        }
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SubmitUploads);
        if (PreparedBuild.Backend == EClipmapBackend::PackedArena)
        {
            UploadPackedTiles(CandidateCount, bThrottleLoading);
            return;
        }
        TArray<FTileUpload> Uploads;
        TArray<UClipmapTileComponent*, TInlineAllocator<UploadLimit>> Components;
        Uploads.Reserve(CandidateCount);
        int64 BatchBytes = 0;
        const bool bShowImmediately = Status.CommittedLayouts == 0 && !bUseLoadedChunks;
        UWorld* World = Owner.GetWorld();
        for (int32 Index = 0; Index < CandidateCount; ++Index)
        {
            FTileMesh& Mesh = Waiting[Cursor];
            const int64 Bytes = Mesh.Solid.GetUploadBytes() + Mesh.Water.GetUploadBytes();
            if (!GUploadBudget.TryClaim(Bytes, UploadKiBPerFrame, bThrottleLoading))
            {
                break;
            }
            ++Cursor;
            BatchBytes += Bytes;
            FTileUpload& Upload = Uploads.Emplace_GetRef(MoveTemp(Mesh), World->Scene->GetFeatureLevel(), bShowImmediately);
            UClipmapTileComponent* Tile = NewObject<UClipmapTileComponent>(&Owner, NAME_None, RF_Transient);
            Owner.AddInstanceComponent(Tile);
            Tile->Initialize(Mesh, Upload.Resources, TerrainFor(Mesh.Key, PreparedDraw), WaterFor(PreparedDraw),
                PreparedDraw.Parents.bShadows);
            Components.Add(Tile);
            Staged.Add(Mesh.Key, {Tile, Mesh.MeshHash});
        }
        if (Uploads.IsEmpty())
        {
            return;
        }
        UploadClipmapTiles(MoveTemp(Uploads));
        TArray<FTileVisibilityChange> Hidden;
        for (UClipmapTileComponent* Tile : Components)
        {
            Tile->RegisterComponent();
            if (!bShowImmediately)
            {
                Hidden.Add({Tile->GetTileResources(), Tile->GetPrimitiveSceneId(), false});
            }
        }
        ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Hidden));
        NoteUploads(Components.Num(), BatchBytes);
    }

    void UploadPackedTiles(int32 Candidates, bool bThrottleLoading, bool bRestore = false)
    {
        const int32 Slot = PackedArena->FindAvailableStagingSlot();
        if (Slot == INDEX_NONE) return;
        TArray<FClipmapArenaUpload> Uploads;
        Uploads.Reserve(FMath::Min(Candidates, 256));
        uint32 BatchBytes = 0;
        for (int32 Index = 0; Index < Candidates; ++Index)
        {
            FTileMesh& Mesh = Waiting[Cursor];
            const uint32 Bytes = uint32(Mesh.Packed->GetGpuBytes());
            check(Bytes <= ClipmapStagingSlotBytes);
            if (BatchBytes + Bytes > ClipmapStagingSlotBytes
                || (!bRestore && !GUploadBudget.TryClaim(Bytes, UploadKiBPerFrame, bThrottleLoading)))
            {
                break;
            }
            Uploads.Emplace(PackedStaged.FindChecked(Mesh.Key).Allocation, MoveTemp(*Mesh.Packed));
            Mesh.Packed.Reset();
            BatchBytes += Bytes;
            ++Cursor;
        }
        if (Uploads.IsEmpty()) return;
        const int32 Count = Uploads.Num();
        PackedArena->QueueUploads(Slot, MoveTemp(Uploads), BatchBytes);
        NoteUploads(Count, BatchBytes);
    }

    void NoteUploads(int32 NumTiles, int64 BatchBytes)
    {
        GUploadBudget.Fence.BeginFence();
        Status.UploadedThisFrame += NumTiles;
        UploadedBytesThisFrame += BatchBytes;
        Status.PeakUploadsPerFrame = FMath::Max(Status.PeakUploadsPerFrame, Status.UploadedThisFrame);
        Status.PeakUploadBytesPerFrame = FMath::Max(Status.PeakUploadBytesPerFrame, UploadedBytesThisFrame);
        CSV_CUSTOM_STAT_GLOBAL(ClipmapUploadedTiles, NumTiles, ECsvCustomStatOp::Accumulate);
        CSV_CUSTOM_STAT_GLOBAL(ClipmapUploadedKiB, double(BatchBytes) / 1024.0, ECsvCustomStatOp::Accumulate);
    }

    void Commit(AVoxelClipmapActor& Owner)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CommitLayout);
        if (bRefreshPending)
        {
            CommitRefresh(Owner);
            return;
        }
        if (PreparedBuild.Backend == EClipmapBackend::PackedArena)
        {
            CommitPacked(Owner);
            return;
        }
        if (ActiveArena) RetirePackedLayout();
        TArray<FTileVisibilityChange> Changes;
        if (Status.CommittedLayouts != 0 || bUseLoadedChunks)
        {
            ApplyLayoutParameters(PreparedDraw);
            for (const auto& Tile : Staged)
            {
                const UClipmapTileComponent& Component = *Tile.Value.Component;
                Changes.Add({Component.GetTileResources(), Component.GetPrimitiveSceneId(), true});
            }
        }
        int32 RetiredNow = 0;
        for (const auto& Tile : Active)
        {
            if (Reused.Contains(Tile.Key))
            {
                Staged.Add(Tile.Key, Tile.Value);
            }
            else
            {
                UClipmapTileComponent* Component = Tile.Value.Component;
                Changes.Add({Component->GetTileResources(), Component->GetPrimitiveSceneId(), false});
                Retiring.Add(Component);
                ++RetiredNow;
            }
        }
        ActiveDraw = MoveTemp(PreparedDraw);
        Active = MoveTemp(Staged);
        RefreshActiveMaterials();
        ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Changes));
        HideFullyMaskedTiles();
        Staged.Reset();
        FinishCommit(Active.Num(), RetiredNow);
    }

    void AcknowledgeSavedColumns()
    {
        for (const auto& Pair : BuildingSavedColumns)
            if (PendingSavedColumns.FindRef(Pair.Key) == Pair.Value) PendingSavedColumns.Remove(Pair.Key);
        BuildingSavedColumns.Reset();
    }

    bool HasSavedTerrainInLayout() const
    {
        if (!Status.CommittedLayouts || !NextBuild.bPyramidCache) return false;
        const FIntPoint Center = Status.CenterChunk;
        const FIntRect Bounds(Center - FIntPoint(ActiveDraw.Radius), Center + FIntPoint(ActiveDraw.Radius));
        for (const auto& Pair : PendingSavedColumns)
            if (Bounds.Contains(Pair.Key)) return true;
        return false;
    }

    void UpdateRefreshedColumnMask()
    {
        Status.LastRefreshMaskedColumns = 0;
        for (const FIntPoint Chunk : LastRefreshedColumns)
            Status.LastRefreshMaskedColumns += LoadedChunkSections.Contains(Chunk);
    }

    void CommitRefresh(AVoxelClipmapActor& Owner)
    {
        check(ActiveArena && ActiveArena == PackedArena);
        TArray<FClipmapArenaAllocation> Retire;
        uint32 ChangedLods = 0;
        int32 Added = 0;
        const auto CountTile = [&](const FResidentPackedTile& Resident, int32 Sign)
        {
            LodStatus.GpuMemoryBytes += Sign * Resident.PayloadBytes;
            LodStatus.Packed.ResidentQuads += Sign * Resident.QuadCount;
            LodStatus.Packed.ResidentSubBricks += Sign * Resident.Bricks.Num();
        };
        for (const FTileKey& Key : RefreshTiles)
        {
            if (Reused.Contains(Key)) continue;
            if (const FResidentPackedTile* Old = PackedActive.Find(Key))
            {
                ChangedLods |= 1u << Key.Lod;
                CountTile(*Old, -1);
                Retire.Add(Old->Allocation);
                PackedActive.Remove(Key);
            }
            if (FResidentPackedTile* New = PackedStaged.Find(Key))
            {
                ChangedLods |= 1u << Key.Lod;
                CountTile(*New, 1);
                PackedActive.Add(Key, MoveTemp(*New));
                ++Added;
            }
        }
        if (ChangedLods)
        {
            DestroyRingComponents(ChangedLods);
            const int32 RetiredCount = Retire.Num();
            ActiveArena->Retire(MoveTemp(Retire));
            RegisterRingComponents(Owner, ChangedLods);
            RefreshActiveMaterials();
            ++Status.CommittedRefreshes;
            BuildingSavedColumns.GenerateKeyArray(LastRefreshedColumns);
            UpdateRefreshedColumnMask();
            LodStatus.Packed.RingProxies = Rings.Num();
            UE_LOG(LogVoxelClipmap, Display,
                TEXT("PackedArena local refresh %d: columns=%d candidates=%d uploads=%d reused=%d retired=%d bytes=%lld lod_mask=0x%x mca_decompressions=%d rt_blases=0"),
                Status.CommittedRefreshes, BuildingSavedColumns.Num(), RefreshTiles.Num(), Added, Reused.Num(), RetiredCount,
                RefreshUploadBytes, ChangedLods, LodStatus.LastRefreshSource.McaDecompressions);
        }
        else
        {
            UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap saved columns unchanged: columns=%d mca_decompressions=%d"),
                BuildingSavedColumns.Num(), LodStatus.LastRefreshSource.McaDecompressions);
        }
        LodStatus.LastRefreshTiles = Added;
        LodStatus.LastRefreshUploadBytes = RefreshUploadBytes;
        CommittedFlags |= PreparedRefreshFlags;
        AttemptFlags = ELodFallbackFlags::None;
        AcknowledgeSavedColumns();
        PackedStaged.Reset();
        Reused.Reset();
        Waiting.Empty();
        RefreshTiles.Reset();
        Cursor = 0;
        bLayoutPending = false;
        bRefreshPending = false;
    }

    void CommitPacked(AVoxelClipmapActor& Owner)
    {
        ApplyLayoutParameters(PreparedDraw);
        DestroyRingComponents();
        TArray<FClipmapArenaAllocation> RetiredAllocations;
        for (auto& Pair : PackedActive)
        {
            if (Reused.Contains(Pair.Key))
            {
                PackedStaged.Add(Pair.Key, MoveTemp(Pair.Value));
            }
            else
            {
                RetiredAllocations.Add(Pair.Value.Allocation);
            }
        }
        int32 RetiredNow = RetiredAllocations.Num();
        if (ActiveArena) ActiveArena->Retire(MoveTemp(RetiredAllocations));
        TArray<FTileVisibilityChange> Hidden;
        for (const auto& Pair : Active)
        {
            UClipmapTileComponent* Tile = Pair.Value.Component;
            Hidden.Add({Tile->GetTileResources(), Tile->GetPrimitiveSceneId(), false});
            Retiring.Add(Tile);
            ++RetiredNow;
        }
        ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Hidden));
        Active.Reset();
        HideFullyMaskedTiles();
        ActiveDraw = MoveTemp(PreparedDraw);
        ActiveArena = PackedArena;
        PackedActive = MoveTemp(PackedStaged);
        RegisterRingComponents(Owner);
        LodStatus.Packed.ResidentSubBricks = PreparedPackedBricks;
        LodStatus.Packed.ResidentQuads = PreparedPackedQuads;
        LodStatus.Packed.RingProxies = Rings.Num();
        int32 HzbQueryCount = 0;
        for (const UClipmapRingComponent* Ring : Rings) HzbQueryCount += Ring->GetRingGeometry().HzbClusters.Num();
        UE_LOG(LogVoxelClipmap, Display,
            TEXT("PackedArena committed rings=%d sub_bricks=%d quads=%lld payload=%lld used=%lld reserved=%lld ")
            TEXT("staging_reserved=%u staging_peak=%lld fragmentation=%.4f hzb_query_boxes=%d rt_blases=0"),
            Rings.Num(), PreparedPackedBricks, PreparedPackedQuads, PreparedGpuBytes, ActiveArena->GetUsedBytes(),
            ActiveArena->GetReservedBytes(), ClipmapStagingBytes, ActiveArena->GetPeakStagingBytes(),
            ActiveArena->GetFragmentation(), HzbQueryCount);
        FinishCommit(PackedActive.Num(), RetiredNow);
    }

    void FinishCommit(int32 Tiles, int32 RetiredNow)
    {
        Status.ReusedTiles = Reused.Num();
        Reused.Reset();
        Waiting.Empty();
        bLayoutPending = false;
        bRestoreCached = false;
        bGeometryDirty = false;
        Status.CenterChunk = RequestedCenter;
        SourceStats = PreparedSourceStats;
        if (!bPreparedSavedColumnsDeferred) AcknowledgeSavedColumns();
        LodStatus.bLayoutCacheHit = bPreparedLayoutCacheHit;
        LodStatus.CommittedBuild = PreparedBuild;
        LodStatus.CommittedOuterVoxel = 1 << ActiveDraw.OuterLod;
        LodStatus.GpuMemoryBytes = PreparedGpuBytes;
        CommittedFlags = PlanningFlags | AttemptFlags;
        ++Status.CommittedLayouts;
        UE_LOG(LogVoxelClipmap, Display, TEXT("Committed layout %d center=(%d,%d) visible=%d reused=%d retired=%d peak_uploads/frame=%d ")
            TEXT("radius=%d density=%d outer_voxel=%d requested_radius=%d backend=%d"),
            Status.CommittedLayouts, Status.CenterChunk.X, Status.CenterChunk.Y, Tiles, Status.ReusedTiles,
            RetiredNow, Status.PeakUploadsPerFrame, PreparedBuild.Radius, PreparedBuild.DensityPercent, 1 << ActiveDraw.OuterLod,
            DesiredBuild.Radius, int32(PreparedBuild.Backend));
        CSV_CUSTOM_STAT_GLOBAL(ClipmapLayoutCommit, 1, ECsvCustomStatOp::Accumulate);
    }

    int32 CountStreamSubmitted() const
    {
        int32 Count = 0;
        for (const auto& Batch : StreamSubmitted) Count += Batch.Num();
        return Count;
    }

    void RegisterStreamRings(AVoxelClipmapActor& Owner, FIntPoint Center)
    {
        check(Rings.IsEmpty());
        StreamProxyStart = GetClipmapRingProxyLifetimeCounts();
        TArray<UMaterialInterface*> Materials;
        for (UMaterialInstanceDynamic* Material : {ActiveDraw.Terrain.Get(), ActiveDraw.CoarseTerrain.Get(), ActiveDraw.Edge.Get(),
            ActiveDraw.CoarseEdge.Get(), ActiveDraw.Water.Get()})
            if (Material) Materials.AddUnique(Material);
        Materials.AddUnique(ActiveDraw.Parents.Terrain.Get());
        const FIntVector Origin(Center.X * ChunkEdge, 0, Center.Y * ChunkEdge);
        constexpr double Extent = double(MAX_int32) * BlockCentimeters;
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
        {
            FClipmapRingGeometry Empty;
            Empty.bStreamingGroup = true;
            // Each proxy persists across movement. The view culls live world-space groups, tiles and bricks.
            Empty.WorldBounds = FBox(FVector(-Extent, -Extent, -2048 * BlockCentimeters),
                FVector(Extent, Extent, 2048 * BlockCentimeters));
            UClipmapRingComponent* Ring = NewObject<UClipmapRingComponent>(&Owner, NAME_None, RF_Transient);
            Owner.AddInstanceComponent(Ring);
            Ring->Initialize(ActiveArena, Origin, MoveTemp(Empty), Materials, {}, ActiveDraw.Parents.bShadows && Lod == 0);
            Ring->RegisterComponent();
            Rings.Add(Ring);
        }
    }

    FClipmapRingRoute StreamRoute(const FTileKey& Key, const UClipmapRingComponent& Ring) const
    {
        const FClipmapRingRoute Route{ Ring.FindMaterial(TerrainFor(Key, ActiveDraw)),
            Ring.FindMaterial(WaterFor(ActiveDraw)), IsFullyMasked(Key) };
        check(Route.Terrain != INDEX_NONE && Route.Water != INDEX_NONE);
        return Route;
    }

    float StreamTerrainEdge() const
    {
        const float Distance = float(ActiveDraw.Radius) * EdgeFadeStart;
        return ActiveDraw.SaveDistance ? FMath::Min(Distance, float(ActiveDraw.SaveEdgeStart / ChunkCm)) : Distance;
    }

    void RefreshStreamRoutes(TOptional<FIntPoint> PriorCenter = {}, float PriorTerrainEdge = 0)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_UpdateStreamMaskRoutes);
        const FIntPoint Center = ActiveDraw.Center;
        const float TerrainEdge = StreamTerrainEdge();
        const auto MinimumDistance = [](const FIntRect& Bounds, FIntPoint At)
        {
            return FMath::Max3(0, FMath::Max(Bounds.Min.X - At.X, At.X - Bounds.Max.X),
                FMath::Max(Bounds.Min.Y - At.Y, At.Y - Bounds.Max.Y));
        };
        const auto MaximumDistance = [](const FIntRect& Bounds, FIntPoint At)
        {
            return FMath::Max(ChunkDistance(Bounds.Min, At), ChunkDistance(Bounds.Max, At));
        };
        const auto MaskTouches = [&](const FIntRect& Bounds)
        {
            return (MaskAffected.Area() && Bounds.Intersect(MaskAffected))
                || (MaskPreviousBounds.Area() && Bounds.Intersect(MaskPreviousBounds))
                || (MaskCurrentBounds.Area() && Bounds.Intersect(MaskCurrentBounds));
        };
        const auto UpdateBucket = [&](FIntPoint At, FStreamRenderBucket& Bucket)
        {
            const FIntRect Cell(At * StreamBucketSpanChunks, (At + FIntPoint(1)) * StreamBucketSpanChunks);
            const bool bRouteTerrain = PriorCenter
                && !(MaximumDistance(Cell, Center) <= TerrainEdge && MaximumDistance(Cell, *PriorCenter) <= PriorTerrainEdge)
                && !(MinimumDistance(Cell, Center) > TerrainEdge && MinimumDistance(Cell, *PriorCenter) > PriorTerrainEdge);
            if (!bRouteTerrain && !MaskTouches(Cell)) return;
            for (int32 Lod = 0; Lod < Rings.Num(); ++Lod)
            {
                UClipmapRingComponent& Ring = *Rings[Lod];
                auto& Routes = Bucket.Routes[Lod];
                bool bChanged = false;
                for (int32 Index = 0; Index < Routes.Num(); ++Index)
                {
                    const FTileKey& Key = Bucket.Keys[Lod][Index];
                    const bool bMaskChanged = MaskTouches(TileChunkBounds(Key));
                    if (!bMaskChanged && !bRouteTerrain) continue;
                    FClipmapRingRoute& Old = Routes[Index];
                    FClipmapRingRoute Next = Old;
                    if (bMaskChanged || bRouteTerrain)
                        Next.Terrain = Ring.FindMaterial(TerrainFor(Key, ActiveDraw));
                    if (bMaskChanged)
                        Next.bFullyMasked = IsFullyMasked(Key);
                    FullyMaskedPackedTiles += int32(Next.bFullyMasked) - int32(Old.bFullyMasked);
                    bChanged |= Next != Old;
                    Old = Next;
                }
                if (bChanged) Ring.SetStreamRoutes(At, TArray<FClipmapRingRoute>(Routes));
            }
        };
        if (PriorCenter)
        {
            for (auto& Pair : StreamRenderBuckets) UpdateBucket(Pair.Key, Pair.Value);
        }
        else
        {
            TSet<FIntPoint> Dirty;
            for (const FIntRect Bounds : {MaskAffected, MaskPreviousBounds, MaskCurrentBounds})
            {
                if (Bounds.Area() <= 0) continue;
                const FIntPoint From = RenderBucketOfChunk(Bounds.Min);
                const FIntPoint To = RenderBucketOfChunk(Bounds.Max - FIntPoint(1));
                for (int32 Z = From.Y; Z <= To.Y; ++Z)
                    for (int32 X = From.X; X <= To.X; ++X) Dirty.Add(FIntPoint(X, Z));
            }
            for (const FIntPoint At : Dirty)
                if (FStreamRenderBucket* Bucket = StreamRenderBuckets.Find(At)) UpdateBucket(At, *Bucket);
        }
        MaskAffected = MaskPreviousBounds = MaskCurrentBounds = FIntRect(0, 0, 0, 0);
    }

    void AdjustStreamResident(const FResidentPackedTile& Tile, int32 Sign)
    {
        LodStatus.GpuMemoryBytes += Sign * Tile.PayloadBytes;
        LodStatus.Packed.ResidentQuads += Sign * Tile.QuadCount;
        LodStatus.Packed.ResidentSubBricks += Sign * Tile.Bricks.Num();
    }

    void DropStreamResident(FStreamDrawGroup& Group, const FClipmapPageKey& Key)
    {
        if (FResidentPackedTile* Tile = StreamResident.Find(Key))
        {
            AdjustStreamResident(*Tile, -1);
            if (!Key.bCoarse) StreamFinalBricks -= Tile->Bricks.Num();
            if (Group.Displayed.Contains(Key)) Group.Retired.Add(Tile->Allocation);
            else
            {
                TArray<FClipmapArenaAllocation> Unused;
                Unused.Add(Tile->Allocation);
                ActiveArena->Retire(MoveTemp(Unused));
            }
            StreamResident.Remove(Key);
            Group.Allocated.Remove(Key);
        }
    }

    void RetireObsoleteStreamGroups(double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_RetireObsoleteGroupsGT);
        while (!RetiringStreamGroupSets.IsEmpty() && FPlatformTime::Seconds() < Deadline)
        {
            auto& Candidates = RetiringStreamGroupSets.Last();
            auto It = Candidates.CreateIterator();
            if (!It)
            {
                RetiringStreamGroupSets.Pop(EAllowShrinking::No);
                continue;
            }
            const FIntPoint At = *It;
            FStreamDrawGroup* Group = StreamGroups.Find(At);
            if (!Group || Group->PlanRevision == Incremental->GetPlanRevision())
            {
                It.RemoveCurrent();
                continue;
            }
            if (!Group->Allocated.IsEmpty())
            {
                const FClipmapPageKey Key = *Group->Allocated.CreateConstIterator();
                DropStreamResident(*Group, Key);
                Incremental->MarkEvicted(Key);
                continue;
            }
            StreamRenderBuckets.FindOrAdd(At).Retired.Append(MoveTemp(Group->Retired));
            DirtyStreamRenderBuckets.Add(At);
            StreamGroups.Remove(At);
            It.RemoveCurrent();
        }
    }

    void ApplyStreamGroupPlans(double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_AdoptGroupPlansGT);
        const uint64 Revision = Incremental->GetPlanRevision();
        for (auto It = PendingStreamGroups.CreateIterator(); It && FPlatformTime::Seconds() < Deadline; ++It)
        {
            auto& Plan = It.Value();
            FStreamDrawGroup& Group = StreamGroups.FindOrAdd(It.Key());
            Group.PlanRevision = Revision;
            AssignedStreamGroups.Add(It.Key());
            if (Group.Coarse == Plan.Coarse && Group.Final == Plan.Final)
            {
                Group.DisplayedRevision = Revision;
            }
            else
            {
                Group.Coarse = MoveTemp(Plan.Coarse);
                Group.Final = MoveTemp(Plan.Final);
                Group.bNeedsPrune = true;
                ++Group.ContentRevision;
                DirtyStreamGroups.Add(It.Key());
            }
            It.RemoveCurrent();
        }
    }

    bool AdvanceStreamGroupPublication(FStreamGroupPublication& Work, FStreamDrawGroup& Group, double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PublishStreamGroupGT);
        using EStage = FStreamGroupPublication::EStage;
        while (FPlatformTime::Seconds() < Deadline)
        {
            if (Work.Stage == EStage::TestFine)
            {
                if (Group.Coarse.IsEmpty())
                {
                    // Progressive radial streaming: publish every resident non-empty fine tile
                    // immediately as it uploads instead of waiting for an entire 512x512m group.
                    Work.bFine = true;
                    Work.Candidates = Group.Allocated.Array();
                    Work.Cursor = 0;
                    Work.Stage = EStage::Collect;
                }
                else
                {
                    if (Group.Final.IsValidIndex(Work.Cursor) && Incremental->IsResident(Group.Final[Work.Cursor]))
                    {
                        ++Work.Cursor;
                        continue;
                    }
                    Work.bFine = !Group.Final.IsEmpty() && Work.Cursor == Group.Final.Num();
                    if (!Work.bFine && Group.bShowingFine) return true;
                    Work.Cursor = 0;
                    Work.Stage = EStage::Collect;
                }
            }
            if (Work.Stage == EStage::Collect)
            {
                const auto& Pages = (Work.bFine && Group.Coarse.IsEmpty())
                    ? Work.Candidates : (Work.bFine ? Group.Final : Group.Coarse);
                if (Pages.IsValidIndex(Work.Cursor))
                {
                    const FClipmapPageKey& Page = Pages[Work.Cursor++];
                    if (Work.bFine && Page.bCoarse) continue;
                    if (Group.Coarse.IsEmpty() && Group.bNeedsPrune && !Group.Final.Contains(Page)) continue;
                    if (!Incremental->IsResident(Page)) continue;
                    if (const FResidentPackedTile* Tile = StreamResident.Find(Page))
                    {
                        auto& Geometry = Work.Geometry;
                        Work.Displayed.Add(Page);
                        Geometry.Tiles.Add({Page.Tile, Tile->Bounds, Tile->Allocation, Geometry.Bricks.Num(), Tile->Bricks.Num()});
                        Geometry.Bricks.Append(Tile->Bricks);
                        Geometry.WorldBounds += Tile->Bounds;
                    }
                    continue;
                }
                if (Group.bNeedsPrune) Work.Prune = Group.Allocated.Array();
                Work.Cursor = 0;
                Work.Stage = EStage::Prune;
            }
            if (Work.Prune.IsValidIndex(Work.Cursor))
            {
                const FClipmapPageKey& Key = Work.Prune[Work.Cursor++];
                if (!Group.Final.Contains(Key) && !Group.Coarse.Contains(Key)) DropStreamResident(Group, Key);
                continue;
            }
            Group.bNeedsPrune = false;
            const bool bGeometryChanged = Group.Retired.Num() || Work.Displayed.Num() != Group.Displayed.Num()
                || !Work.Displayed.Includes(Group.Displayed) || Work.bFine != Group.bShowingFine;
            if (bGeometryChanged)
            {
                Group.DisplayedGeometry = MoveTemp(Work.Geometry);
                StreamRenderBuckets.FindOrAdd(Work.At).Retired.Append(MoveTemp(Group.Retired));
                DirtyStreamRenderBuckets.Add(Work.At);
            }
            Group.Displayed = MoveTemp(Work.Displayed);
            Group.bShowingFine = Work.bFine;
            Group.DisplayedRevision = Group.PlanRevision;
            return true;
        }
        return false;
    }

    bool RefreshStreamRenderBuckets(double Deadline)
    {
        if (DirtyStreamRenderBuckets.IsEmpty()) return false;
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PublishLocalRenderBuckets);
        bool bChanged = false;
        for (auto It = DirtyStreamRenderBuckets.CreateIterator(); It && FPlatformTime::Seconds() < Deadline; ++It)
        {
            const FIntPoint At = *It;
            FStreamRenderBucket& Bucket = StreamRenderBuckets.FindChecked(At);
            FClipmapStreamDrawPart Parts[LevelCount];
            const FStreamDrawGroup* Group = StreamGroups.Find(At);
            const int32 CoarseTiles = Group && !Group->bShowingFine ? Group->DisplayedGeometry.Tiles.Num() : 0;
            StreamDisplayedCoarseTiles += CoarseTiles - Bucket.CoarseTiles;
            Bucket.CoarseTiles = CoarseTiles;
            if (Group)
            {
                const FClipmapRingGeometry& Part = Group->DisplayedGeometry;
                for (const FClipmapRingTile& Tile : Part.Tiles)
                {
                    const int32 Lod = Tile.Key.Lod;
                    FClipmapRingGeometry& Geometry = Parts[Lod].Geometry;
                    FClipmapRingTile& Draw = Geometry.Tiles.Add_GetRef(Tile);
                    Draw.FirstBrick = Geometry.Bricks.Num();
                    Geometry.Bricks.Append(Part.Bricks.GetData() + Tile.FirstBrick, Tile.NumBricks);
                    Geometry.WorldBounds += Tile.WorldBounds;
                    Parts[Lod].Routes.Add(StreamRoute(Tile.Key, *Rings[Lod]));
                }
            }

            bool bAnyVisible = false;
            for (int32 Lod = 0; Lod < LevelCount; ++Lod)
            {
                FClipmapStreamDrawPart& Part = Parts[Lod];
                auto& Keys = Bucket.Keys[Lod];
                auto& Routes = Bucket.Routes[Lod];
                if (Keys.IsEmpty() && Part.Geometry.Tiles.IsEmpty()) continue;
                StreamVisibleTiles += Part.Geometry.Tiles.Num() - Keys.Num();
                for (const auto& Route : Routes) FullyMaskedPackedTiles -= Route.bFullyMasked;
                for (const auto& Route : Part.Routes) FullyMaskedPackedTiles += Route.bFullyMasked;
                Keys.Reset(Part.Geometry.Tiles.Num());
                for (const auto& Tile : Part.Geometry.Tiles) Keys.Add(Tile.Key);
                bAnyVisible |= !Keys.IsEmpty();
                Routes = Part.Routes;
                Rings[Lod]->SetStreamPart(At, MoveTemp(Part));
            }
            // Each update is queued before the retirement fence. A previously recorded draw
            // can use the old range until that fence signals.
            ActiveArena->Retire(MoveTemp(Bucket.Retired));
            if (!bAnyVisible) StreamRenderBuckets.Remove(At);
            It.RemoveCurrent();
            bChanged = true;
        }
        return bChanged;
    }

    void ApplyStreamPage(FStreamGpuPage&& Result)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ApplyUploadReceiptGT);
        StreamPendingFinalBricks -= Result.LogicalFinalDelta;
        if (!Result.Page.Ticket.IsCurrent())
        {
            if (Result.Tile)
            {
                TArray<FClipmapArenaAllocation> Retire;
                Retire.Add(Result.Tile->Allocation);
                ActiveArena->Retire(MoveTemp(Retire));
            }
            return;
        }
        const FClipmapPageKey& Key = Result.Page.Key;
        const FIntPoint At = Incremental->GetGroup(Key.Tile);
        FStreamDrawGroup& Group = StreamGroups.FindOrAdd(At);
        if (!Result.Page.bSameContent)
        {
            DropStreamResident(Group, Key);
            if (Result.Tile)
            {
                AdjustStreamResident(*Result.Tile, 1);
                if (!Key.bCoarse) StreamFinalBricks += Result.Tile->Bricks.Num();
                Group.Allocated.Add(Key);
                StreamResident.Add(Key, MoveTemp(*Result.Tile));
            }
        }
        Incremental->MarkResident(Result.Page, StreamResident.Contains(Key));
        ++Group.ContentRevision;
        DirtyStreamGroups.Add(At);
    }

    void CollectStreamUploads(double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_HarvestArenaFencesGT);
        for (int32 Slot = 0; Slot < ClipmapStagingSlots; ++Slot)
        {
            if (!ActiveArena->IsStagingSlotComplete(Slot)) continue;
            auto& Submitted = StreamSubmitted[Slot];
            while (!Submitted.IsEmpty() && FPlatformTime::Seconds() < Deadline)
                ApplyStreamPage(Submitted.Pop(EAllowShrinking::No));
        }
    }

    void PublishStreamUpdates(double Now)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CommitVisibleStreamGroupsGT);
        const double Start = FPlatformTime::Seconds();
        const double PrepareUntil = Start + 0.0008;
        while (!DirtyStreamGroups.IsEmpty() && FPlatformTime::Seconds() < PrepareUntil)
        {
            const FIntPoint At = PendingStreamPublication ? PendingStreamPublication->At : *DirtyStreamGroups.CreateConstIterator();
            FStreamDrawGroup* Group = StreamGroups.Find(At);
            if (Group && Group->PlanRevision == Incremental->GetPlanRevision())
            {
                if (!PendingStreamPublication || PendingStreamPublication->ContentRevision != Group->ContentRevision
                    || PendingStreamPublication->PlanRevision != Group->PlanRevision)
                {
                    auto& Work = PendingStreamPublication.Emplace();
                    Work.At = At;
                    Work.ContentRevision = Group->ContentRevision;
                    Work.PlanRevision = Group->PlanRevision;
                }
                if (!AdvanceStreamGroupPublication(*PendingStreamPublication, *Group, PrepareUntil)) break;
            }
            PendingStreamPublication.Reset();
            DirtyStreamGroups.Remove(At);
        }
        if (bRetainingTransfer && PendingStreamGroups.IsEmpty() && Incremental->AreCoarsePagesReady()
            && DirtyStreamGroups.IsEmpty() && AreStreamSlotsPublished()
            && !Incremental->HasSourceFailure())
            bRetainingTransfer = false;
        if (!bRetainingTransfer && PendingStreamGroups.IsEmpty() && !Incremental->IsPlanning())
            RetireObsoleteStreamGroups(Start + 0.0010);
        const bool bUpdatedSlots = RefreshStreamRenderBuckets(Start + 0.0016);
        const uint64 Revision = Incremental->GetPlanRevision();
        if (bUpdatedSlots || (StreamSlotPlan != Revision && PendingStreamGroups.IsEmpty() && DirtyStreamGroups.IsEmpty()
            && DirtyStreamRenderBuckets.IsEmpty()))
        {
            StreamSlotPlan = Revision;
            PublishClipmapStreamReceipt(StreamSlotReceipt.ToSharedRef(), ++StreamSlotSequence);
        }
        LodStatus.Packed.RingProxies = Rings.Num();
        if (LodStatus.FirstCommitAt == 0.0)
        {
            for (const UClipmapRingComponent* Ring : Rings)
            {
                const auto View = Ring->GetViewStats();
                if (!View.Frame || !View.Bricks) continue;
                LodStatus.FirstCommitAt = Now;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap first submitted game-view draw: center=(%d,%d) bricks=%u rt_blases=0"),
                    ActiveDraw.Center.X, ActiveDraw.Center.Y, View.Bricks);
                break;
            }
        }
    }

    bool AreStreamSlotsPublished() const
    {
        return StreamSlotSequence && StreamSlotPlan == Incremental->GetPlanRevision()
            && StreamSlotReceipt->Sequence.Load() == StreamSlotSequence && DirtyStreamRenderBuckets.IsEmpty();
    }

    bool EvictStreamPage(const FClipmapStreamView& View)
    {
        FClipmapPageKey Best;
        FIntPoint BestGroup = FIntPoint::ZeroValue;
        double BestDistance = 0.0;
        for (const auto& Pair : StreamResident)
        {
            const FTileKey& Key = Pair.Key.Tile;
            const double Span = TileEdge * Key.GetVoxelSize();
            const FVector Relative(Key.Coordinate.X * Span + Span / 2.0 - View.Position.X, 0.0,
                Key.Coordinate.Z * Span + Span / 2.0 - View.Position.Z);
            const double Distance = Relative.SizeSquared();
            if (Distance <= BestDistance || IsClipmapPageInView(Key, View)) continue;
            const FIntPoint At = Incremental->GetGroup(Key);
            const FStreamDrawGroup* Group = StreamGroups.Find(At);
            if (!Group || Group->Displayed.Contains(Pair.Key)) continue;
            if (Pair.Key.bCoarse && !Group->bShowingFine) continue;
            Best = Pair.Key;
            BestGroup = At;
            BestDistance = Distance;
        }
        if (!BestDistance) return false;
        FStreamDrawGroup& Group = StreamGroups.FindChecked(BestGroup);
        FResidentPackedTile Tile = MoveTemp(StreamResident.FindChecked(Best));
        AdjustStreamResident(Tile, -1);
        if (!Best.bCoarse) StreamFinalBricks -= Tile.Bricks.Num();
        StreamResident.Remove(Best);
        Group.Allocated.Remove(Best);
        TArray<FClipmapArenaAllocation> Retire;
        Retire.Add(Tile.Allocation);
        ActiveArena->Retire(MoveTemp(Retire));
        Incremental->MarkEvicted(Best);
        ++LodStatus.ArenaEvictionCount;
        return true;
    }

    ELodFallbackFlags UploadStreamPages(AVoxelClipmapActor& Owner, double Deadline, bool bBurst)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_QueueArenaUploadsGT);
        auto& Ready = Incremental->GetReady();
        const bool bStrict = NextBuild.Policy == ELodExecutionPolicy::StrictCaptureMode;
        const int32 PresetKiB = (CVarClipmapUploadKiB->GetFlags() & ECVF_SetByMask) != ECVF_SetByConstructor
            ? CVarClipmapUploadKiB.GetValueOnGameThread() : UploadKiBPerFrame;
        const uint32 MaxBytes = bStrict || bBurst ? ClipmapStagingSlotBytes : uint32(FMath::Clamp(PresetKiB, 1, 2048)) * 1024;
        const int32 MaxTiles = bStrict || bBurst ? 128 : FMath::Clamp(Owner.MaxTilesPerFrame, 1, UploadLimit);
        ELodFallbackFlags Pressure = ELodFallbackFlags::None;
        int32 ReadyCursor = 0;
        int32 SubmittedTiles = 0, SubmittedFinalTiles = 0;
        int64 StartedBytes = 0;
        uint32 PendingReceipts = 0;
        for (int32 Slot = 0; Slot < ClipmapStagingSlots; ++Slot)
            if (!StreamSubmitted[Slot].IsEmpty()) PendingReceipts |= 1u << Slot;
        for (int32 Batch = 0; Batch < (bStrict || bBurst ? ClipmapStagingSlots : 1); ++Batch)
        {
            const int32 Slot = ActiveArena->FindAvailableStagingSlot(PendingReceipts);
            TArray<FClipmapArenaUpload> Uploads;
            uint32 BatchBytes = 0;
            for (; ReadyCursor < Ready.Num() && FPlatformTime::Seconds() < Deadline; ++ReadyCursor)
            {
                FClipmapStreamReady& Page = Ready[ReadyCursor];
                if (!Page.Ticket.IsCurrent()) continue;
                if (Page.bSameContent || !Page.Mesh.Packed)
                {
                    ApplyStreamPage({MoveTemp(Page), {}});
                    continue;
                }
                const auto& Packed = *Page.Mesh.Packed;
                const uint32 Bytes = uint32(Packed.GetGpuBytes());
                if (Slot == INDEX_NONE || SubmittedFinalTiles >= MaxTiles || (Page.Key.bCoarse && SubmittedTiles >= 128)) break;
                if (BatchBytes + Bytes > MaxBytes && (BatchBytes || Bytes > ClipmapStagingSlotBytes)) break;
                int32 Replacement = 0;
                if (!Page.Key.bCoarse)
                {
                    const FResidentPackedTile* Existing = StreamResident.Find(Page.Key);
                    Replacement = Packed.Bricks.Num() - (Existing ? Existing->Bricks.Num() : 0);
                    if (NextBuild.bLimitLayoutMemory
                        && StreamFinalBricks + StreamPendingFinalBricks + Replacement > NextBuild.CandidateTileLimit)
                    {
                        Pressure |= ELodFallbackFlags::TileCapExceeded;
                        break;
                    }
                }
                FClipmapArenaAllocation Allocation;
                if (!ActiveArena->Allocate(Packed, Allocation))
                {
                    Pressure |= ELodFallbackFlags::MemoryBudgetExceeded;
                    break;
                }
                StreamPendingFinalBricks += Replacement;
                FStreamGpuPage& Submitted = StreamSubmitted[Slot].AddDefaulted_GetRef();
                Submitted.LogicalFinalDelta = Replacement;
                Submitted.Tile = MakePackedResident(Page.Mesh, Allocation);
                Uploads.Emplace(Allocation, MoveTemp(*Page.Mesh.Packed));
                Page.Mesh.Packed.Reset();
                Submitted.Page = MoveTemp(Page);
                BatchBytes += Bytes;
                SubmittedFinalTiles += !Submitted.Page.Key.bCoarse;
                ++SubmittedTiles;
            }
            if (Uploads.IsEmpty()) break;
            StartedBytes += BatchBytes;
            PendingReceipts |= 1u << Slot;
            ActiveArena->QueueUploads(Slot, MoveTemp(Uploads), BatchBytes);
        }
        if (ReadyCursor) Ready.RemoveAt(0, ReadyCursor, EAllowShrinking::No);
        if (SubmittedTiles)
        {
            LodStatus.StreamUploadedTiles += SubmittedTiles;
            LodStatus.StreamUploadedBytes += StartedBytes;
            NoteUploads(SubmittedTiles, StartedBytes);
        }
        return Pressure;
    }

    void AdoptStreamCoverage(FClipmapStreamCoverage&& Coverage)
    {
        bStreamCoverageReady = true;
        StreamAvailableColumns = MoveTemp(Coverage.AvailableColumns);
        const float PriorTerrainEdge = StreamTerrainEdge();
        ActiveDraw.SaveDistance.Reset();
        ActiveDraw.SaveEdgeStart = -1.0f;
        if (!Coverage.Distance.IsEmpty())
        {
            const int32 Size = ActiveDraw.Radius * 2;
            check(Coverage.Distance.Num() == Size * Size);
            ActiveDraw.SaveDistance.Reset(UTexture2D::CreateTransient(Size, Size, PF_G8));
            if (ActiveDraw.SaveDistance)
            {
                auto& Texture = *ActiveDraw.SaveDistance;
                Texture.SRGB = false;
                Texture.NeverStream = true;
                Texture.Filter = TF_Bilinear;
                Texture.AddressX = Texture.AddressY = TA_Clamp;
                FTexture2DMipMap& Mip = Texture.GetPlatformData()->Mips[0];
                FMemory::Memcpy(Mip.BulkData.Lock(LOCK_READ_WRITE), Coverage.Distance.GetData(), Coverage.Distance.Num());
                Mip.BulkData.Unlock();
                Texture.UpdateResource();
                ActiveDraw.SaveEdgeStart = float(Coverage.InnerChunks * ChunkCm);
            }
        }
        ApplyLayoutParameters(ActiveDraw);
        if (StreamTerrainEdge() != PriorTerrainEdge) RefreshStreamRoutes(ActiveDraw.Center, PriorTerrainEdge);
    }

    bool StartIncremental(AVoxelClipmapActor& Owner, FIntPoint CameraChunk, const FVector& Camera)
    {
        auto Reader = Source->CreatePyramidStreamReader();
        IPyramidVoxelSource* Pyramid = Reader ? Reader->GetPyramidSource() : nullptr;
        if (!Pyramid) return false;
        const int32 Height = Pyramid->GetHeight(), MinY = Pyramid->GetMinY();
        if (Height <= 0 || Height > 1024 || Height % ChunkEdge || MinY % ChunkEdge
            || MinY < -2048 || int64(MinY) + Height > 2048) return false;
        FClipmapMaterials Materials(Owner);
        if (!Materials.IsUsable())
        {
            AttemptFlags |= ELodFallbackFlags::PlatformUnsupported;
            return false;
        }
        TMap<FIntPoint, uint32> Mask = MoveTemp(LoadedChunkSections);
        const FIntRect MaskBounds = LoadedChunkBounds;
        const FBuildSettings Build = NextBuild;
        const int32 OldCommitCount = Status.CommittedLayouts;
        const auto Flags = PlanningFlags;
        const double FirstAt = LodStatus.FirstCommitAt;
        TArray<FIntPoint> Saves;
        PendingSavedColumns.GenerateKeyArray(Saves);
        Reset();
        NextBuild = Build;
        PlanningFlags = Flags;
        Status.CommittedLayouts = OldCommitCount;
        LodStatus.FirstCommitAt = FirstAt;
        LoadedChunkSections = MoveTemp(Mask);
        LoadedChunkBounds = MaskBounds;
        Visibility = FSceneViewExtensions::NewExtension<FClipmapVisibility>(Owner.GetWorld());
        Incremental = MakeUnique<FClipmapStreamScheduler>(Reader.ToSharedRef(), SourceEpoch, NextBuild);
        Incremental->QueueSavedColumns(Saves);
        Incremental->SetCenter(CameraChunk, FMath::Clamp(double(CVarStreamHysteresis.GetValueOnGameThread()), 0.5, 1.5), false);
        RequestedCenter = Incremental->GetDrawCenter();
        const auto& Plan = Incremental->GetFinalPlan();
        FBuildResult Empty;
        Empty.Settings = NextBuild;
        Empty.DimensionMinY = Plan.MinY;
        Empty.DimensionHeight = Plan.Height;
        Empty.OuterLod = Plan.OuterLod;
        RequestedMaterials = MoveTemp(Materials);
        if (!Prepare(MoveTemp(Empty), Camera, Owner))
        {
            Incremental.Reset();
            PlanningFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
            return false;
        }
        ActiveDraw = MoveTemp(PreparedDraw);
        ActiveArena = PackedArena;
        bLayoutPending = bGeometryDirty = false;
        LodStatus.bIncrementalStreaming = true;
        StreamSlotReceipt = MakeShared<FStreamSlotReceipt, ESPMode::ThreadSafe>();
        ApplyLayoutParameters(ActiveDraw);
        RegisterStreamRings(Owner, RequestedCenter);
        if (UploadChunkMask(ActiveDraw)) RefreshStreamRoutes();
        UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap IncrementalStreaming=1 epoch=%llu radius=%d density=%d max_voxel=%d"),
            SourceEpoch, NextBuild.Radius, NextBuild.DensityPercent, NextBuild.MaxVoxelSize);
        return true;
    }

    int64 GetActiveStreamStaging() const
    {
        int64 Bytes = Incremental->GetCurrentStagingBytes() + ActiveArena->GetQueuedCpuBytes()
            + ActiveArena->GetOutstandingStagingBytes();
        for (const auto& Batch : StreamSubmitted)
        {
            Bytes += Batch.GetAllocatedSize();
            for (const FStreamGpuPage& Page : Batch)
                if (Page.Tile) Bytes += Page.Tile->Bricks.GetAllocatedSize();
        }
        return Bytes;
    }

    void UpdateIncrementalStats(double Now)
    {
        const auto& S = Incremental->GetStats();
        const FIntPoint Lifetime = GetClipmapRingProxyLifetimeCounts() - StreamProxyStart;
        LodStatus.Packed.RingProxyCreated = Lifetime.X;
        LodStatus.Packed.RingProxyDestroyed = Lifetime.Y;
        SourceStats = LodStatus.Source = Incremental->GetSourceStats();
        LodStatus.LastRefreshSource = Incremental->GetLastPatchStats();
        LodStatus.CancelledTaskCount = S.Cancelled;
        LodStatus.MeshCacheHits = S.CacheHits;
        LodStatus.MeshedPages = S.Meshed;
        LodStatus.TileReuseRate = S.TileReuseRate;
        LodStatus.PendingIoTasks = S.PendingIo;
        LodStatus.PendingMeshTasks = S.PendingMesh;
        LodStatus.PendingUploadTasks = Incremental->GetReady().Num() + CountStreamSubmitted();
        LodStatus.CpuStagingPeakBytes = S.StagingPeak;
        LodStatus.StagingMemoryCurrentBytes = GetActiveStreamStaging();
        LodStatus.StagingMemoryBytes = FMath::Max(LodStatus.StagingMemoryBytes,
            FMath::Max(LodStatus.StagingMemoryCurrentBytes, S.StagingPeak));
        LodStatus.CoarsePages = S.CoarsePages;
        LodStatus.ReadyCoarsePages = S.ReadyCoarsePages;
        LodStatus.FinalPages = S.FinalPages;
        LodStatus.ReadyFinalPages = S.ReadyFinalPages;

        const bool bSlotsReady = AreStreamSlotsPublished() && PendingStreamGroups.IsEmpty() && DirtyStreamGroups.IsEmpty();
        LodStatus.StreamSlotPlan = StreamSlotPlan;
        LodStatus.StreamSlotIssued = StreamSlotSequence;
        LodStatus.StreamSlotApplied = StreamSlotReceipt->Sequence.Load();
        LodStatus.StreamSlotRenderFrame = StreamSlotReceipt->RenderFrame.Load();
        LodStatus.StreamDisplayedCoarseTiles = StreamDisplayedCoarseTiles;
        if (S.CoarsePages > 0 && Incremental->AreCoarsePagesReady() && bSlotsReady
            && !LodStatus.CoarseCompleteAt
            && LodStatus.FirstCommitAt && !Incremental->HasSourceFailure())
        {
            LodStatus.CoarseCompleteAt = Now;
            UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap coarse pages committed: pages=%d"), S.CoarsePages);
        }
        if (!bStreamCoverageReady || Incremental->IsCoveragePending() || Incremental->HasSourceFailure()) return;
        if (bStreamRefreshPending && !Incremental->HasPendingSaves() && bSlotsReady)
        {
            bStreamRefreshPending = false;
            LodStatus.LastRefreshTiles = int32(LodStatus.StreamUploadedTiles - StreamRefreshStartTiles);
            LodStatus.LastRefreshUploadBytes = LodStatus.StreamUploadedBytes - StreamRefreshStartBytes;
            if (LodStatus.LastRefreshTiles) ++Status.CommittedRefreshes;
        }
        if (SourceStats.MissingChunks || SourceStats.SkippedChunks) AttemptFlags |= ELodFallbackFlags::SourceDataMissing;
        else AttemptFlags &= ~ELodFallbackFlags::SourceDataMissing;
        int32 Available = 0, Covered = 0;
        if (!LodStatus.CoverageT95At && LodStatus.FirstCommitAt && bSlotsReady && !Incremental->IsPlanning())
        {
            for (const auto& Pair : StreamAvailableColumns)
            {
                Available += Pair.Value;
                const FStreamDrawGroup* Group = StreamGroups.Find(Pair.Key);
                if (Group && Group->bShowingFine && Group->DisplayedRevision == Incremental->GetPlanRevision()
                    && Incremental->IsFinalGroupReady(Pair.Key)) Covered += Pair.Value;
            }
            if (Available > 0 && Covered * 100 >= Available * 95)
            {
                LodStatus.CoverageT95At = Now;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap streamed quality T95: loaded_columns=%d/%d missing=%d"),
                    Covered, Available, SourceStats.MissingChunks);
            }
        }
        const bool bReady = S.FinalPages > 0 && S.ReadyFinalPages == S.FinalPages && !Incremental->IsPlanning() && bSlotsReady
            && !Incremental->HasPendingSaves() && !bStreamBudgetRejected;
        LodStatus.bIncrementalFinalReady = bReady;
        if (!bReady || bStreamFinalCommitted) return;
        if (NextBuild.Policy == ELodExecutionPolicy::StrictCaptureMode && SourceStats.MissingChunks + SourceStats.SkippedChunks > 0) return;
        bStreamFinalCommitted = true;
        LodStatus.FullCoverageAt = Now;
        LodStatus.CommittedBuild = NextBuild;
        LodStatus.CommittedOuterVoxel = 1 << ActiveDraw.OuterLod;
        Status.CenterChunk = ActiveDraw.Center;
        ++Status.CommittedLayouts;
        UE_LOG(LogVoxelClipmap, Display,
            TEXT("Committed layout %d center=(%d,%d) visible=%d radius=%d density=%d outer_voxel=%d incremental=1 ")
            TEXT("meshed=%lld mesh_cache_hits=%lld read_bricks=%d mca_decompressions=%d missing=%d rt_blases=0"),
            Status.CommittedLayouts, Status.CenterChunk.X, Status.CenterChunk.Y, StreamVisibleTiles, NextBuild.Radius,
            NextBuild.DensityPercent, LodStatus.CommittedOuterVoxel, S.Meshed, S.CacheHits, SourceStats.PyramidBricksRead,
            SourceStats.McaDecompressions, SourceStats.MissingChunks);
    }

    bool TickIncremental(AVoxelClipmapActor& Owner, bool bEnabled, FIntPoint CameraChunk, const FVector& Camera,
        double Now, float DeltaSeconds)
    {
        if (!bEnabled)
        {
            if (Incremental)
            {
                const FIntRect MaskBounds = LoadedChunkBounds;
                TMap<FIntPoint, uint32> Mask = MoveTemp(LoadedChunkSections);
                const int32 OldCommitCount = Status.CommittedLayouts;
                Reset();
                Status.CommittedLayouts = OldCommitCount;
                LoadedChunkSections = MoveTemp(Mask);
                LoadedChunkBounds = MaskBounds;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap IncrementalStreaming=0"));
            }
            return false;
        }
        if (!Incremental || bGeometryDirty || !ActiveDraw.Parents.Matches(Owner))
        {
            if (!StartIncremental(Owner, CameraChunk, Camera)) return false;
        }
        const bool bTeleport = StreamLastCamera && ChunkDistance(CameraChunk, *StreamLastCamera) > 32;
        StreamLastCamera = CameraChunk;
        bRetainingTransfer |= bTeleport;
        const double CenterStart = FPlatformTime::Seconds();
        const bool bMoved = Incremental->SetCenter(CameraChunk,
            FMath::Clamp(double(CVarStreamHysteresis.GetValueOnGameThread()), 0.5, 1.5), bTeleport);
        const double CenterSeconds = FPlatformTime::Seconds() - CenterStart;
        if (bMoved)
        {
            bStreamFinalCommitted = false;
            LodStatus.bIncrementalFinalReady = false;
            LodStatus.CoarseCompleteAt = LodStatus.CoverageT95At = LodStatus.FullCoverageAt = 0.0;
            if (bTeleport || ActiveDraw.Center != Incremental->GetDrawCenter())
            {
                bStreamCoverageReady = false;
                const FIntPoint PreviousCenter = ActiveDraw.Center;
                const float PreviousEdge = StreamTerrainEdge();
                ActiveDraw.Center = Incremental->GetDrawCenter();
                ActiveDraw.SaveDistance.Reset();
                ActiveDraw.SaveEdgeStart = -1;
                ApplyLayoutParameters(ActiveDraw);
                UploadChunkMask(ActiveDraw);
                RefreshStreamRoutes(PreviousCenter, PreviousEdge);
            }
        }

        const APlayerController* Controller = Owner.GetWorld()->GetFirstPlayerController();
        const APlayerCameraManager* Manager = Controller ? Controller->PlayerCameraManager.Get() : nullptr;
        const FQuat Orientation = IsValid(Owner.CameraTarget) ? Owner.CameraTarget->GetActorQuat()
            : Manager ? Manager->GetCameraRotation().Quaternion() : FQuat::Identity;
        const auto ToMinecraft = [](const FVector& V) { return FVector(-V.Y, V.Z, V.X); };
        FClipmapStreamView View;
        View.MinY = ActiveDraw.MinY;
        View.Position = ToMinecraft(Camera) / BlockCentimeters;
        View.Direction = ToMinecraft(Orientation.GetForwardVector());
        View.Right = ToMinecraft(Orientation.GetRightVector());
        View.Up = ToMinecraft(Orientation.GetUpVector());
        if (StreamLastCameraPosition && !bTeleport)
            View.Velocity = (View.Position - *StreamLastCameraPosition) / FMath::Max(0.001f, DeltaSeconds);
        StreamLastCameraPosition = View.Position;
        const ACameraActor* CameraActor = Cast<ACameraActor>(Owner.CameraTarget);
        const UCameraComponent* CameraComponent = CameraActor ? CameraActor->GetCameraComponent() : nullptr;
        int32 Width = 16, Height = 9;
        if (Controller) Controller->GetViewportSize(Width, Height);
        const double Aspect = Width > 0 && Height > 0 ? double(Width) / Height : 16.0 / 9.0;
        const double Fov = CameraComponent ? CameraComponent->FieldOfView : Manager ? Manager->GetFOVAngle() : 90.0;
        View.TanHorizontalHalfFov = FMath::Tan(FMath::DegreesToRadians(FMath::Clamp(Fov, 1.0, 179.0) / 2.0));
        View.TanVerticalHalfFov = View.TanHorizontalHalfFov / Aspect;

        if (bStreamBudgetRejected) return true;
        if (!bStreamRefreshPending && bStreamFinalCommitted && Incremental->HasPendingSaves())
        {
            bStreamRefreshPending = true;
            StreamRefreshStartTiles = LodStatus.StreamUploadedTiles;
            StreamRefreshStartBytes = LodStatus.StreamUploadedBytes;
        }
        const double SliceStart = FPlatformTime::Seconds();
        const double Deadline = SliceStart + ClipmapScheduleBudgetSeconds - ClipmapScheduleYieldMarginSeconds - CenterSeconds;
        CollectStreamUploads(FMath::Min(Deadline, SliceStart + 0.000090));
        Incremental->Tick(View, Now, Deadline - 0.000095,
            ActiveArena->GetQueuedCpuBytes() + ActiveArena->GetOutstandingStagingBytes());
        if (auto GroupPlans = Incremental->ConsumeGroupPlans())
        {
            if (!AssignedStreamGroups.IsEmpty()) RetiringStreamGroupSets.Add(MoveTemp(AssignedStreamGroups));
            AssignedStreamGroups.Reset();
            PendingStreamGroups = MoveTemp(*GroupPlans);
        }
        ApplyStreamGroupPlans(Deadline - 0.000055);
        const bool bBurst = !bStreamFinalCommitted || View.Velocity.SizeSquared() < 100.0;
        ELodFallbackFlags Pressure = UploadStreamPages(Owner, Deadline, bBurst);
        const double ScheduleMs = (CenterSeconds + FPlatformTime::Seconds() - SliceStart) * 1000.0;
        LodStatus.PeakScheduleMs = FMath::Max(LodStatus.PeakScheduleMs, ScheduleMs);
        LodStatus.ScheduleOverruns += ScheduleMs > ClipmapScheduleBudgetSeconds * 1000.0;
        CSV_CUSTOM_STAT_GLOBAL(ClipmapScheduleMilliseconds, ScheduleMs, ECsvCustomStatOp::Set);
        PublishStreamUpdates(Now);
        if (auto Coverage = Incremental->ConsumeCoverage()) AdoptStreamCoverage(MoveTemp(*Coverage));
        if (Incremental->HasFatalMemoryFailure() || GetActiveStreamStaging() > 64 * 1024 * 1024)
        {
            Pressure |= ELodFallbackFlags::MemoryBudgetExceeded;
        }
        if (Pressure != ELodFallbackFlags::None && NextBuild.Policy == ELodExecutionPolicy::GameMode) EvictStreamPage(View);
        if (Incremental->HasSourceFailure()) AttemptFlags |= ELodFallbackFlags::SourceDataMissing;
        const auto Decision = StreamPressure.Observe(Now, Pressure != ELodFallbackFlags::None,
            ActiveArena->GetUsedBytes() < NextBuild.MemoryBudgetBytes * 7 / 10, NextBuild.Policy);
        if (Decision == FClipmapPressure::EDecision::Reject)
        {
            PlanningFlags |= Pressure;
            bStreamBudgetRejected = true;
            Incremental->Cancel();
        }
        else if (Decision == FClipmapPressure::EDecision::Reduce)
        {
            PlanningFlags |= Pressure;
            bGeometryDirty = NextBuild.ReduceDetail();
        }
        else if (Decision == FClipmapPressure::EDecision::Restore && !NextBuild.SameGeometry(DesiredBuild))
        {
            PlanningFlags &= ~(ELodFallbackFlags::MemoryBudgetExceeded | ELodFallbackFlags::TileCapExceeded);
            NextBuild = DesiredBuild;
            bGeometryDirty = true;
        }
        UpdateIncrementalStats(Now);
        return true;
    }

    void UpdateOptions()
    {
        const EClipmapBackend Backend = GetRequestedBackend();
        const bool bPyramid = Source->SupportsPyramidCache() && GetRequestedPyramidCache();
        if (DesiredBuild.Backend == Backend && DesiredBuild.bPyramidCache == bPyramid) return;
        UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap options: backend=%d pyramid_cache=%d"), int32(Backend), int32(bPyramid));
        DesiredBuild.Backend = Backend;
        DesiredBuild.bPyramidCache = bPyramid;
        NextBuild = DesiredBuild;
        bGeometryDirty = true;
        bBuildBlocked = false;
        PlanningFlags = AttemptFlags = ELodFallbackFlags::None;
        LodStatus.StagingMemoryBytes = 0;
        LodStatus.Source = {};
        RetryAfter = 0.0;
        AbandonLayout();
        if (Cancellation) Cancellation->Store(true);
    }

    void TickNativeLod(AVoxelClipmapActor& Owner, FIntPoint CameraChunk)
    {
        const FExternalLodConfig Target = NativeStream->GetConfig();
        if (!Target.Epoch) return;
        const FExternalLodConfig Start = NativeRenderer.GetCommittedConfig().Epoch
            ? NativeRenderer.GetCommittedConfig() : Target;
        if (!NativeDraw.Water)
        {
            FClipmapMaterials Materials(Owner);
            if (!Materials.Edge || !Materials.Water || !Materials.IsUsable())
            {
                UE_LOG(LogVoxelClipmap, Warning, TEXT("External clipmap requires masked terrain and Single Layer Water graph assets."));
                NativeStream->TakeReady();
                return;
            }
            const bool bOverworld = Start.World.Dimension == TEXT("minecraft:overworld");
            NativeDraw.Edge.Reset(CreateClipmapMaterial(Materials.Edge.Get(), Owner, bOverworld));
            NativeDraw.Water.Reset(CreateClipmapMaterial(Materials.Water.Get(), Owner, true));
            NativeDraw.bUsePackedRing0 = true;
            NativeDraw.Parents = MoveTemp(Materials);
            ApplyNightLighting(*NativeDraw.Edge, true, true, true);
            if (EndKeyDirectionAndIlluminance.A > 0.0f) ApplyEndKeyLighting(*NativeDraw.Edge);
            bMaskDirty = true;
        }
        const auto SetDrawRegion = [&](const FExternalLodConfig& Config)
        {
            const int32 Radius = FMath::Clamp(Config.Radius, MinRadiusChunks, MaxRadiusChunks);
            if (NativeDrawEpoch != Config.Epoch || Radius != NativeDraw.Radius || ChunkDistance(CameraChunk, NativeDraw.Center) >= RecenterChunks)
            {
                NativeDrawEpoch = Config.Epoch;
                NativeDraw.Center = CameraChunk;
                NativeDraw.Radius = Radius;
                NativeDraw.MinY = Config.World.MinY;
                NativeDraw.Height = Config.World.Height;
                ApplyLayoutParameters(NativeDraw);
                NativeRenderer.RefreshMask(LoadedChunkSections, MaskAffected, NativeDraw.MinY);
            }
        };
        SetDrawRegion(Start);
        if (UploadChunkMask(NativeDraw)) NativeRenderer.RefreshMask(LoadedChunkSections, MaskAffected, NativeDraw.MinY);
        NativeRenderer.Tick(Owner, *NativeStream, *NativeDraw.Edge, *NativeDraw.Water, CameraChunk,
            NativeArenaBudgetBytes, UploadKiBPerFrame, Owner.MaxTilesPerFrame, LoadedChunkSections, Ring0FaceLut);
        NativeDraw.VoxyMaterials = NativeRenderer.GetVoxyMaterials();
        const auto& Committed = NativeRenderer.GetCommittedConfig();
        if (Committed.Epoch) SetDrawRegion(Committed);
        const FIntPoint MaskRadius(NativeDraw.Radius);
        const FIntRect MaskBounds(NativeDraw.Center - MaskRadius, NativeDraw.Center + MaskRadius);
        const bool bNearMaskReady = !bMaskDirty && bUseLoadedChunks && NativeMaskRevision && MaskTexture
            && MaskCenter == NativeDraw.Center && MaskTexture->GetSizeX() == MaskBounds.Width()
            && MaskTexture->GetSizeY() == MaskBounds.Height() && MaskPixels.Num() == MaskBounds.Area();
        NativeRenderer.UpdateCoverage(Target, NativeDraw.Center, NativeCoverageMaxVoxel, bNearMaskReady, NativeMaskRevision,
            MaskBounds, LoadedChunkSections);
    }

    TUniquePtr<FClipmapStreamScheduler> Incremental;
    TSharedPtr<FExternalLodStream, ESPMode::ThreadSafe> NativeStream;
    FExternalLodRenderer NativeRenderer;
    int64 NativeArenaBudgetBytes = 0;
    uint32 NativeDrawEpoch = 0;
    uint64 NativeMaskRevision = 0;
    int32 NativeCoverageMaxVoxel = 16;
    TMap<FIntPoint, FStreamDrawGroup> StreamGroups;
    FClipmapStreamGroupPlans PendingStreamGroups;
    TSet<FIntPoint> AssignedStreamGroups;
    TArray<TSet<FIntPoint>> RetiringStreamGroupSets;
    TOptional<FStreamGroupPublication> PendingStreamPublication;
    TSharedPtr<FStreamSlotReceipt, ESPMode::ThreadSafe> StreamSlotReceipt;
    uint64 StreamSlotSequence = 0, StreamSlotPlan = 0;
    TMap<FIntPoint, FStreamRenderBucket> StreamRenderBuckets;
    TMap<FClipmapPageKey, FResidentPackedTile> StreamResident;
    TSet<FIntPoint> DirtyStreamGroups, DirtyStreamRenderBuckets;
    TArray<FStreamGpuPage> StreamSubmitted[ClipmapStagingSlots];
    TMap<FIntPoint, int32> StreamAvailableColumns;
    TOptional<FIntPoint> StreamLastCamera;
    TOptional<FVector> StreamLastCameraPosition;
    FClipmapPressure StreamPressure;
    int32 StreamVisibleTiles = 0;
    int32 StreamDisplayedCoarseTiles = 0;
    int32 StreamFinalBricks = 0, StreamPendingFinalBricks = 0;
    uint64 SourceEpoch = 0;
    bool bStreamCoverageReady = false, bStreamFinalCommitted = false, bStreamBudgetRejected = false;
    bool bStreamRefreshPending = false;
    bool bRetainingTransfer = false;
    FIntPoint StreamProxyStart = FIntPoint::ZeroValue;
    int64 StreamRefreshStartTiles = 0, StreamRefreshStartBytes = 0;

    TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> Source;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation;
    TSharedPtr<FClipmapVisibility, ESPMode::ThreadSafe> Visibility;
    TFuture<FBuildResult> BuildFuture;
    FClipmapMaterials RequestedMaterials;
    FClipmapDrawLayout ActiveDraw, PreparedDraw, NativeDraw;
    struct FWaterSimParams
    {
        TStrongObjectPtr<UTexture> Derivatives;
        TStrongObjectPtr<UTexture> SlopeMoments;
        float Ready = 0.0f;
        float WindStrength = 0.18f;
        float WaterP2 = 1.0f;
        float ReflectionHaze = 1.0f;
        float Rain = 0.0f;
        FVector2f OpticalScale{1.0f, 1.0f};
        TWeakObjectPtr<UMaterialInstanceDynamic> NearWater;
        TWeakObjectPtr<UTexture> BoundaryTint;
        FLinearColor BoundaryInfo{0, 0, 0, 0};
        FLinearColor BoundaryBounds{0, 0, 0, 0};
        bool bSet = false;
    };
    FWaterSimParams WaterSim;
    float BlockLightEnergy = 0.0f;
    FLinearColor MoonIlluminance{0, 0, 0, 0};
    FLinearColor MoonDirection{0, 0, 1, 0};
    FLinearColor EndKeyDirectionAndIlluminance{0, 0, 1, 0};
    FLinearColor EndKeyColor{FLinearColor::Black};
    TStrongObjectPtr<UTexture2DArray> Ring0Atlas;
    TStrongObjectPtr<UTexture> Ring0SourceRects;
    TArray<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicMaterialProps;
    TArray<FClipmapRing0FaceLutGpu> Ring0FaceLut;
    bool bAllLodTextures = false;

    TStrongObjectPtr<UTexture2D> MaskTexture;
    TArray<uint32> MaskPixels;
    TSet<FIntPoint> MaskChanges;
    FIntPoint MaskCenter = FIntPoint::ZeroValue;
    int32 MaskMinY = 0;
    FIntRect MaskAffected{0, 0, 0, 0};
    FIntRect RoutedLoadedBounds{0, 0, 0, 0};
    FIntRect MaskPreviousBounds{0, 0, 0, 0}, MaskCurrentBounds{0, 0, 0, 0};
    TMap<FIntPoint, uint32> LoadedChunkSections;
    FIntRect LoadedChunkBounds{0, 0, 0, 0};
    FSourceStats SourceStats, PreparedSourceStats;
    TMap<FTileKey, FResidentTile> Active;
    TMap<FTileKey, FResidentTile> Staged;
    FClipmapArena::FPtr ActiveArena, PackedArena;
    TMap<FTileKey, FResidentPackedTile> PackedActive, PackedStaged;
    TArray<UClipmapRingComponent*, TInlineAllocator<MaxLevelCount>> Rings;
    TSet<FTileKey> Reused;
    TArray<FTileKey> RefreshTiles;
    TMap<FIntPoint, uint64> PendingSavedColumns, BuildingSavedColumns;
    TArray<FIntPoint> LastRefreshedColumns;
    TArray<FTileMesh> Waiting;
    TArray<UClipmapTileComponent*> Retiring;
    FStreamingStatus Status;
    FLodLayoutStatus LodStatus;
    ELodFallbackFlags PlanningFlags = ELodFallbackFlags::None;
    ELodFallbackFlags AttemptFlags = ELodFallbackFlags::None;
    ELodFallbackFlags CommittedFlags = ELodFallbackFlags::None;
    ELodFallbackFlags PreparedRefreshFlags = ELodFallbackFlags::None;
    FIntPoint RequestedCenter = FIntPoint::ZeroValue;
    FIntPoint BlockedCenter = FIntPoint::ZeroValue;
    FBuildSettings DesiredBuild, NextBuild, PreparedBuild;
    uint64 UploadFrame = MAX_uint64;
    uint64 SavedRevision = 0;
    int64 UploadedBytesThisFrame = 0;
    int64 PreparedGpuBytes = 0;
    int64 PreparedPackedQuads = 0;
    int32 PreparedPackedBricks = 0;
    int64 RefreshUploadBytes = 0;
    int32 Cursor = 0;
    int32 UploadKiBPerFrame = 768;
    int32 FullyMaskedTileCount = 0;
    int32 FullyMaskedPackedTiles = 0;
    double RetryAfter = 0.0;
    bool bLayoutPending = false;
    bool bRefreshPending = false;
    bool bRestoreCached = false;
    bool bPreparedLayoutCacheHit = false;
    bool bPreparedSavedColumnsDeferred = false;
    bool bGeometryDirty = true;
    bool bBuildBlocked = false;
    bool bUseLoadedChunks = false;
    bool bMaskDirty = false;
};

AVoxelClipmapActor::AVoxelClipmapActor() : Stream(MakePimpl<FClipmapStreamState>())
{
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.TickGroup = TG_PostUpdateWork;
    // The material build commandlet must load these graphs after the startup root set closes.
    if (IsRunningCommandlet() && FParse::Param(FCommandLine::Get(), TEXT("ClipmapEditMaterials")))
    {
        return;
    }
    static ConstructorHelpers::FObjectFinderOptional<UMaterialInterface> Terrain(
        TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapTerrain.M_ClipmapTerrain"));
    static ConstructorHelpers::FObjectFinderOptional<UMaterialInterface> Edge(
        TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapTerrainEdge.M_ClipmapTerrainEdge"));
    static ConstructorHelpers::FObjectFinderOptional<UMaterialInterface> Water(
        TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapWater.M_ClipmapWater"));
    TerrainMaterial = Terrain.Get();
    TerrainEdgeMaterial = Edge.Get();
    WaterMaterial = Water.Get();
}

AVoxelClipmapActor::~AVoxelClipmapActor() = default;

void AVoxelClipmapActor::SetVoxelSource(TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> InSource, uint64 WorldEpoch)
{
    check(IsInGameThread());
    Stream->Reset();
    Stream->Source = MoveTemp(InSource);
    Stream->SourceEpoch = WorldEpoch;
}

void AVoxelClipmapActor::SetExternalLodStream(TSharedPtr<FExternalLodStream, ESPMode::ThreadSafe> InStream,
    int64 ArenaBudgetBytes)
{
    check(IsInGameThread());
    if (Stream->NativeStream == InStream)
    {
        check(!InStream || Stream->NativeArenaBudgetBytes == ArenaBudgetBytes);
        return;
    }
    check(!InStream || ArenaBudgetBytes > 0);
    Stream->NativeRenderer.Reset();
    Stream->NativeDraw = {};
    Stream->NativeDrawEpoch = 0;
    Stream->NativeArenaBudgetBytes = InStream ? ArenaBudgetBytes : 0;
    Stream->NativeStream = MoveTemp(InStream);
}

void AVoxelClipmapActor::SetExternalLodCoverageMaxVoxel(int32 MaxVoxel)
{
    check(IsInGameThread());
    Stream->NativeCoverageMaxVoxel = MaxVoxel > 0 ? FMath::Min(MaxVoxel, 256) : 16;
}

FExternalLodStatus AVoxelClipmapActor::GetExternalLodStatus() const
{
    if (!Stream->NativeStream) return {};
    FExternalLodStatus Result = Stream->NativeStream->GetStatus();
    const auto Render = Stream->NativeRenderer.GetStatus();
    Result.CommittedSource = Render.CommittedSource;
    Result.CommittedEpoch = Render.CommittedEpoch;
    Result.AppliedRevision = Render.AppliedRevision;
    Result.BootstrapEpoch = Render.BootstrapEpoch;
    Result.BootstrapRevision = Render.BootstrapRevision;
    Result.BootstrapWaitingForDrawable = Render.BootstrapWaitingForDrawable;
    Result.DrawablePublicationEpoch = Render.DrawablePublicationEpoch;
    Result.DrawablePublicationRevision = Render.DrawablePublicationRevision;
    Result.DrawablePublicationRenderFrame = Render.DrawablePublicationRenderFrame;
    Result.ArenaBudgetBytes = Stream->NativeArenaBudgetBytes;
    Result.ArenaBytes = Render.ArenaBytes;
    Result.ArenaReservedBytes = Render.ArenaReservedBytes;
    Result.UploadBytes = Render.UploadBytes;
    Result.ResidentPages = Render.ResidentPages;
    Result.MaskedPages = Render.MaskedPages;
    Result.PendingPages += Render.PendingPages;
    Result.StagingPagesRemaining = Render.StagingPagesRemaining;
    Result.UploadFencesPending = Render.UploadFencesPending;
    Result.WaterQuads = Render.WaterQuads;
    Result.SlopedWaterQuads = Render.SlopedWaterQuads;
    Result.VoxyAtlasBytes = Render.VoxyAtlasBytes;
    Result.VoxyAtlasUploadBytes = Render.VoxyAtlasUploadBytes;
    Result.VoxyModelsUploaded = Render.VoxyModelsUploaded;
    Result.bVoxyAtlasError = Render.bVoxyAtlasError;
    Result.SolidQuads = Render.SolidQuads;
    Result.UnresolvedBlocks = Render.UnresolvedBlocks;
    Result.UnresolvedBiomes = Render.UnresolvedBiomes;
    Result.WaterBatches = Render.WaterBatches;
    Result.SolidBatches = Render.SolidBatches;
    Result.FirstGpuCommitMs = Render.FirstGpuCommitMs;
    Result.bMemoryPressure |= Render.bMemoryPressure;
    Result.Coverage = Render.Coverage;
    if (Result.Coverage.Epoch)
    {
        const bool bCurrent = Result.Coverage.WorldSerial == Result.WorldSerial && Result.Coverage.Epoch == Result.Epoch
            && Result.CommittedSource == Result.Source
            && !Stream->bMaskDirty && Result.Coverage.MaxVoxel == Stream->NativeCoverageMaxVoxel
            && Result.Coverage.CenterBlock == Stream->NativeDraw.Center * ChunkEdge;
        if (!bCurrent) Result.Coverage = {};
    }
    return Result;
}

void AVoxelClipmapActor::QueueSavedColumns(TConstArrayView<FIntPoint> Chunks)
{
    check(IsInGameThread());
    if (!Stream->Source || !Stream->Source->SupportsPyramidCache()) return;
    FClipmapStreamState& State = *Stream;
    if (State.Incremental)
    {
        State.Incremental->QueueSavedColumns(Chunks);
        return;
    }
    const FIntRect Requested(State.RequestedCenter - FIntPoint(State.NextBuild.Radius),
        State.RequestedCenter + FIntPoint(State.NextBuild.Radius));
    bool bTouchesWork = false;
    const uint64 Revision = ++State.SavedRevision;
    for (const FIntPoint Chunk : Chunks)
    {
        State.PendingSavedColumns.Add(Chunk, Revision);
        bTouchesWork |= Requested.Contains(Chunk) || State.BuildingSavedColumns.Contains(Chunk);
    }
    if (State.NextBuild.bPyramidCache && bTouchesWork)
    {
        State.bBuildBlocked = false;
        // The initial layout can provide a coherent earlier snapshot. New saves stay pending and
        // hold the strict capture barrier until they have been applied.
        if (State.Status.CommittedLayouts > 0)
        {
            if (State.Cancellation) State.Cancellation->Store(true);
            if (State.bLayoutPending) State.AbandonLayout();
        }
    }
}

void AVoxelClipmapActor::EnableLoadedChunkMask()
{
    check(IsInGameThread() && !Stream->Source);
    Stream->bUseLoadedChunks = true;
}

UTexture* AVoxelClipmapActor::GetWaterHandoffMask(FLinearColor& Info) const
{
    check(IsInGameThread());
    Info = FLinearColor::Transparent;
    const FClipmapDrawLayout& Draw = Stream->NativeStream ? Stream->NativeDraw : Stream->ActiveDraw;
    if (IsHidden() || !Stream->bUseLoadedChunks || !Stream->MaskTexture || !Draw.Water ||
        Stream->MaskCenter != Draw.Center || Stream->MaskMinY != Draw.MinY || Stream->MaskTexture->GetSizeX() != 2 * Draw.Radius)
    {
        return nullptr;
    }
    const FIntPoint Origin = (Draw.Center - FIntPoint(Draw.Radius)) * ChunkEdge;
    Info = FLinearColor(float(Origin.X), float(Origin.Y), float(Draw.MinY), float(2 * Draw.Radius));
    return Stream->MaskTexture.Get();
}

void AVoxelClipmapActor::SetRenderRadius(int32 Radius)
{
    check(IsInGameThread() && !Stream->Source);
    Stream->DesiredBuild.Radius = NormalizeRadius(Radius);
    Stream->NextBuild = Stream->DesiredBuild;
}

void AVoxelClipmapActor::SetStreamingSettings(const FStreamingSettings& Settings)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    FBuildSettings Build = Settings.Build;
    Build.Backend = State.DesiredBuild.Backend;
    Build.bPyramidCache = State.DesiredBuild.bPyramidCache;
    const bool bNewLayout = !State.DesiredBuild.SameGeometry(Build);
    const bool bNewParseBudget = State.DesiredBuild.ParseWorkers != Settings.Build.ParseWorkers;
    State.DesiredBuild = Build;
    if (MaxTilesPerFrame != Settings.TilesPerFrame || State.UploadKiBPerFrame != Settings.UploadKiBPerFrame)
    {
        State.Status.PeakUploadsPerFrame = 0;
        State.Status.PeakUploadBytesPerFrame = 0;
    }
    MaxTilesPerFrame = Settings.TilesPerFrame;
    State.UploadKiBPerFrame = Settings.UploadKiBPerFrame;
    if (bNewLayout)
    {
        State.NextBuild = State.DesiredBuild;
        State.bGeometryDirty = true;
        State.bBuildBlocked = false;
        State.PlanningFlags = State.AttemptFlags = ELodFallbackFlags::None;
        State.LodStatus.StagingMemoryBytes = 0;
        State.LodStatus.Source = {};
        State.RetryAfter = 0.0;
        State.AbandonLayout();
    }
    State.NextBuild.ParseWorkers = Settings.Build.ParseWorkers;
    State.NextBuild.bQueueWhenBusy = Settings.Build.bQueueWhenBusy;
    if ((bNewLayout || bNewParseBudget) && State.Cancellation)
    {
        State.Cancellation->Store(true);
    }
}

void AVoxelClipmapActor::SetLayoutLocked(bool bLocked)
{
    check(IsInGameThread());
    Stream->LodStatus.bLayoutLocked = bLocked;
}

bool AVoxelClipmapActor::IsLayoutLocked() const
{
    return Stream->LodStatus.bLayoutLocked;
}

FLodLayoutStatus AVoxelClipmapActor::GetLodLayoutStatus() const
{
    check(IsInGameThread());
    FLodLayoutStatus Status = Stream->LodStatus;
    Status.EffectiveBuild = Stream->NextBuild;
    Status.FallbackFlags = Stream->PlanningFlags | Stream->AttemptFlags | Stream->CommittedFlags;
    if (const FClipmapArena* Arena = Stream->ActiveArena ? Stream->ActiveArena.Get() : Stream->PackedArena.Get())
    {
        Status.Packed.ArenaUsedBytes = Arena->GetUsedBytes();
        Status.Packed.ArenaReservedBytes = Arena->GetReservedBytes();
        Status.Packed.ArenaFragmentation = Arena->GetFragmentation();
        Status.Packed.StagingReservedBytes = ClipmapStagingBytes;
        Status.Packed.StagingPeakInFlightBytes = Arena->GetPeakStagingBytes();
        TArray<FClipmapRingViewStats, TInlineAllocator<MaxLevelCount>> Views;
        uint64 Frame = 0;
        for (const UClipmapRingComponent* Ring : Stream->Rings)
        {
            Frame = FMath::Max(Frame, Views.Add_GetRef(Ring->GetViewStats()).Frame);
        }
        if (Frame > 0 && GFrameCounter - Frame <= 8)
        {
            for (const auto& View : Views)
            {
                if (View.Frame != Frame) continue;
                Status.Packed.ViewVisibleSubBricks += View.Bricks;
                Status.Packed.ViewVisibleQuads += View.Quads;
                Status.Packed.HzbCulledTiles += View.HzbCulledTiles;
                Status.Packed.RingBatches += View.Batches;
            }
        }
    }
    return Status;
}

void AVoxelClipmapActor::SetLoadedChunks(const TSet<FIntPoint>& Chunks)
{
    check(IsInGameThread());
    TMap<FIntPoint, uint32> SectionMasks;
    SectionMasks.Reserve(Chunks.Num());
    for (FIntPoint Chunk : Chunks)
    {
        SectionMasks.Add(Chunk, 0xFFFFFFFFu);
    }
    SetLoadedChunkSections(SectionMasks);
}

void AVoxelClipmapActor::ApplyLoadedChunkChanges(const TMap<FIntPoint, bool>& Changes)
{
    check(IsInGameThread());
    if (Changes.IsEmpty()) return;
    TMap<FIntPoint, uint32> SectionChanges;
    SectionChanges.Reserve(Changes.Num());
    for (const auto& Pair : Changes)
    {
        SectionChanges.Add(Pair.Key, Pair.Value ? 0xFFFFFFFFu : 0u);
    }
    ApplyLoadedChunkSectionChanges(SectionChanges);
}

void AVoxelClipmapActor::SetLoadedChunkSections(const TMap<FIntPoint, uint32>& ColumnSectionMasks)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    TMap<FIntPoint, uint32> Filtered;
    Filtered.Reserve(ColumnSectionMasks.Num());
    for (const auto& Pair : ColumnSectionMasks)
    {
        if (Pair.Value != 0u)
        {
            Filtered.Add(Pair.Key, Pair.Value);
        }
    }
    if (State.Incremental || State.NativeStream)
    {
        for (const auto& Old : State.LoadedChunkSections)
        {
            if (Filtered.FindRef(Old.Key) != Old.Value) State.MaskChanges.Add(Old.Key);
        }
        for (const auto& New : Filtered)
        {
            if (State.LoadedChunkSections.FindRef(New.Key) != New.Value) State.MaskChanges.Add(New.Key);
        }
        if (State.MaskChanges.IsEmpty()) return;
    }
    State.LoadedChunkSections = MoveTemp(Filtered);
    State.UpdateLoadedChunkBounds();
}

void AVoxelClipmapActor::ApplyLoadedChunkSectionChanges(const TMap<FIntPoint, uint32>& Changes)
{
    check(IsInGameThread());
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ApplyNearMaskDeltaGT);
    if (Changes.IsEmpty()) return;
    FClipmapStreamState& State = *Stream;
    bool bAnyChanged = false;
    for (const auto& Pair : Changes)
    {
        const uint32 Old = State.LoadedChunkSections.FindRef(Pair.Key);
        if (Pair.Value == Old) continue;
        bAnyChanged = true;
        if (Pair.Value != 0u) State.LoadedChunkSections.Add(Pair.Key, Pair.Value);
        else State.LoadedChunkSections.Remove(Pair.Key);
        if (State.Incremental || State.NativeStream) State.MaskChanges.Add(Pair.Key);
    }
    if (bAnyChanged)
    {
        State.UpdateLoadedChunkBounds();
    }
}

void AVoxelClipmapActor::SetNightLighting(float BlockLightEnergy, const FLinearColor& MoonIlluminance,
    const FLinearColor& MoonDirection)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    const bool bEnergyChanged = State.BlockLightEnergy != BlockLightEnergy;
    const bool bMoonChanged = State.MoonIlluminance != MoonIlluminance;
    const bool bDirectionChanged = State.MoonDirection != MoonDirection;
    if (!bEnergyChanged && !bMoonChanged && !bDirectionChanged) return;
    State.BlockLightEnergy = BlockLightEnergy;
    State.MoonIlluminance = MoonIlluminance;
    State.MoonDirection = MoonDirection;

    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials;
    for (const FClipmapDrawLayout* Draw : {&State.ActiveDraw, &State.PreparedDraw, &State.NativeDraw})
    {
        for (UMaterialInstanceDynamic* Material : Draw->SolidMaterials())
        {
            if (Material) Materials.AddUnique(Material);
        }
    }
    for (UMaterialInstanceDynamic* Material : Materials)
        State.ApplyNightLighting(*Material, bEnergyChanged, bMoonChanged, bDirectionChanged);
}

void AVoxelClipmapActor::SetEndKeyLighting(const FLinearColor& DirectionAndIlluminance, const FLinearColor& Color)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    if (State.EndKeyDirectionAndIlluminance == DirectionAndIlluminance && State.EndKeyColor == Color) return;
    State.EndKeyDirectionAndIlluminance = DirectionAndIlluminance;
    State.EndKeyColor = Color;
    for (const FClipmapDrawLayout* Draw : {&State.ActiveDraw, &State.PreparedDraw, &State.NativeDraw})
    {
        for (UMaterialInstanceDynamic* Material : Draw->SolidMaterials())
        {
            if (Material) State.ApplyEndKeyLighting(*Material);
        }
    }
}

void AVoxelClipmapActor::SetWaterSimulationTextures(UTexture* DerivativesTex, UTexture* SlopeMomentsTex,
    float Ready, float WindStrength, float WaterP2, float ReflectionHaze, float Rain, FVector2f OpticalScale,
    UMaterialInstanceDynamic* NearWater, UTexture* BoundaryTint, const FLinearColor& BoundaryInfo,
    const FLinearColor& BoundaryBounds)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    State.WaterSim.Derivatives.Reset(DerivativesTex);
    State.WaterSim.SlopeMoments.Reset(SlopeMomentsTex);
    State.WaterSim.Ready = Ready;
    State.WaterSim.WindStrength = WindStrength;
    State.WaterSim.WaterP2 = WaterP2;
    State.WaterSim.ReflectionHaze = ReflectionHaze;
    State.WaterSim.Rain = Rain;
    State.WaterSim.OpticalScale = OpticalScale;
    State.WaterSim.NearWater = NearWater;
    State.WaterSim.BoundaryTint = BoundaryTint;
    State.WaterSim.BoundaryInfo = BoundaryInfo;
    State.WaterSim.BoundaryBounds = BoundaryBounds;
    State.WaterSim.bSet = true;
    State.ApplyWaterSimParameters(State.ActiveDraw);
    State.ApplyWaterSimParameters(State.PreparedDraw);
    State.ApplyWaterSimParameters(State.NativeDraw);
}

void AVoxelClipmapActor::RefreshMaterialLut(TConstArrayView<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicProps)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    State.DynamicMaterialProps.Reset(DynamicProps.Num());
    State.DynamicMaterialProps.Append(DynamicProps.GetData(), DynamicProps.Num());
    if (State.ActiveArena) State.ActiveArena->UpdateMaterialLut(State.DynamicMaterialProps);
    if (State.PackedArena && State.PackedArena != State.ActiveArena)
        State.PackedArena->UpdateMaterialLut(State.DynamicMaterialProps);
}

void AVoxelClipmapActor::SetRing0TextureAtlas(UTexture2DArray* AtlasArray,
    TConstArrayView<FClipmapRing0FaceLutGpu> FaceLut, UTexture* SourceRects)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    State.Ring0Atlas.Reset(AtlasArray);
    State.Ring0SourceRects.Reset(SourceRects);
    if (AtlasArray && !FaceLut.IsEmpty())
    {
        State.Ring0FaceLut.Reset(FaceLut.Num());
        State.Ring0FaceLut.Append(FaceLut.GetData(), FaceLut.Num());
    }
    else
    {
        State.Ring0FaceLut.Reset();
    }
    if (State.ActiveArena)
    {
        State.ActiveArena->UpdateRing0FaceLut(State.Ring0FaceLut);
    }
    if (State.PackedArena && State.PackedArena != State.ActiveArena)
    {
        State.PackedArena->UpdateRing0FaceLut(State.Ring0FaceLut);
    }
    State.ApplyRing0AtlasParameters(State.ActiveDraw);
    State.ApplyRing0AtlasParameters(State.PreparedDraw);
    State.ApplyRing0AtlasParameters(State.NativeDraw);
    State.NativeRenderer.SetFaceLut(State.Ring0FaceLut);
}

void AVoxelClipmapActor::SetWaterbedLighting(const UMaterialInstanceDynamic* NearSolid)
{
    check(IsInGameThread());
    const bool bEnabled = NearSolid && CVarClipmapWaterbedLighting.GetValueOnGameThread() != 0;
    const FClipmapStreamState& State = *Stream;
    const FClipmapDrawLayout& Draw = State.NativeStream ? State.NativeDraw : State.ActiveDraw;
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials;
    for (const FClipmapDrawLayout* Layout : {&Draw, State.NativeStream ? nullptr : &State.PreparedDraw})
    {
        if (!Layout) continue;
        for (UMaterialInstanceDynamic* Material : {Layout->Terrain.Get(), Layout->Edge.Get()})
        {
            if (Material) Materials.AddUnique(Material);
        }
        for (UMaterialInstanceDynamic* Material : Layout->VoxyMaterials) Materials.AddUnique(Material);
    }
    for (UMaterialInstanceDynamic* Material : Materials)
        Material->SetScalarParameterValue(TEXT("ClipmapWaterbedLighting"), bEnabled ? 1.0f : 0.0f);
    if (!bEnabled || Materials.IsEmpty()) return;

    static const FName Scalars[] = {TEXT("TerrainFilter"), TEXT("OverworldSkyOcclusion"), TEXT("FallbackBlockFill"),
        TEXT("EmissiveBase"), TEXT("EmissiveDayBoost")};
    static const FName Vectors[] = {TEXT("AtlasDimensions"), TEXT("FallbackSkyFill"), TEXT("AmbientFloor")};
    static const FName Textures[] = {TEXT("VoxelAtlas"), TEXT("NormalAtlas"), TEXT("PbrAtlas"), TEXT("LightingLodVolume")};
    for (const FName Name : Scalars)
    {
        float Value;
        if (NearSolid->GetScalarParameterValue(FMaterialParameterInfo(Name), Value))
            for (UMaterialInstanceDynamic* Material : Materials) Material->SetScalarParameterValue(Name, Value);
    }
    for (const FName Name : Vectors)
    {
        FLinearColor Value;
        if (NearSolid->GetVectorParameterValue(FMaterialParameterInfo(Name), Value))
            for (UMaterialInstanceDynamic* Material : Materials) Material->SetVectorParameterValue(Name, Value);
    }
    for (const FName Name : Textures)
    {
        UTexture* Value = nullptr;
        if (NearSolid->GetTextureParameterValue(FMaterialParameterInfo(Name), Value) && Value)
            for (UMaterialInstanceDynamic* Material : Materials) Material->SetTextureParameterValue(Name, Value);
    }
}

void AVoxelClipmapActor::SetAllLodTextures(bool bEnabled)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    if (State.bAllLodTextures == bEnabled)
    {
        return;
    }
    State.bAllLodTextures = bEnabled;
    State.ApplyRing0AtlasParameters(State.ActiveDraw);
    State.ApplyRing0AtlasParameters(State.PreparedDraw);
}

void FClipmapStreamState::UpdateLoadedChunkBounds()
{
    UpdateRefreshedColumnMask();
    LoadedChunkBounds = FIntRect(0, 0, 0, 0);
    if (!LoadedChunkSections.IsEmpty())
    {
        FIntPoint Min(MAX_int32), Max(MIN_int32);
        for (const auto& Pair : LoadedChunkSections)
        {
            Min.X = FMath::Min(Min.X, Pair.Key.X);
            Min.Y = FMath::Min(Min.Y, Pair.Key.Y);
            Max.X = FMath::Max(Max.X, Pair.Key.X);
            Max.Y = FMath::Max(Max.Y, Pair.Key.Y);
        }
        // Include neighboring planes so rounding at a chunk or tile boundary cannot expose an unmasked face.
        LoadedChunkBounds = FIntRect(Min - FIntPoint(1), Max + FIntPoint(2));
    }
    bMaskDirty = true;
}

int32 AVoxelClipmapActor::GetFullyMaskedTileCount() const
{
    check(IsInGameThread());
    return Stream->FullyMaskedTileCount + Stream->FullyMaskedPackedTiles;
}

FStreamingStatus AVoxelClipmapActor::GetStreamingStatus() const
{
    check(IsInGameThread());
    FStreamingStatus Status = Stream->Status;
    Status.VisibleTiles = Stream->Active.Num() + Stream->PackedActive.Num()
        + (Status.CommittedLayouts == 0 && !Stream->bUseLoadedChunks ? Stream->Staged.Num() : 0);
    Status.StagedTiles = Stream->Staged.Num()
        + (Stream->PreparedBuild.Backend == EClipmapBackend::PackedArena && Stream->bLayoutPending ? Stream->Cursor : 0);
    Status.PendingUploads = Stream->bLayoutPending ? Stream->Waiting.Num() - Stream->Cursor : 0;
    Status.RetiringTiles = Stream->Retiring.Num() + (Stream->ActiveArena ? Stream->ActiveArena->GetRetiringTiles() : 0);
    Status.bBuilding = Stream->BuildFuture.IsValid();
    Status.bSavedTerrainPending = Stream->HasSavedTerrainInLayout();
    if (Stream->Incremental)
    {
        Status.VisibleTiles = Stream->StreamVisibleTiles;
        Status.StagedTiles = Stream->CountStreamSubmitted();
        Status.PendingUploads = Stream->Incremental->GetReady().Num();
        Status.bBuilding = !Stream->bStreamFinalCommitted;
        Status.bSavedTerrainPending = Stream->Incremental->HasPendingSaves() || Stream->bStreamRefreshPending;
    }
    return Status;
}

FGeometryStatus AVoxelClipmapActor::GetGeometryStatus() const
{
    check(IsInGameThread());
    FGeometryStatus Geometry;
    Geometry.Source = Stream->SourceStats;
    if (Stream->ActiveArena)
    {
        Geometry.ResidentBufferBytes += Stream->ActiveArena->GetUsedBytes();
        Geometry.ActiveBufferBytes += Stream->ActiveArena->GetSharedGeometryBytes();
        const auto AddActiveRanges = [&Geometry](const auto& Map)
        {
            for (const auto& Pair : Map)
            {
                const auto& Allocation = Pair.Value.Allocation;
                Geometry.ActiveBufferBytes += Allocation.QuadBytes.Size
                    + int64(Allocation.BrickIndices.Size) * sizeof(FPackedClipmapBrickGpu);
            }
        };
        if (Stream->Incremental) AddActiveRanges(Stream->StreamResident);
        else AddActiveRanges(Stream->PackedActive);
        Geometry.ActiveTriangles += Stream->LodStatus.Packed.ResidentQuads * 2;
    }
    if (Stream->PackedArena && Stream->PackedArena != Stream->ActiveArena)
    {
        Geometry.ResidentBufferBytes += Stream->PackedArena->GetUsedBytes();
    }
    const auto Add = [&](const UClipmapTileComponent& Tile, bool bActive)
    {
        const int64 Bytes = Tile.GetBufferBytes();
        Geometry.ResidentBufferBytes += Bytes;
        if (bActive)
        {
            Geometry.ActiveTriangles += Tile.GetTriangleCount();
            Geometry.ActiveBufferBytes += Bytes;
        }
    };
    for (const auto& Tile : Stream->Active)
    {
        Add(*Tile.Value.Component, true);
    }
    for (const auto& Tile : Stream->Staged)
    {
        Add(*Tile.Value.Component, Stream->Status.CommittedLayouts == 0 && !Stream->bUseLoadedChunks);
    }
    for (const UClipmapTileComponent* Tile : Stream->Retiring)
    {
        Add(*Tile, false);
    }
    return Geometry;
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GClipmapStats(TEXT("mcue.Clipmap.Stats"),
    TEXT("Show active clipmap tiles, triangles and vertex/index buffer memory in this world."),
    FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda(
        [](const TArray<FString>&, UWorld* World, FOutputDevice& Output)
        {
            if (!World)
            {
                return;
            }
            int32 Tiles = 0, Staged = 0, Retiring = 0, Masked = 0, MaskedTiles = 0;
            int64 Triangles = 0, ActiveBytes = 0, ResidentBytes = 0, PeakBytes = 0;
            FSourceStats Source;
            for (TActorIterator<AVoxelClipmapActor> It(World); It; ++It)
            {
                const FStreamingStatus Status = It->GetStreamingStatus();
                const FGeometryStatus Geometry = It->GetGeometryStatus();
                Tiles += Status.VisibleTiles;
                Staged += Status.StagedTiles;
                Retiring += Status.RetiringTiles;
                Masked += Status.MaskedChunks;
                MaskedTiles += It->GetFullyMaskedTileCount();
                Source.ParsedChunks += Geometry.Source.ParsedChunks;
                Source.CachedChunks += Geometry.Source.CachedChunks;
                Source.MissingChunks += Geometry.Source.MissingChunks;
                Source.SkippedChunks += Geometry.Source.SkippedChunks;
                Source.CacheWriteFailures += Geometry.Source.CacheWriteFailures;
                Source.CacheBytes += Geometry.Source.CacheBytes;
                Source.ParseMs += Geometry.Source.ParseMs;
                Triangles += Geometry.ActiveTriangles;
                ActiveBytes += Geometry.ActiveBufferBytes;
                ResidentBytes += Geometry.ResidentBufferBytes;
                PeakBytes = FMath::Max(PeakBytes, Status.PeakUploadBytesPerFrame);
            }
            constexpr double MiB = 1024.0 * 1024.0;
            Output.Logf(TEXT("Clipmap active_tiles=%d triangles=%lld geometry_vram=%.2f MiB (%lld B active, %lld B resident) "
                "staged=%d retiring=%d masked_chunks=%d fully_masked_tiles=%d peak_actor_upload=%.1f KiB/frame "
                "mca_parse_ms=%.2f parsed=%d cached=%d missing=%d skipped=%d cache_mib=%.2f cache_write_errors=%d"),
                Tiles, Triangles, ResidentBytes / MiB, ActiveBytes, ResidentBytes, Staged, Retiring, Masked, MaskedTiles, PeakBytes / 1024.0,
                Source.ParseMs, Source.ParsedChunks, Source.CachedChunks, Source.MissingChunks, Source.SkippedChunks,
                Source.CacheBytes / MiB, Source.CacheWriteFailures);
        }));

void AVoxelClipmapActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    SetExternalLodStream(nullptr, 0);
    SetVoxelSource(nullptr);
    Stream->WaterSim = {};
    Stream->Ring0Atlas.Reset();
    Stream->Ring0SourceRects.Reset();
    Stream->Ring0FaceLut.Reset();
    Super::EndPlay(EndPlayReason);
}

void AVoxelClipmapActor::Tick(float DeltaSeconds)
{
    Super::Tick(DeltaSeconds);
    UWorld* World = GetWorld();
    if ((!Stream->Source && !Stream->NativeStream) || !World->Scene || World->Scene->GetShaderPlatform() != SP_PCD3D_SM6)
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamTick);
    FClipmapStreamState& State = *Stream;
    if (State.UploadFrame != GFrameCounter)
    {
        State.UploadFrame = GFrameCounter;
        State.Status.UploadedThisFrame = 0;
        State.UploadedBytesThisFrame = 0;
    }
    State.RetireTiles();
    if (State.ActiveArena) State.ActiveArena->Pump();
    if (State.PackedArena && State.PackedArena != State.ActiveArena) State.PackedArena->Pump();
    const FClipmapDrawLayout& CurrentDraw = State.Status.CommittedLayouts || State.Incremental
        ? State.ActiveDraw : State.PreparedDraw;
    const bool bMaskUpdated = State.UploadChunkMask(CurrentDraw);
    if (bMaskUpdated)
    {
        State.HideFullyMaskedTiles();
    }

    FVector Camera;
    if (IsValid(CameraTarget))
    {
        Camera = CameraTarget->GetActorLocation();
    }
    else
    {
        const APlayerController* Player = World->GetFirstPlayerController();
        if (!Player || !Player->PlayerCameraManager)
        {
            return;
        }
        Camera = Player->PlayerCameraManager->GetCameraLocation();
    }
    constexpr double MaxCenter = MAX_int32 / ChunkEdge - 2 * MaxRadiusChunks - 1;
    const double X = -Camera.Y / ChunkCm, Z = Camera.X / ChunkCm;
    if (!FMath::IsFinite(X) || !FMath::IsFinite(Z) || !FMath::IsFinite(Camera.Z)
        || FMath::Abs(X) > MaxCenter || FMath::Abs(Z) > MaxCenter)
    {
        return;
    }
    const FIntPoint CameraChunk(FMath::FloorToInt32(X), FMath::FloorToInt32(Z));
    if (State.NativeStream)
    {
        if (!State.LodStatus.bLayoutLocked) State.TickNativeLod(*this, CameraChunk);
        return;
    }
    if (bMaskUpdated) State.RefreshActiveMaterials();
    if (State.LodStatus.bLayoutLocked) return;
    State.UpdateOptions();
    const double Now = FPlatformTime::Seconds();
    const bool bIncremental = GetRequestedIncrementalStreaming() && State.DesiredBuild.bPyramidCache
        && State.DesiredBuild.Backend == EClipmapBackend::PackedArena;
    if (State.TickIncremental(*this, bIncremental, CameraChunk, Camera, Now, DeltaSeconds)) return;
    if (State.bBuildBlocked)
    {
        if (ChunkDistance(CameraChunk, State.BlockedCenter) < RecenterChunks) return;
        State.bBuildBlocked = false;
        State.NextBuild = State.DesiredBuild;
        State.PlanningFlags = State.AttemptFlags = ELodFallbackFlags::None;
        State.LodStatus.StagingMemoryBytes = 0;
        State.LodStatus.Source = {};
    }
    if (State.BuildFuture.IsValid())
    {
        if (ChunkDistance(CameraChunk, State.RequestedCenter) >= State.NextBuild.Radius)
        {
            State.Cancellation->Store(true);
        }
        if (!State.BuildFuture.IsReady())
        {
            return;
        }
        if (!State.Cancellation->Load() && State.NextBuild.Backend == EClipmapBackend::PackedArena
            && State.PackedArena && State.PackedArena->GetRetiringTiles())
        {
            return; // Submitted ranges can be reused once the in-flight GPU fence passes.
        }
        FBuildResult Built = State.BuildFuture.Consume();
        const bool bCancelled = State.Cancellation->Load();
        State.Cancellation.Reset();
        if (!bCancelled && Built.bLocalRefresh)
        {
            State.LodStatus.LastRefreshSource = Built.Stats.Source;
            if (!Built.Error.IsEmpty())
            {
                State.AttemptFlags |= Built.FallbackFlags;
                State.RetryAfter = Now + 0.5;
                UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap saved columns refresh deferred: %s"), *Built.Error);
            }
            else if (Built.bNeedsFullBuild)
            {
                State.AcknowledgeSavedColumns();
                State.bGeometryDirty = true; // A coverage change needs a new edge-distance texture.
            }
            else if (!State.PrepareRefresh(MoveTemp(Built), Camera, *this))
            {
                State.AttemptFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
                State.RetryAfter = Now + 0.5;
            }
        }
        else if (!bCancelled)
        {
            constexpr auto BudgetFlags = ELodFallbackFlags::MemoryBudgetExceeded | ELodFallbackFlags::TileCapExceeded;
            State.PlanningFlags |= Built.FallbackFlags & BudgetFlags;
            State.AttemptFlags = Built.FallbackFlags & ~BudgetFlags;
            State.LodStatus.StagingMemoryBytes = FMath::Max(State.LodStatus.StagingMemoryBytes, Built.Stats.StagingMemoryBytes);
            State.LodStatus.Source = Built.Stats.Source;
            if (Built.Settings.bPyramidCache && State.Source->SupportsPyramidCache())
            {
                const FSourceStats& S = Built.Stats.Source;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Voxel pyramid build: layout_hit=%d regions=%d cold_regions=%d patched_regions=%d cached_columns=%d parsed_columns=%d missing=%d skipped=%d deferred=%d mca_decompressions=%d read_bricks=%d baked_bricks=%d bytes_written=%lld header_ms=%.2f parse_ms=%.2f mip_ms=%.2f brick_read_ms=%.2f write_ms=%.2f mesh_ms=%.2f snapshot_read_ms=%.2f snapshot_write_ms=%.2f worker_ms=%.2f"),
                    int32(Built.bLayoutCacheHit), S.PyramidRegions, S.PyramidRegionsBuilt, S.PyramidRegionsPatched,
                    S.CachedChunks, S.ParsedChunks, S.MissingChunks, S.SkippedChunks, S.DeferredColumns, S.McaDecompressions,
                    S.PyramidBricksRead, S.PyramidBricksBaked, S.CacheBytes, S.HeaderMs, S.ParseMs, S.MipMs,
                    S.PyramidReadMs, S.PyramidWriteMs, Built.Stats.MeshingMs, Built.Stats.SnapshotReadMs,
                    Built.Stats.SnapshotWriteMs, Built.Stats.WorkerMs);
            }
            if (Built.Settings.bLimitLayoutMemory && Built.Stats.StagingMemoryBytes > 0)
            {
                const FStagingMemoryUsage& M = Built.Stats.StagingAtPeak;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap CPU staging: radius=%d density=%d max_voxel=%d candidates=%d mesh_tiles=%d peak=%lld working_peak=%lld result_peak=%lld result_final=%lld at_peak_candidate=%lld sampling_scratch=%lld materials=%lld occupancy=%lld coverage=%lld meshing_scratch=%lld quads=%lld seam=%lld result_metadata=%lld result_buffer=%lld"),
                    Built.Settings.Radius, Built.Settings.DensityPercent, Built.Settings.MaxVoxelSize, Built.Stats.TileCount,
                    Built.Stats.NonEmptyTiles, Built.Stats.StagingMemoryBytes, Built.Stats.PeakWorkingBytes, Built.Stats.PeakResultBytes,
                    Built.Stats.AllocatedMeshBytes, M.CandidateBytes, M.SamplingScratchBytes, M.TileMaterialBytes,
                    M.TileOccupancyBytes, M.CoverageBytes, M.MeshingScratchBytes, M.QuadBytes, M.SeamBytes,
                    M.ResultMetadataBytes, M.ResultBufferBytes);
            }
            if (EnumHasAnyFlags(Built.FallbackFlags, BudgetFlags) && !Built.Error.IsEmpty())
            {
                State.RetryAtLowerDetail(Built.Settings, *Built.Error);
            }
            else if (Built.Error.IsEmpty())
            {
                if (!State.NextBuild.SameGeometry(Built.Settings))
                {
                    UE_LOG(LogVoxelClipmap, Warning,
                        TEXT("Clipmap build settings adjusted: cap=%d requested_radius=%d effective_radius=%d density=%d max_voxel=%d."),
                        Built.Settings.CandidateTileLimit, State.DesiredBuild.Radius, Built.Settings.Radius,
                        Built.Settings.DensityPercent, Built.Settings.MaxVoxelSize);
                    State.NextBuild = Built.Settings;
                }
                const FBuildSettings Attempt = Built.Settings;
                if (!State.Prepare(MoveTemp(Built), Camera, *this))
                {
                    State.PlanningFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
                    const FString Issue = FString::Printf(TEXT("resident plus pending GPU buffers exceed %lld bytes"),
                        Attempt.MemoryBudgetBytes);
                    State.RetryAtLowerDetail(Attempt, *Issue);
                }
            }
            else
            {
                UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap build failed: %s"), *Built.Error);
                if (State.NextBuild.Policy == ELodExecutionPolicy::StrictCaptureMode) State.BlockBuild();
                else State.RetryAfter = Now + 1.0;
            }
        }
        State.RequestedMaterials = {};
    }
    if (State.bBuildBlocked) return;
    if (State.bLayoutPending && ChunkDistance(CameraChunk, State.RequestedCenter) >= State.PreparedBuild.Radius)
    {
        State.AbandonLayout();
    }
    if (State.bLayoutPending)
    {
        State.UploadTiles(*this);
        if (State.Cursor == State.Waiting.Num()
            && (!(State.bRestoreCached || State.bRefreshPending) || State.PackedArena->GetOutstandingStagingBytes() == 0))
        {
            State.Commit(*this);
        }
        return;
    }
    if (Now < State.RetryAfter)
    {
        return;
    }
    const bool bSameMaterials = State.ActiveDraw.Parents.Matches(*this);
    const bool bSavedColumns = State.NextBuild.bPyramidCache && State.Source->SupportsPyramidCache()
        && !State.PendingSavedColumns.IsEmpty();
    const bool bKeepLayout = !State.bGeometryDirty && State.Status.CommittedLayouts
        && ChunkDistance(CameraChunk, State.Status.CenterChunk) < RecenterChunks && bSameMaterials;
    if (bKeepLayout && !bSavedColumns)
    {
        return;
    }
    FClipmapMaterials Materials(*this);
    if (!Materials.IsUsable())
    {
        State.AttemptFlags |= ELodFallbackFlags::PlatformUnsupported;
        UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap requires opaque terrain, a masked terrain edge, and Single Layer Water "
            "surface materials with Static Mesh usage and fixed positions. Terrain=%s edge=%s water=%s."),
            *GetNameSafe(Materials.Terrain.Get()), *GetNameSafe(Materials.Edge.Get()), *GetNameSafe(Materials.Water.Get()));
        State.RetryAfter = Now + 1.0;
        return;
    }
    if (!State.Visibility)
    {
        State.Visibility = FSceneViewExtensions::NewExtension<FClipmapVisibility>(World);
    }
#if UE_WITH_PSO_PRECACHING
    if (!bSameMaterials || State.LodStatus.CommittedBuild.Backend != State.NextBuild.Backend)
    {
        FVertexFactoryType* Factory = State.NextBuild.Backend == EClipmapBackend::PackedArena
            ? &FClipmapQuadVertexFactory::StaticType : &FClipmapVertexFactory::StaticType;
        FPSOPrecacheParams Params;
        Params.bStaticLighting = false;
        Params.bAffectDynamicIndirectLighting = false;
        Params.bCastShadow = bCastLod0DynamicShadows;
        TerrainMaterial->PrecachePSOs(Factory, Params);
        Params.bCastShadow = false;
        for (UMaterialInterface* Material : {Materials.Edge.Get(), Materials.Water.Get()})
        {
            if (Material)
            {
                Material->PrecachePSOs(Factory, Params);
            }
        }
    }
#endif
    const bool bPartial = bSavedColumns && bKeepLayout && State.ActiveArena
        && State.LodStatus.CommittedBuild.SameGeometry(State.NextBuild);
    State.RequestedCenter = bPartial ? State.Status.CenterChunk : CameraChunk;
    State.RequestedMaterials = MoveTemp(Materials);
    State.Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    State.BuildingSavedColumns.Reset();
    TArray<FIntPoint> SavedColumns;
    if (bSavedColumns)
    {
        State.BuildingSavedColumns = State.PendingSavedColumns;
        State.BuildingSavedColumns.GenerateKeyArray(SavedColumns);
    }
    State.BuildFuture = IMinecraftVoxelClipmapModule::Get().BuildAsync(State.RequestedCenter, State.Source.ToSharedRef(),
        State.Cancellation, State.NextBuild, MoveTemp(SavedColumns), bPartial);
}
