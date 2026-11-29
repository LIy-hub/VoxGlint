#include "VoxelClipmapActor.h"

#include "Camera/PlayerCameraManager.h"
#include "ClipmapTileComponent.h"
#include "ClipmapVertexFactory.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "PSOPrecache.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderCommandFence.h"
#include "Rendering/Texture2DResource.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "SceneViewExtension.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/StrongObjectPtr.h"

using namespace MinecraftVoxelClipmap;

DEFINE_LOG_CATEGORY_STATIC(LogVoxelClipmap, Log, All);

namespace
{
constexpr int32 UploadLimit = 8;
constexpr int32 RetirementLimit = 12;
constexpr int32 RecenterChunks = 4;
constexpr float EdgeFadeStart = 0.78f;
constexpr int32 FarWaterChunks = 48;
constexpr int32 FarWaterHysteresisChunks = 2;
constexpr int32 WaterCameraHeightStepChunks = 4;
constexpr double ChunkCm = BlockCentimeters * ChunkEdge;

TAutoConsoleVariable<int32> CVarClipmapUploadKiB(TEXT("mcue.Clipmap.UploadKiBPerFrame"), 768,
    TEXT("Process-wide clipmap geometry upload budget in KiB per frame. One oversize tile can advance alone."));
TAutoConsoleVariable<int32> CVarFarWater3D(TEXT("mcue.Clipmap.FarWater3D"), 1,
    TEXT("Use altitude as well as horizontal distance to select depth-writing clipmap water."));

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

struct FTileVisibilityChange
{
    FTileRenderPtr Resources;
    FPrimitiveComponentId Id;
    bool bDrawn;
};

bool MatchesMaterial(UMaterialInterface* Material, EBlendMode Blend)
{
    return Material && Material->GetMaterial()->MaterialDomain == MD_Surface
        && Material->GetBlendMode() == Blend && !Material->IsUsingWorldPositionOffset_Concurrent(SP_PCD3D_SM6)
        && Material->CheckMaterialUsage_Concurrent(MATUSAGE_StaticMesh);
}

struct FClipmapMaterials
{
    FClipmapMaterials() = default;
    explicit FClipmapMaterials(const AVoxelClipmapActor& Owner)
        : Terrain(Owner.TerrainMaterial.Get()), Edge(GetEdgeMaterial(Owner)), Water(Owner.WaterMaterial.Get()),
          FarWater(GetFarWaterMaterial(Owner)), bShadows(Owner.bCastLod0DynamicShadows)
    {
    }

    bool Matches(const AVoxelClipmapActor& Owner) const
    {
        return Terrain.Get() == Owner.TerrainMaterial && Edge.Get() == GetEdgeMaterial(Owner)
            && Water.Get() == Owner.WaterMaterial && FarWater.Get() == GetFarWaterMaterial(Owner)
            && bShadows == Owner.bCastLod0DynamicShadows;
    }

    bool IsUsable() const
    {
        return MatchesMaterial(Terrain.Get(), BLEND_Opaque) && (!Edge || MatchesMaterial(Edge.Get(), BLEND_Masked))
            && (!Water || (MatchesMaterial(Water.Get(), BLEND_Translucent) && Water->GetShadingModels().HasOnlyShadingModel(MSM_Unlit)))
            && (!FarWater || (MatchesMaterial(FarWater.Get(), BLEND_Masked) && FarWater->GetShadingModels().HasOnlyShadingModel(MSM_Unlit)));
    }

    TStrongObjectPtr<UMaterialInterface> Terrain;
    TStrongObjectPtr<UMaterialInterface> Edge;
    TStrongObjectPtr<UMaterialInterface> Water;
    TStrongObjectPtr<UMaterialInterface> FarWater;
    bool bShadows = false;

private:
    static UMaterialInterface* GetEdgeMaterial(const AVoxelClipmapActor& Owner)
    {
        const AVoxelClipmapActor* Defaults = GetDefault<AVoxelClipmapActor>();
        // Preserve custom opaque terrain overrides unless they also supply a matching masked graph.
        return Owner.TerrainMaterial == Defaults->TerrainMaterial || Owner.TerrainEdgeMaterial != Defaults->TerrainEdgeMaterial
            ? Owner.TerrainEdgeMaterial.Get() : nullptr;
    }

    static UMaterialInterface* GetFarWaterMaterial(const AVoxelClipmapActor& Owner)
    {
        const AVoxelClipmapActor* Defaults = GetDefault<AVoxelClipmapActor>();
        return Owner.WaterMaterial == Defaults->WaterMaterial || Owner.FarWaterMaterial != Defaults->FarWaterMaterial
            ? Owner.FarWaterMaterial.Get() : nullptr;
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
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<4>> MaskedMaterials() const
    {
        return {Edge.Get(), CoarseEdge.Get(), Water.Get(), FarWater.Get()};
    }

    FClipmapMaterials Parents;
    TStrongObjectPtr<UMaterialInstanceDynamic> Terrain, CoarseTerrain, Edge, CoarseEdge, Water, FarWater;
    TStrongObjectPtr<UTexture2D> SaveDistance;
    FIntPoint Center = FIntPoint::ZeroValue;
    int32 Radius = RadiusChunks;
    int32 OuterLod = LevelCount - 1;
    float SaveEdgeStart = -1.0f;
    bool bOpaqueInterior = false;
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
    void Reset()
    {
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
        Retiring.Reset();
        Waiting.Reset();
        Reused.Reset();
        Visibility.Reset();
        ActiveDraw = {};
        PreparedDraw = {};
        MaskTexture.Reset();
        LoadedChunks.Reset();
        LoadedChunkBounds = FIntRect(0, 0, 0, 0);
        bMaskDirty = true;
        SourceStats = {};
        PreparedSourceStats = {};
        Cursor = 0;
        bLayoutPending = false;
        bGeometryDirty = true;
        bMemoryBlocked = false;
        NextBuild = DesiredBuild;
        RetryAfter = 0.0;
        Status = {};
        FullyMaskedTileCount = 0;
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
        Reused.Reset();
        Waiting.Reset();
        PreparedDraw = {};
        Cursor = 0;
        bLayoutPending = false;
    }

    void RetryAtLowerDetail(const FBuildSettings& Attempt, const TCHAR* Issue)
    {
        NextBuild = Attempt;
        if (NextBuild.ReduceDetail())
        {
            UE_LOG(LogVoxelClipmap, Warning,
                TEXT("Clipmap memory limit: %s requested_radius=%d effective_radius=%d density=%d max_voxel=%d (retry)."),
                Issue, DesiredBuild.Radius, NextBuild.Radius, NextBuild.DensityPercent, NextBuild.MaxVoxelSize);
        }
        else
        {
            bMemoryBlocked = true;
            MemoryBlockedCenter = RequestedCenter;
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

    void ApplyLayoutParameters(const FClipmapDrawLayout& Draw)
    {
        const FVector2D WorldCenter(Draw.Center.Y * ChunkCm, -Draw.Center.X * ChunkCm);
        const FVector2f High(WorldCenter);
        const FVector2f Low(WorldCenter - FVector2D(High));
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (Material)
            {
                Material->SetVectorParameterValue(TEXT("ClipmapCenterHigh"),
                    FLinearColor(High.X, High.Y, 0.0f, float(Draw.Radius * ChunkCm * EdgeFadeStart)));
                Material->SetVectorParameterValue(TEXT("ClipmapCenterLow"),
                    FLinearColor(Low.X, Low.Y, 0.0f, float(Draw.Radius * ChunkCm)));
                Material->SetScalarParameterValue(TEXT("ClipmapSaveEdgeStart"), Draw.SaveEdgeStart);
                if (Draw.SaveDistance)
                {
                    Material->SetTextureParameterValue(TEXT("ClipmapSaveDistance"), Draw.SaveDistance.Get());
                }
            }
        }
        bMaskDirty = true;
        UploadChunkMask(Draw);
    }

    bool UploadChunkMask(const FClipmapDrawLayout& Draw)
    {
        if (!bUseLoadedChunks || !bMaskDirty || (!Draw.Edge && !Draw.Water && !Draw.FarWater)) { return false; }
        const int32 Edge = Draw.Radius * 2;
        struct FMaskUpload
        {
            FUpdateTextureRegion2D Region;
            TArray<uint8> Pixels;
        };
        auto* Upload = new FMaskUpload;
        Upload->Region = FUpdateTextureRegion2D(0, 0, 0, 0, Edge, Edge);
        Upload->Pixels.SetNumZeroed(Edge * Edge);
        int32 Count = 0;
        FIntPoint BoundsMin(MAX_int32), BoundsMax(MIN_int32);
        for (FIntPoint Chunk : LoadedChunks)
        {
            const FIntPoint Relative = Chunk - Draw.Center;
            const FIntPoint Local = Relative + FIntPoint(Draw.Radius);
            if (uint32(Local.X) >= uint32(Edge) || uint32(Local.Y) >= uint32(Edge)) { continue; }
            Upload->Pixels[Local.X + Local.Y * Edge] = 255;
            BoundsMin.X = FMath::Min(BoundsMin.X, Relative.X);
            BoundsMin.Y = FMath::Min(BoundsMin.Y, Relative.Y);
            BoundsMax.X = FMath::Max(BoundsMax.X, Relative.X + 1);
            BoundsMax.Y = FMath::Max(BoundsMax.Y, Relative.Y + 1);
            ++Count;
        }
        if (!MaskTexture || MaskTexture->GetSizeX() != Edge)
        {
            MaskTexture.Reset(UTexture2D::CreateTransient(Edge, Edge, PF_G8));
            if (!MaskTexture) { delete Upload; return false; }
            MaskTexture->SRGB = false;
            MaskTexture->NeverStream = true;
            MaskTexture->Filter = TF_Nearest;
            MaskTexture->UpdateResource();
        }
        MaskTexture->UpdateTextureRegions(0, 1, &Upload->Region, Edge, 1, Upload->Pixels.GetData(),
            [Upload](uint8*, const FUpdateTextureRegion2D*) { delete Upload; });
        const FLinearColor Bounds = Count ? FLinearColor(BoundsMin.X, BoundsMin.Y, BoundsMax.X, BoundsMax.Y)
            : FLinearColor(0, 0, 0, 0);
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (Material)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapLoadedChunks"), MaskTexture.Get());
                Material->SetVectorParameterValue(TEXT("ClipmapLoadedBounds"), Bounds);
                Material->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
            }
        }
        Status.MaskedChunks = Count;
        bMaskDirty = false;
        return true;
    }

    void HideFullyMaskedTiles()
    {
        if (!bUseLoadedChunks || !Visibility) { return; }
        TSet<FPrimitiveComponentId> Hidden;
        for (const auto& Pair : Active)
        {
            const FIntRect Bounds = TileChunkBounds(Pair.Key);
            const int32 Width = Bounds.Width();
            if (Width * Width > LoadedChunks.Num()) { continue; }
            bool bCovered = true;
            for (int32 Z = 0; Z < Width && bCovered; ++Z)
            {
                for (int32 X = 0; X < Width && bCovered; ++X)
                {
                    bCovered = LoadedChunks.Contains(Bounds.Min + FIntPoint(X, Z));
                }
            }
            if (bCovered) { Hidden.Add(Pair.Value.Component->GetPrimitiveSceneId()); }
        }
        FullyMaskedTileCount = Hidden.Num();
        ENQUEUE_RENDER_COMMAND(ClipmapHideCoveredTiles)(
            [Extension = Visibility.ToSharedRef(), Hidden = MoveTemp(Hidden)](FRHICommandListImmediate&) mutable
            {
                Extension->FullyMasked = MoveTemp(Hidden);
            });
    }

    UMaterialInterface& TerrainFor(const FTileKey& Key, const FClipmapDrawLayout& Draw) const
    {
        UMaterialInterface* Edge = Key.Lod >= 2 && Draw.CoarseEdge ? Draw.CoarseEdge.Get() : Draw.Edge.Get();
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
        UMaterialInterface* Terrain = Key.Lod >= 2 && Draw.CoarseTerrain ? Draw.CoarseTerrain.Get() : Draw.Terrain.Get();
        return *(Terrain ? Terrain : Draw.Parents.Terrain.Get());
    }

    UMaterialInterface& WaterFor(const FTileKey& Key, const FClipmapDrawLayout& Draw, bool bWasFar = false) const
    {
        if (Draw.FarWater)
        {
            const FIntRect Bounds = TileChunkBounds(Key);
            const int32 X = FMath::Max(Bounds.Min.X - Draw.Center.X, Draw.Center.X - Bounds.Max.X);
            const int32 Z = FMath::Max(Bounds.Min.Y - Draw.Center.Y, Draw.Center.Y - Bounds.Max.Y);
            const int32 Horizontal = FMath::Max3(0, X, Z);
            int32 Vertical = 0;
            if (bFarWater3D)
            {
                // Measure from the entire tile and camera-height interval, so a near water face stays translucent.
                const int32 MinHeight = MinBlockY / ChunkEdge + Key.Coordinate.Y * Bounds.Width();
                const int32 MaxHeight = FMath::Min(MinHeight + Bounds.Width(), MaxBlockY / ChunkEdge);
                Vertical = FMath::Max3(0, MinHeight - (WaterCameraHeight + WaterCameraHeightStepChunks),
                    WaterCameraHeight - MaxHeight);
            }
            const int32 Distance = bWasFar && Vertical > 0 ? FarWaterChunks - FarWaterHysteresisChunks : FarWaterChunks;
            if (FMath::Square(Horizontal) + FMath::Square(Vertical) >= FMath::Square(Distance))
            {
                return *Draw.FarWater;
            }
        }
        return *(Draw.Water ? static_cast<UMaterialInterface*>(Draw.Water.Get()) : Draw.Parents.Terrain.Get());
    }

    bool UpdateWaterCameraHeight(double HeightCm)
    {
        const int32 Height = FMath::FloorToInt32(FMath::Clamp(HeightCm / ChunkCm, -1024.0, 1024.0)
            / WaterCameraHeightStepChunks) * WaterCameraHeightStepChunks;
        const bool bUseAltitude = CVarFarWater3D.GetValueOnGameThread() != 0;
        const bool bChanged = bUseAltitude != bFarWater3D || (bUseAltitude && Height != WaterCameraHeight);
        bFarWater3D = bUseAltitude;
        WaterCameraHeight = Height;
        return bChanged;
    }

    void RefreshActiveMaterials(bool bLogWaterRoute = false)
    {
        int32 FarWaterTiles = 0;
        int32 UpdatedTiles = 0;
        for (const auto& Pair : Active)
        {
            UClipmapTileComponent& Tile = *Pair.Value.Component;
            const bool bWasFar = ActiveDraw.FarWater && Tile.UsesWaterMaterial(*ActiveDraw.FarWater);
            UpdatedTiles += Tile.SetTileMaterials(TerrainFor(Pair.Key, ActiveDraw), WaterFor(Pair.Key, ActiveDraw, bWasFar));
            FarWaterTiles += bLogWaterRoute && ActiveDraw.FarWater && Tile.UsesWaterMaterial(*ActiveDraw.FarWater);
        }
        if (bLogWaterRoute && UpdatedTiles)
        {
            UE_LOG(LogVoxelClipmap, Log, TEXT("Clipmap water route: altitude=%d chunks, 3D=%d, %d far water tiles, %d material updates"),
                WaterCameraHeight, int32(bFarWater3D), FarWaterTiles, UpdatedTiles);
        }
    }

    bool Prepare(FBuildResult&& Built, const FVector& Camera, AVoxelClipmapActor& Owner)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PrepareLayout);
        PreparedBuild = Built.Settings;
        PreparedDraw = ActiveDraw;
        PreparedDraw.Center = RequestedCenter;
        PreparedDraw.Radius = PreparedBuild.Radius;
        PreparedDraw.OuterLod = Built.OuterLod;
        const bool bOverworld = Source->UsesOverworldPresentation();
        const AVoxelClipmapActor* Defaults = GetDefault<AVoxelClipmapActor>();
        PreparedDraw.bOpaqueInterior = bOverworld && RequestedMaterials.Terrain.Get() == Defaults->TerrainMaterial
            && RequestedMaterials.Edge.Get() == Defaults->TerrainEdgeMaterial;
        if (bOverworld && RequestedMaterials.Terrain.Get() != ActiveDraw.Parents.Terrain.Get())
        {
            PreparedDraw.Terrain.Reset(CreateClipmapMaterial(RequestedMaterials.Terrain.Get(), Owner, true));
            PreparedDraw.CoarseTerrain.Reset(CreateClipmapMaterial(RequestedMaterials.Terrain.Get(), Owner, true, false));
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
        if (bOverworld && RequestedMaterials.FarWater.Get() != ActiveDraw.Parents.FarWater.Get())
        {
            PreparedDraw.FarWater.Reset(CreateClipmapMaterial(RequestedMaterials.FarWater.Get(), Owner, true));
        }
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
        Waiting.Reserve(Built.Stats.NonEmptyTiles);
        int32 FarWaterTiles = 0;
        int64 WaitingBytes = 0;
        for (FTileMesh& Mesh : Built.Tiles)
        {
            if (!Mesh.LocalBounds.IsValid)
            {
                continue;
            }
            UMaterialInterface& TileWater = WaterFor(Mesh.Key, PreparedDraw);
            FarWaterTiles += &TileWater == PreparedDraw.FarWater.Get() && !Mesh.Water.Indices.IsEmpty();
            const FResidentTile* Old = Active.Find(Mesh.Key);
            if (Old && Old->Hash == Mesh.MeshHash
                && bool(Old->Component->bCastDynamicShadow) == (PreparedDraw.Parents.bShadows && Mesh.Key.Lod == 0))
            {
                Reused.Add(Mesh.Key);
            }
            else
            {
                WaitingBytes += Mesh.Solid.GetUploadBytes() + Mesh.Water.GetUploadBytes();
                Waiting.Add(MoveTemp(Mesh));
            }
        }
        if (PreparedBuild.bLimitLayoutMemory)
        {
            const int64 ResidentBytes = Owner.GetGeometryStatus().ResidentBufferBytes;
            if (ResidentBytes + WaitingBytes > LayoutBufferLimitBytes)
            {
                UE_LOG(LogVoxelClipmap, Log, TEXT("Clipmap buffer budget: resident=%lld pending=%lld limit=%lld."),
                    ResidentBytes, WaitingBytes, LayoutBufferLimitBytes);
                AbandonLayout();
                return false;
            }
        }
        if (Status.CommittedLayouts == 0)
        {
            ApplyLayoutParameters(PreparedDraw);
        }
        const FVector CameraBlocks(-Camera.Y, Camera.Z, Camera.X);
        const FVector Eye = CameraBlocks / BlockCentimeters;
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
        bLayoutPending = true;
        UE_LOG(LogVoxelClipmap, Log, TEXT("Built (%d,%d) in %.1f ms: %d uploads, %d reused, %lld packed bytes, %d far water tiles, save edge starts after %.1f chunks"),
            RequestedCenter.X, RequestedCenter.Y, Built.Stats.WorkerMs, Waiting.Num(), Reused.Num(), Built.Stats.BufferBytes,
            FarWaterTiles, PreparedDraw.SaveEdgeStart >= 0.0f ? PreparedDraw.SaveEdgeStart / ChunkCm : -1.0);
        return true;
    }

    void UploadTiles(AVoxelClipmapActor& Owner)
    {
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
            Tile->Initialize(Mesh, Upload.Resources, TerrainFor(Mesh.Key, PreparedDraw), WaterFor(Mesh.Key, PreparedDraw),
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
        GUploadBudget.Fence.BeginFence();
        Status.UploadedThisFrame += Components.Num();
        UploadedBytesThisFrame += BatchBytes;
        Status.PeakUploadsPerFrame = FMath::Max(Status.PeakUploadsPerFrame, Status.UploadedThisFrame);
        Status.PeakUploadBytesPerFrame = FMath::Max(Status.PeakUploadBytesPerFrame, UploadedBytesThisFrame);
        CSV_CUSTOM_STAT_GLOBAL(ClipmapUploadedTiles, Components.Num(), ECsvCustomStatOp::Accumulate);
        CSV_CUSTOM_STAT_GLOBAL(ClipmapUploadedKiB, double(BatchBytes) / 1024.0, ECsvCustomStatOp::Accumulate);
    }

    void Commit()
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CommitLayout);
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
        Status.ReusedTiles = Reused.Num();
        Reused.Reset();
        Waiting.Reset();
        bLayoutPending = false;
        bGeometryDirty = false;
        Status.CenterChunk = RequestedCenter;
        SourceStats = PreparedSourceStats;
        ++Status.CommittedLayouts;
        UE_LOG(LogVoxelClipmap, Display, TEXT("Committed layout %d center=(%d,%d) visible=%d reused=%d retired=%d peak_uploads/frame=%d ")
            TEXT("radius=%d density=%d outer_voxel=%d requested_radius=%d"),
            Status.CommittedLayouts, Status.CenterChunk.X, Status.CenterChunk.Y, Active.Num(), Status.ReusedTiles,
            RetiredNow, Status.PeakUploadsPerFrame, PreparedBuild.Radius, PreparedBuild.DensityPercent, 1 << ActiveDraw.OuterLod,
            DesiredBuild.Radius);
        CSV_CUSTOM_STAT_GLOBAL(ClipmapLayoutCommit, 1, ECsvCustomStatOp::Accumulate);
    }

    TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> Source;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation;
    TSharedPtr<FClipmapVisibility, ESPMode::ThreadSafe> Visibility;
    TFuture<FBuildResult> BuildFuture;
    FClipmapMaterials RequestedMaterials;
    FClipmapDrawLayout ActiveDraw, PreparedDraw;
    TStrongObjectPtr<UTexture2D> MaskTexture;
    TSet<FIntPoint> LoadedChunks;
    FIntRect LoadedChunkBounds{0, 0, 0, 0};
    FSourceStats SourceStats, PreparedSourceStats;
    TMap<FTileKey, FResidentTile> Active;
    TMap<FTileKey, FResidentTile> Staged;
    TSet<FTileKey> Reused;
    TArray<FTileMesh> Waiting;
    TArray<UClipmapTileComponent*> Retiring;
    FStreamingStatus Status;
    FIntPoint RequestedCenter = FIntPoint::ZeroValue;
    FIntPoint MemoryBlockedCenter = FIntPoint::ZeroValue;
    FBuildSettings DesiredBuild, NextBuild, PreparedBuild;
    uint64 UploadFrame = MAX_uint64;
    int64 UploadedBytesThisFrame = 0;
    int32 Cursor = 0;
    int32 UploadKiBPerFrame = 768;
    int32 FullyMaskedTileCount = 0;
    int32 WaterCameraHeight = 0;
    double RetryAfter = 0.0;
    bool bLayoutPending = false;
    bool bGeometryDirty = true;
    bool bMemoryBlocked = false;
    bool bUseLoadedChunks = false;
    bool bMaskDirty = false;
    bool bFarWater3D = true;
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
    static ConstructorHelpers::FObjectFinderOptional<UMaterialInterface> FarWater(
        TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapWaterFar.M_ClipmapWaterFar"));
    TerrainMaterial = Terrain.Get();
    TerrainEdgeMaterial = Edge.Get();
    WaterMaterial = Water.Get();
    FarWaterMaterial = FarWater.Get();
}

AVoxelClipmapActor::~AVoxelClipmapActor() = default;

void AVoxelClipmapActor::SetVoxelSource(TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> InSource)
{
    check(IsInGameThread());
    Stream->Reset();
    Stream->Source = MoveTemp(InSource);
}

void AVoxelClipmapActor::EnableLoadedChunkMask()
{
    check(IsInGameThread() && !Stream->Source);
    Stream->bUseLoadedChunks = true;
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
    const bool bNewLayout = !State.DesiredBuild.SameGeometry(Settings.Build);
    const bool bNewParseBudget = State.DesiredBuild.ParseWorkers != Settings.Build.ParseWorkers;
    State.DesiredBuild = Settings.Build;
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
        State.bMemoryBlocked = false;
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

void AVoxelClipmapActor::SetLoadedChunks(const TSet<FIntPoint>& Chunks)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    State.LoadedChunks = Chunks;
    State.LoadedChunkBounds = FIntRect(0, 0, 0, 0);
    if (!Chunks.IsEmpty())
    {
        FIntPoint Min(MAX_int32), Max(MIN_int32);
        for (FIntPoint Chunk : Chunks)
        {
            Min.X = FMath::Min(Min.X, Chunk.X);
            Min.Y = FMath::Min(Min.Y, Chunk.Y);
            Max.X = FMath::Max(Max.X, Chunk.X);
            Max.Y = FMath::Max(Max.Y, Chunk.Y);
        }
        // Include neighboring planes so rounding at a chunk or tile boundary cannot expose an unmasked face.
        State.LoadedChunkBounds = FIntRect(Min - FIntPoint(1), Max + FIntPoint(2));
    }
    State.bMaskDirty = true;
}

int32 AVoxelClipmapActor::GetFullyMaskedTileCount() const
{
    check(IsInGameThread());
    return Stream->FullyMaskedTileCount;
}

FStreamingStatus AVoxelClipmapActor::GetStreamingStatus() const
{
    check(IsInGameThread());
    FStreamingStatus Status = Stream->Status;
    Status.VisibleTiles = Stream->Active.Num()
        + (Status.CommittedLayouts == 0 && !Stream->bUseLoadedChunks ? Stream->Staged.Num() : 0);
    Status.StagedTiles = Stream->Staged.Num();
    Status.PendingUploads = Stream->bLayoutPending ? Stream->Waiting.Num() - Stream->Cursor : 0;
    Status.RetiringTiles = Stream->Retiring.Num();
    Status.bBuilding = Stream->BuildFuture.IsValid();
    return Status;
}

FGeometryStatus AVoxelClipmapActor::GetGeometryStatus() const
{
    check(IsInGameThread());
    FGeometryStatus Geometry;
    Geometry.Source = Stream->SourceStats;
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
    SetVoxelSource(nullptr);
    Super::EndPlay(EndPlayReason);
}

void AVoxelClipmapActor::Tick(float DeltaSeconds)
{
    Super::Tick(DeltaSeconds);
    UWorld* World = GetWorld();
    if (!Stream->Source || !World->Scene || World->Scene->GetShaderPlatform() != SP_PCD3D_SM6)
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
    const FClipmapDrawLayout& CurrentDraw = State.Status.CommittedLayouts ? State.ActiveDraw : State.PreparedDraw;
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
    const bool bWaterHeightChanged = State.UpdateWaterCameraHeight(Camera.Z);
    if (bMaskUpdated || bWaterHeightChanged)
    {
        State.RefreshActiveMaterials(bWaterHeightChanged);
    }
    const double Now = FPlatformTime::Seconds();
    if (State.bMemoryBlocked)
    {
        if (ChunkDistance(CameraChunk, State.MemoryBlockedCenter) < RecenterChunks) return;
        State.bMemoryBlocked = false;
        State.NextBuild = State.DesiredBuild;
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
        FBuildResult Built = State.BuildFuture.Consume();
        const bool bCancelled = State.Cancellation->Load();
        State.Cancellation.Reset();
        if (!bCancelled)
        {
            if (Built.bMemoryBudgetExceeded)
            {
                State.RetryAtLowerDetail(Built.Settings, *Built.Error);
            }
            else if (Built.Error.IsEmpty())
            {
                if (!State.NextBuild.SameGeometry(Built.Settings))
                {
                    UE_LOG(LogVoxelClipmap, Warning,
                        TEXT("Clipmap memory limit: candidate tiles exceed %d requested_radius=%d effective_radius=%d density=%d max_voxel=%d."),
                        LayoutCandidateTileLimit, State.DesiredBuild.Radius, Built.Settings.Radius,
                        Built.Settings.DensityPercent, Built.Settings.MaxVoxelSize);
                    State.NextBuild = Built.Settings;
                }
                const FBuildSettings Attempt = Built.Settings;
                if (!State.Prepare(MoveTemp(Built), Camera, *this))
                {
                    const FString Issue = FString::Printf(TEXT("resident plus pending GPU buffers exceed %d MiB"),
                        LayoutBufferLimitMiB);
                    State.RetryAtLowerDetail(Attempt, *Issue);
                }
            }
            else
            {
                UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap build failed: %s"), *Built.Error);
                State.RetryAfter = Now + 1.0;
            }
        }
        State.RequestedMaterials = {};
    }
    if (State.bMemoryBlocked) return;
    if (State.bLayoutPending && ChunkDistance(CameraChunk, State.RequestedCenter) >= State.PreparedBuild.Radius)
    {
        State.AbandonLayout();
    }
    if (State.bLayoutPending)
    {
        State.UploadTiles(*this);
        if (State.Cursor == State.Waiting.Num())
        {
            State.Commit();
        }
        return;
    }
    if (Now < State.RetryAfter)
    {
        return;
    }
    const bool bSameMaterials = State.ActiveDraw.Parents.Matches(*this);
    if (!State.bGeometryDirty && State.Status.CommittedLayouts
        && ChunkDistance(CameraChunk, State.Status.CenterChunk) < RecenterChunks && bSameMaterials)
    {
        return;
    }
    FClipmapMaterials Materials(*this);
    if (!Materials.IsUsable())
    {
        UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap requires opaque terrain, a masked terrain edge, and unlit translucent near water or masked far water "
            "surface materials with Static Mesh usage and fixed positions. Terrain=%s edge=%s water=%s far_water=%s."),
            *GetNameSafe(Materials.Terrain.Get()), *GetNameSafe(Materials.Edge.Get()), *GetNameSafe(Materials.Water.Get()),
            *GetNameSafe(Materials.FarWater.Get()));
        State.RetryAfter = Now + 1.0;
        return;
    }
    if (!State.Visibility)
    {
        State.Visibility = FSceneViewExtensions::NewExtension<FClipmapVisibility>(World);
    }
#if UE_WITH_PSO_PRECACHING
    if (!bSameMaterials)
    {
        FPSOPrecacheParams Params;
        Params.bStaticLighting = false;
        Params.bAffectDynamicIndirectLighting = false;
        Params.bCastShadow = bCastLod0DynamicShadows;
        TerrainMaterial->PrecachePSOs(&FClipmapVertexFactory::StaticType, Params);
        Params.bCastShadow = false;
        for (UMaterialInterface* Material : {Materials.Edge.Get(), Materials.Water.Get(), Materials.FarWater.Get()})
        {
            if (Material)
            {
                Material->PrecachePSOs(&FClipmapVertexFactory::StaticType, Params);
            }
        }
    }
#endif
    State.RequestedCenter = CameraChunk;
    State.RequestedMaterials = MoveTemp(Materials);
    State.Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    State.BuildFuture = IMinecraftVoxelClipmapModule::Get().BuildAsync(CameraChunk, State.Source.ToSharedRef(),
        State.Cancellation, State.NextBuild);
}
