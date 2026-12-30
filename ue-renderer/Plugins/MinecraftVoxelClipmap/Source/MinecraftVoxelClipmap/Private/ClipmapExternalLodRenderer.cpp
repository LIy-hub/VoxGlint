#include "ClipmapExternalLodRenderer.h"
#include "Async/Async.h"
#include "ClipmapPackedData.h"
#include "ClipmapExternalLodData.h"
#include "ClipmapStreamScheduler.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "Engine/World.h"
#include "MaterialShared.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ShaderCore.h"

DEFINE_LOG_CATEGORY_STATIC(LogExternalClipmap, Log, All);

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 NativeArenaBrickLimit = 65'536;

const FSoftObjectPath VoxyMaskedMaterial(TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapVoxyMasked.M_ClipmapVoxyMasked"));
const FSoftObjectPath VoxyTranslucentMaterial(TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapVoxyTranslucent.M_ClipmapVoxyTranslucent"));

FClipmapRingRoute NativeMaterialRoute(const FExternalLodConfig& Config, bool bMasked)
{
    return {0, 1, bMasked, Config.bVoxyModels ? 2 : INDEX_NONE, Config.bVoxyModels ? 3 : INDEX_NONE};
}

FIntRect ChunkBounds(const FBox& WorldBounds)
{
    constexpr double ChunkCm = 1600.0;
    const auto Lower = [](double Value) { return FMath::FloorToInt32(Value / ChunkCm); };
    const auto Upper = [](double Value) { return FMath::CeilToInt32(Value / ChunkCm); };
    FIntRect Result(Lower(-WorldBounds.Max.Y), Lower(WorldBounds.Min.X), Upper(-WorldBounds.Min.Y), Upper(WorldBounds.Max.X));
    Result.Max.X = FMath::Max(Result.Min.X + 1, Result.Max.X);
    Result.Max.Y = FMath::Max(Result.Min.Y + 1, Result.Max.Y);
    return Result;
}

bool FullyMasked(const FBox& Bounds, const TMap<FIntPoint, uint32>& Loaded, int32 MinY, double Margin = 0.25)
{
    if (Loaded.IsEmpty() || !Bounds.IsValid) return false;
    const FBox Owned = Bounds.ExpandBy(Margin);
    const FIntRect Chunks = ChunkBounds(Owned);
    if (int64(Chunks.Width()) * Chunks.Height() > Loaded.Num()) return false;
    const int32 First = FMath::Max(0, FMath::FloorToInt32((Owned.Min.Z * 0.01 - MinY) / 16.0));
    const int32 Last = FMath::Max(First, FMath::CeilToInt32((Owned.Max.Z * 0.01 - MinY) / 16.0) - 1);
    if (Last >= 32) return false;
    const uint32 Need = uint32(((uint64(1) << (Last - First + 1)) - 1) << First);
    for (int32 Z = Chunks.Min.Y; Z < Chunks.Max.Y; ++Z)
        for (int32 X = Chunks.Min.X; X < Chunks.Max.X; ++X)
            if ((Loaded.FindRef(FIntPoint(X, Z)) & Need) != Need) return false;
    return true;
}

bool HasUnmaskedFaceBox(FVector Min, FVector Max, EFace Face, const FIntRect& DrawChunks,
    const TMap<FIntPoint, uint32>& Loaded, int32 MinY)
{
    for (int32 Axis : {0, 2})
    {
        const int32 Tangent = Axis / 2;
        const double Lower = DrawChunks.Min[Tangent] * ChunkEdge;
        const double Upper = DrawChunks.Max[Tangent] * ChunkEdge;
        if (Max[Axis] <= Lower || Min[Axis] >= Upper) return false;
        Min[Axis] = FMath::Max(Min[Axis], Lower);
        Max[Axis] = FMath::Min(Max[Axis], Upper);
    }
    const int32 NormalAxis = int32(Face) / 2;
    const double Inward = (int32(Face) & 1) ? 0.0025 : -0.0025;
    Min[NormalAxis] += Inward;
    Max[NormalAxis] += Inward;
    Min.Y -= MinY;
    Max.Y -= MinY;
    FIntVector First, Last;
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        First[Axis] = FMath::FloorToInt32(Min[Axis] / ChunkEdge);
        Last[Axis] = Min[Axis] == Max[Axis] ? First[Axis] : FMath::CeilToInt32(Max[Axis] / ChunkEdge) - 1;
    }
    First.Y = FMath::Clamp(First.Y, 0, 31);
    Last.Y = FMath::Clamp(Last.Y, 0, 31);
    const uint32 Mask = uint32(((uint64(1) << (Last.Y - First.Y + 1)) - 1) << First.Y);
    for (int32 Z = First.Z; Z <= Last.Z; ++Z)
        for (int32 X = First.X; X <= Last.X; ++X)
            if ((Loaded.FindRef(FIntPoint(X, Z)) & Mask) != Mask) return true;
    return false;
}

bool HasDrawableNativeQuad(const FPackedClipmapQuad* Data, FVector Origin, const FIntRect& DrawChunks,
    const TMap<FIntPoint, uint32>& LoadedSections, int32 MinY)
{
    const EFace Face = EFace(Data[3].Word1 & 7u);
    if (Data[3].Word0 & ExternalLodQuadVoxyModel)
    {
        FVector Min, Max;
        DecodeExternalLodVoxyBounds(Data, Min, Max);
        return HasUnmaskedFaceBox(Origin + Min, Origin + Max, Face, DrawChunks, LoadedSections, MinY);
    }
    const double LowX = int32(Data[0].Word0), LowZ = int32(Data[0].Word1);
    const double HighX = int32(Data[1].Word0), HighZ = int32(Data[1].Word1);
    if (!(Data[3].Word0 & ExternalLodQuadWaterHeights))
    {
        const FVector Min = Origin + FVector(LowX, int32(Data[2].Word0) / double(ExternalLodWaterUnits), LowZ);
        const FVector Max = Origin + FVector(HighX, int32(Data[2].Word1) / double(ExternalLodWaterUnits), HighZ);
        return HasUnmaskedFaceBox(Min, Max, Face, DrawChunks, LoadedSections, MinY);
    }

    // Test actual interior points of the two VF triangles. A water
    // slope's enclosing box can cover an empty section beside the face.
    const int32 Axis = int32(Face) / 2;
    const uint32 A = Data[2].Word0, B = Data[2].Word1;
    const uint32 Height[] = {A & 8191u, (A >> 13u) & 8191u, B & 8191u, (B >> 13u) & 8191u};
    const uint32 BaseY = (A >> 26u) | ((B >> 26u) << 6u);
    FVector Corners[4];
    for (uint32 Slot = 0; Slot < 4; ++Slot)
    {
        const uint32 Corner = GetPackedClipmapCorner(3, Face, Slot);
        const bool bHighU = Corner == 1 || Corner == 2, bHighV = Corner >= 2;
        const uint32 WaterCorner = Axis == 2 ? uint32(bHighU) + 2 * uint32(bHighV) : uint32(bHighV) + 2 * uint32(bHighU);
        FVector Point(LowX, BaseY + Height[WaterCorner] / double(ExternalLodWaterUnits), LowZ);
        if ((Axis == 1 && bHighV) || (Axis == 2 && bHighU)) Point.X = HighX;
        if ((Axis == 0 && bHighV) || (Axis == 1 && bHighU)) Point.Z = HighZ;
        Corners[Slot] = Origin + Point;
    }
    for (int32 Triangle = 0; Triangle < 6; Triangle += 3)
    {
        const FVector& P = Corners[ClipmapQuadIndices[Triangle]];
        const FVector& Q = Corners[ClipmapQuadIndices[Triangle + 1]];
        const FVector& R = Corners[ClipmapQuadIndices[Triangle + 2]];
        if (FVector::CrossProduct(Q - P, R - P).IsNearlyZero()) continue;
        const FVector Interior = (P + Q + R) / 3.0;
        if (HasUnmaskedFaceBox(Interior, Interior, Face, DrawChunks, LoadedSections, MinY)) return true;
    }
    return false;
}
}

bool HasExternalLodDrawableFace(const FExternalLodMesh& Mesh, const FIntRect& DrawChunks,
    const TMap<FIntPoint, uint32>& LoadedSections, int32 MinY)
{
    if (Mesh.Pieces.IsEmpty() || !Mesh.WorldBounds.IsValid || !ChunkBounds(Mesh.WorldBounds).Intersect(DrawChunks)
        || FullyMasked(Mesh.WorldBounds, LoadedSections, MinY)) return false;
    for (const auto& Piece : Mesh.Pieces)
    {
        for (const auto& Brick : Piece.Bricks)
        {
            const FVector Origin(Brick.Gpu.BrickWorldOrigin);
            for (int32 Face = 0; Face < Brick.QuadCount; ++Face)
            {
                FPackedClipmapQuad Wide[ExternalLodQuadStride];
                if (HasDrawableNativeQuad(ReadExternalLodQuad(Piece, Brick, Face, Wide), Origin, DrawChunks, LoadedSections, MinY))
                    return true;
            }
        }
    }
    return false;
}

TArray<UMaterialInstanceDynamic*, TInlineAllocator<4>> FExternalLodRenderer::GetVoxyMaterials() const
{
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<4>> Materials;
    const auto Gather = [&Materials](const FVoxyMaterials& State)
    {
        if (State.Masked) Materials.AddUnique(State.Masked.Get());
        if (State.Translucent) Materials.AddUnique(State.Translucent.Get());
    };
    Gather(ActiveVoxyMaterials);
    if (VoxyAtlas) Gather(VoxyAtlas->Materials);
    return Materials;
}

void FExternalLodRenderer::FailVoxyAtlas(const TCHAR* Reason)
{
    UE_CLOG(!Status.bVoxyAtlasError, LogExternalClipmap, Error, TEXT("Native Voxy atlas failed world=%u epoch=%u: %s"),
        VoxyAtlas->WorldSerial, VoxyAtlas->Epoch, Reason);
    Status.bVoxyAtlasError = true;
}

uint32 FExternalLodRenderer::PumpVoxyAtlas(AVoxelClipmapActor& Owner, FExternalLodStream& Stream,
    UMaterialInterface& Terrain, const FExternalLodConfig& Target, uint32 UploadBudget)
{
    if (VoxyAtlas && (!Target.bVoxyModels || VoxyAtlas->Epoch != Target.Epoch || VoxyAtlas->WorldSerial != Target.World.Serial))
    {
        VoxyAtlas.Reset();
        Status.VoxyModelsUploaded = 0;
        Status.bVoxyAtlasError = false;
    }
    if (!Target.bVoxyModels || !Target.Epoch) return 0;
    if (!VoxyAtlas)
    {
        VoxyAtlas = MakeUnique<FVoxyAtlasState>();
        VoxyAtlas->WorldSerial = Target.World.Serial;
        VoxyAtlas->Epoch = Target.Epoch;
        VoxyAtlas->Texture.Reset(NewObject<UClipmapVoxyAtlas>(&Owner));
        VoxyAtlas->Texture->Init();
        FStreamableAsyncLoadParams Params;
        Params.TargetsToStream = {VoxyMaskedMaterial, VoxyTranslucentMaterial};
        VoxyAtlas->MaterialLoad = UAssetManager::GetStreamableManager().RequestAsyncLoad(MoveTemp(Params));
        if (!VoxyAtlas->MaterialLoad) FailVoxyAtlas(TEXT("material load request rejected"));
    }
    if (Status.bVoxyAtlasError) return 0;
    FVoxyAtlasState& State = *VoxyAtlas;
    if (State.MaterialLoad && State.MaterialLoad->HasLoadCompleted())
    {
        UMaterialInterface* Masked = Cast<UMaterialInterface>(VoxyMaskedMaterial.ResolveObject());
        UMaterialInterface* Translucent = Cast<UMaterialInterface>(VoxyTranslucentMaterial.ResolveObject());
        if (!Masked || !Translucent)
        {
            FailVoxyAtlas(TEXT("model materials are missing"));
            return 0;
        }
#if WITH_EDITOR
        for (UMaterialInterface* Base : {Masked, Translucent})
        {
            auto* Resource = Base->GetMaterialResource(GMaxRHIShaderPlatform);
            if (Resource && Resource->IsGameThreadShaderMapComplete()) continue;
            // On-demand compilation would normally start at the first draw. Native
            // geometry waits for these shaders, so submit the work before that draw.
            if (Resource && Resource->GetGameThreadShaderMap())
                Resource->SubmitCompileJobs_GameThread(EShaderCompileJobPriority::Normal);
            else
                Base->CacheShaders(EMaterialShaderPrecompileMode::Background);
            UE_LOG(LogExternalClipmap, Display, TEXT("Requested native Voxy shaders: %s epoch=%u"),
                *Base->GetName(), Target.Epoch);
        }
#endif
        State.Materials.Masked.Reset(UMaterialInstanceDynamic::Create(Masked, &Owner));
        State.Materials.Translucent.Reset(UMaterialInstanceDynamic::Create(Translucent, &Owner));
        State.MaterialLoad.Reset();
        for (UMaterialInstanceDynamic* Material : {State.Materials.Masked.Get(), State.Materials.Translucent.Get()})
        {
            if (auto* Source = Cast<UMaterialInstance>(&Terrain)) Material->CopyParameterOverrides(Source);
            Material->SetTextureParameterValue(TEXT("ClipmapVoxyModelAtlas"), State.Texture.Get());
        }
    }
    if (!State.bMaterialsReady && State.Materials.Masked && State.Materials.Translucent)
    {
        State.bMaterialsReady = true;
        for (UMaterialInstanceDynamic* Material : {State.Materials.Masked.Get(), State.Materials.Translucent.Get()})
        {
            const auto* Resource = Material->GetMaterialResource(GMaxRHIShaderPlatform);
            const bool bComplete = Resource && Resource->IsGameThreadShaderMapComplete();
            State.bMaterialsReady &= bComplete;
#if WITH_EDITOR
            if (Resource && !Resource->GetCompileErrors().IsEmpty())
#else
            if (!bComplete)
#endif
            {
                State.bMaterialsReady = false;
                FailVoxyAtlas(TEXT("native model material has no usable shader map"));
                return 0;
            }
        }
        UE_CLOG(State.bMaterialsReady, LogExternalClipmap, Display, TEXT("Native Voxy shaders ready epoch=%u"), Target.Epoch);
    }

    if (State.Receipt)
    {
        const auto Created = State.Receipt->GetState();
        if (Created == FClipmapVoxyAtlasReceipt::EState::Pending)
        {
            State.Receipt->Pump();
            return 0;
        }
        if (Created == FClipmapVoxyAtlasReceipt::EState::Failed)
        {
            FailVoxyAtlas(TEXT("model texture upload did not complete"));
            return 0;
        }
        State.Receipt.Reset();
        if (State.NextTexture == State.Upload->Models.Num())
        {
            for (const auto& Model : State.Upload->Models) State.Installed[Model->GpuSlot] = true;
            Status.VoxyModelsUploaded += State.Upload->Models.Num();
            Stream.ReportVoxyModelTexturesUploaded(*State.Upload);
            State.Upload.Reset();
            State.NextTexture = 0;
        }
    }
    if (!State.Upload)
    {
        State.Upload = Stream.TakeVoxyModelUploads();
        if (!State.Upload) return 0;
        if (State.Upload->WorldSerial != State.WorldSerial || State.Upload->Epoch != State.Epoch)
        {
            State.Upload.Reset();
            return 0;
        }
    }
    const int32 Remaining = State.Upload->Models.Num() - State.NextTexture;
    const int32 Count = FMath::Min(Remaining, FMath::Max(1, int32(UploadBudget / VoxyAtlasModelBytes)));
    if (Count <= 0)
    {
        FailVoxyAtlas(TEXT("empty model texture batch"));
        return 0;
    }
    TArray<FClipmapVoxyAtlasTile> Tiles;
    Tiles.Reserve(Count);
    for (int32 Index = State.NextTexture; Index < State.NextTexture + Count; ++Index)
    {
        const auto& Model = State.Upload->Models[Index];
        Tiles.Add({Model->GpuSlot, Model->Rgba});
    }
    State.Receipt = State.Texture->Upload(MoveTemp(Tiles));
    if (!State.Receipt)
    {
        FailVoxyAtlas(TEXT("invalid or unsupported texture upload"));
        return 0;
    }
    State.NextTexture += Count;
    const uint32 Bytes = Count * VoxyAtlasModelBytes;
    Status.VoxyAtlasUploadBytes += Bytes;
    return Bytes;
}

void FExternalLodRenderer::GatherSunTiles(FClipmapSunOcclusion::FTiles& Out) const
{
    Out.Reserve(Residents.Num());
    for (const auto& Page : Residents)
        if (Page.Value.SunTile) Out.Add(Page.Value.SunTile);
}

FClipmapVoxyWaterField::FPtr FExternalLodRenderer::UpdateVoxyWaterEdge(FIntPoint LayoutCenter)
{
    check(IsInGameThread());
    const int32 Radius = FMath::Clamp(Committed.Radius, MinRadiusChunks, MaxRadiusChunks);
    FClipmapVoxyWaterField::FPtr Ready;
    if (WaterEdgeWorker.IsValid() && WaterEdgeWorker.IsReady())
    {
        auto Field = WaterEdgeWorker.Consume();
        // Never cross a world, source, layout or coordinate change. A newer
        // publication in this layout leaves the next snapshot dirty instead
        // of starving the single ordered worker during continuous streaming.
        if (PendingWaterLayout == WaterLayout && Field->Center == LayoutCenter && Field->Radius == Radius)
            Ready = MoveTemp(Field);
    }
    if (Committed.Source != EExternalLodSource::Voxy || Committed.World.Dimension != TEXT("minecraft:overworld"))
        return {};
    if (WaterEdgeCenter != LayoutCenter)
    {
        WaterEdgeCenter = LayoutCenter;
        bWaterEdgeDirty = true;
    }
    const double Now = FPlatformTime::Seconds();
    if (!bWaterEdgeDirty || WaterEdgeWorker.IsValid() || Now < NextWaterEdgeAt || !Status.WaterQuads) return Ready;

    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SnapshotVoxyWaterEdge);
    TArray<FClipmapVoxySurfaceTile::FPtr> Tiles;
    Tiles.Reserve(Residents.Num());
    // A near section hides geometry in the shader but does not remove the
    // surface it replaces. Never seed this with loaded or known-air columns.
    for (const auto& Pair : Residents)
        if (Pair.Value.VoxySurface) Tiles.Add(Pair.Value.VoxySurface);
    NextWaterEdgeAt = Now + 0.25;
    bWaterEdgeDirty = false;
    if (Tiles.IsEmpty()) return Ready;
    PendingWaterLayout = WaterLayout;
    WaterEdgeWorker = Async(EAsyncExecution::ThreadPool, [Tiles = MoveTemp(Tiles), LayoutCenter, Radius]
    {
        return FClipmapVoxyWaterField::Build(Tiles, LayoutCenter, Radius);
    });
    return Ready;
}

void FExternalLodRenderer::Append(const FExternalLodKey& Key, const FPackedTileMesh& Mesh,
    const FClipmapArenaAllocation& Allocation, FResidentPage& Page, bool bDh)
{
    const int32 At = Page.Geometry.Bricks.Num();
    const FVector Origin(Key.Origin.Z, -double(Key.Origin.X), Key.Origin.Y);
    FBox Bounds(ForceInit);
    for (const auto& Brick : Mesh.Bricks)
    {
        const FBox Box((Origin + FVector(Brick.LocalBounds.Min)) * 100.0, (Origin + FVector(Brick.LocalBounds.Max)) * 100.0);
        auto& Resident = Page.Geometry.Bricks.Add_GetRef({Box, Allocation.QuadBytes.Start / sizeof(FPackedClipmapQuad) + uint32(Brick.FirstQuad),
            uint32(Brick.QuadCount), Brick.Channel, ClipmapQuadWordsPerFace(Brick.Gpu.SignedVoxelSize)});
        if (bDh && Brick.Channel == EChannel::Solid && Resident.NumQuads >= ClipmapVisibleQuadsPerBlock
            && Resident.NumQuads <= MAX_uint16)
        {
            // Both DH encodings store the normal in the low bits of the final material word.
            uint32 First = 0;
            for (uint32 Face = 0; Face < 5; ++Face)
            {
                uint32 Last = Resident.NumQuads;
                while (First < Last)
                {
                    const uint32 Mid = (First + Last) / 2;
                    const uint32 Word = Brick.FirstQuad + (Mid + 1) * Resident.QuadStride - 1;
                    if ((Mesh.Quads[Word].Word1 & 7u) <= Face) First = Mid + 1;
                    else Last = Mid;
                }
                Resident.FaceEnds[Face] = uint16(First);
            }
            Resident.FaceEnds[5] = uint16(Resident.NumQuads);
        }
        Bounds += Box;
    }
    Page.Geometry.Tiles.Add({{Key.Origin, Key.Detail}, Bounds, Allocation, At, Mesh.Bricks.Num()});
    Page.Geometry.WorldBounds += Bounds;
    Page.Allocations.Add(Allocation);
}

void FExternalLodRenderer::CancelPending()
{
    if (UClipmapRingComponent* Component = BootstrapRing.Get())
    {
        Component->CancelStreamBootstrap(Ring.Get());
        Component->DestroyComponent();
    }
    BootstrapRing.Reset();
    BootstrapReceipt.Reset();
    BootstrapSlots = 0;
    if (PendingArena)
    {
        TArray<FClipmapArenaAllocation> Retire;
        for (auto& Page : Preparing) Retire.Append(Page.Allocations.GetData(), Page.Allocations.Num());
        if (!Retire.IsEmpty()) PendingArena->Retire(MoveTemp(Retire));
    }
    PendingArena.Reset();
    Preparing.Reset();
    Batch.Reset();
    UploadProgress.ResetAfterCancel();
}

void FExternalLodRenderer::RemoveActive()
{
    if (UClipmapRingComponent* Component = Ring.Get()) Component->DestroyComponent();
    Ring.Reset();
    Residents.Reset();
    ++WaterLayout;
    bWaterEdgeDirty = true;
    NextWaterEdgeAt = 0.0;
    Coverage.ResetLayout();
    ActiveArena.Reset();
    ActiveVoxyMaterials = {};
    ActiveVoxyTexture.Reset();
    ArenaRelease.Reset();
    Committed = {};
    NextSlotId = 0;
    Status.CommittedEpoch = 0;
    Status.CommittedSource = EExternalLodSource::Builtin;
    Status.DrawablePublicationEpoch = Status.DrawablePublicationRenderFrame = 0;
    Status.DrawablePublicationRevision = 0;
    Status.AppliedRevision = 0;
    Status.SolidQuads = Status.WaterQuads = Status.SlopedWaterQuads = Status.UnresolvedBlocks = Status.UnresolvedBiomes = 0;
    Status.ResidentPages = Status.MaskedPages = 0;
}

void FExternalLodRenderer::Reset()
{
    CancelPending();
    DeferredBootstrap.Reset();
    RemoveActive();
    VoxyAtlas.Reset();
    Status = {};
    bRetestBootstrapMask = false;
    bOwnerWasHidden = false;
}

void FExternalLodRenderer::DeferBootstrap()
{
    Batch->Resolve(FExternalLodBatchFeedback::EState::Accepted);
    DeferredBootstrap = MoveTemp(Batch);
    CancelPending();
    bRetestBootstrapMask = false;
}

int32 FExternalLodRenderer::FindDrawablePage(const FExternalLodRenderBatch& Candidate, FIntPoint CameraChunk,
    const TMap<FIntPoint, uint32>& LoadedSections)
{
    const FIntPoint Radius(FMath::Clamp(Candidate.Config.Radius, MinRadiusChunks, MaxRadiusChunks));
    const FIntRect DrawChunks(CameraChunk - Radius, CameraChunk + Radius);
    return Candidate.Meshes.IndexOfByPredicate([&](const FExternalLodMesh& Mesh)
    {
        return HasExternalLodDrawableFace(Mesh, DrawChunks, LoadedSections, Candidate.Config.World.MinY);
    });
}

void FExternalLodRenderer::PublishBootstrap(AVoxelClipmapActor& Owner, UMaterialInterface& Terrain,
    UMaterialInterface& Water, FIntPoint CameraChunk, int32 DrawablePage, const TMap<FIntPoint, uint32>& LoadedSections)
{
    check(!BootstrapRing.IsValid() && !BootstrapReceipt && !Preparing[DrawablePage].Allocations.IsEmpty());
    FClipmapRingGeometry Empty;
    Empty.bStreamingGroup = true;
    constexpr double Extent = 128.0 * 1024.0 * 1024.0 * 100.0;
    Empty.WorldBounds = FBox(FVector(-Extent, -Extent, -32768 * 100.0), FVector(Extent, Extent, 32768 * 100.0));
    auto* Component = NewObject<UClipmapRingComponent>(&Owner, NAME_None, RF_Transient);
    Owner.AddInstanceComponent(Component);
    TArray<UMaterialInterface*> Materials{&Terrain, &Water};
    if (Batch->Config.bVoxyModels)
    {
        check(VoxyAtlas && VoxyAtlas->Materials.Masked && VoxyAtlas->Materials.Translucent);
        Materials.Add(VoxyAtlas->Materials.Masked.Get());
        Materials.Add(VoxyAtlas->Materials.Translucent.Get());
    }
    Component->Initialize(PendingArena, FIntVector(CameraChunk.X * ChunkEdge, 0, CameraChunk.Y * ChunkEdge),
        MoveTemp(Empty), Materials, {}, false, true);
    Component->RegisterComponent();
    BootstrapRing = Component;
    BootstrapReceipt = MakeShared<FStreamSlotReceipt, ESPMode::ThreadSafe>();

    TArray<TPair<FIntPoint, FClipmapStreamDrawPart>> Draw;
    for (FResidentPage& Page : Preparing)
    {
        if (Page.Allocations.IsEmpty()) continue;
        Page.Slot = FIntPoint(++BootstrapSlots, 0);
        Page.bMasked = FullyMasked(Page.Geometry.WorldBounds, LoadedSections, Batch->Config.World.MinY);
        FClipmapStreamDrawPart Part;
        Part.Geometry = Page.Geometry;
        Part.Routes.Init(NativeMaterialRoute(Batch->Config, Page.bMasked), Part.Geometry.Tiles.Num());
        Draw.Emplace(Page.Slot, MoveTemp(Part));
    }
    FResidentPage& Evidence = Preparing[DrawablePage];
    check(!Evidence.bMasked);
    Component->PublishStreamBootstrap(MoveTemp(Draw), Evidence.Slot, BootstrapReceipt.ToSharedRef(), Ring.Get());
}

void FExternalLodRenderer::Commit(const TMap<FIntPoint, uint32>& LoadedSections)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CommitNativePagesGT);
    const bool bNewLayout = Batch->Config.Epoch != Committed.Epoch;
    if (bNewLayout)
    {
        UClipmapRingComponent* Component = BootstrapRing.Get();
        check(Component && BootstrapReceipt && BootstrapReceipt->Sequence.Load() == 1);
        const uint32 RenderFrame = BootstrapReceipt->RenderFrame.Load();
        RemoveActive();
        ActiveArena = PendingArena;
        Ring = Component;
        NextSlotId = BootstrapSlots;
        BootstrapRing.Reset();
        BootstrapReceipt.Reset();
        BootstrapSlots = 0;
        Committed = Batch->Config;
        if (Committed.bVoxyModels)
        {
            ActiveVoxyMaterials.Masked.Reset(VoxyAtlas->Materials.Masked.Get());
            ActiveVoxyMaterials.Translucent.Reset(VoxyAtlas->Materials.Translucent.Get());
            ActiveVoxyTexture.Reset(VoxyAtlas->Texture.Get());
        }
        Status.CommittedEpoch = Committed.Epoch;
        Status.CommittedSource = Committed.Source;
        Status.DrawablePublicationEpoch = Committed.Epoch;
        Status.DrawablePublicationRevision = Batch->Revision;
        Status.DrawablePublicationRenderFrame = RenderFrame;
        Status.FirstGpuCommitMs = (FPlatformTime::Seconds() - Batch->ConfiguredAt) * 1000.0;
        UE_LOG(LogExternalClipmap, Display, TEXT("Native Clipmap committed %s world=%u epoch=%u revision=%llu pages=%d gpu_ms=%.2f"),
            ExternalLodSourceName(Committed.Source), Committed.World.Serial, Committed.Epoch, Batch->Revision,
            Batch->Meshes.Num(), Status.FirstGpuCommitMs);
    }

    TArray<TPair<FIntPoint, FClipmapStreamDrawPart>> Draw;
    TArray<FClipmapArenaAllocation> Retire;
    for (int32 Index = 0; Index < Batch->Meshes.Num(); ++Index)
    {
        const FExternalLodMesh& Mesh = Batch->Meshes[Index];
        FResidentPage& New = Preparing[Index];
        // Known-air and finer-masked source pages can have no allocation. Their
        // native coverage still belongs to this committed page transaction.
        Coverage.ApplyPage(Mesh.Key, Mesh.Coverage);
        if (!New.Allocations.IsEmpty()) New.VoxySurface = Mesh.VoxySurface;
        if (FResidentPage* Previous = Residents.Find(Mesh.Key))
        {
            if (Previous->VoxySurface != New.VoxySurface && (!Previous->VoxySurface || !New.VoxySurface
                || *Previous->VoxySurface != *New.VoxySurface)) bWaterEdgeDirty = true;
            New.Slot = Previous->Slot;
            Status.SolidQuads -= Previous->SolidFaces;
            Status.WaterQuads -= Previous->WaterFaces;
            Status.SlopedWaterQuads -= Previous->SlopedWaterFaces;
            Status.UnresolvedBlocks -= Previous->UnresolvedBlocks;
            Status.UnresolvedBiomes -= Previous->UnresolvedBiomes;
            Status.MaskedPages -= Previous->bMasked;
            Retire.Append(Previous->Allocations.GetData(), Previous->Allocations.Num());
            Residents.Remove(Mesh.Key);
        }
        else if (New.VoxySurface) bWaterEdgeDirty = true;
        if (New.Allocations.IsEmpty())
        {
            if (New.Slot.X) Draw.Emplace(New.Slot, FClipmapStreamDrawPart{});
            continue;
        }
        if (!New.Slot.X) New.Slot = FIntPoint(++NextSlotId, 0);
        New.SolidFaces = Mesh.SolidFaces;
        New.SunTile = Mesh.SunTile;
        New.WaterFaces = Mesh.WaterFaces;
        New.SlopedWaterFaces = Mesh.SlopedWaterFaces;
        New.UnresolvedBlocks = Mesh.UnresolvedBlocks;
        New.UnresolvedBiomes = Mesh.UnresolvedBiomes;
        const bool bWasMasked = New.bMasked;
        New.bMasked = FullyMasked(New.Geometry.WorldBounds, LoadedSections, Committed.World.MinY);
        Status.SolidQuads += New.SolidFaces;
        Status.WaterQuads += New.WaterFaces;
        Status.SlopedWaterQuads += New.SlopedWaterFaces;
        Status.UnresolvedBlocks += New.UnresolvedBlocks;
        Status.UnresolvedBiomes += New.UnresolvedBiomes;
        Status.MaskedPages += New.bMasked;
        if (bNewLayout)
        {
            if (bWasMasked != New.bMasked)
            {
                TArray<FClipmapRingRoute> Routes;
                Routes.Init(NativeMaterialRoute(Committed, New.bMasked), New.Geometry.Tiles.Num());
                Ring->SetStreamRoutes(New.Slot, MoveTemp(Routes));
            }
        }
        else
        {
            FClipmapStreamDrawPart Part;
            Part.Geometry = New.Geometry;
            Part.Routes.Init(NativeMaterialRoute(Committed, New.bMasked), Part.Geometry.Tiles.Num());
            Draw.Emplace(New.Slot, MoveTemp(Part));
        }
        Residents.Add(Mesh.Key, MoveTemp(New));
    }
    if (!Draw.IsEmpty()) Ring->SetStreamParts(MoveTemp(Draw));
    if (!Retire.IsEmpty())
    {
        // Even an equal-sized replacement can create a larger contiguous range.
        ActiveArena->Retire(MoveTemp(Retire), FClipmapArena::ERetirementSource::Published);
    }
    Status.AppliedRevision = Batch->Revision;
    Status.ResidentPages = Residents.Num();
    Batch->AcknowledgePublication();
    Preparing.Reset();
    Batch.Reset();
    PendingArena.Reset();
    UploadProgress.ResetAfterCommit();
}

void FExternalLodRenderer::Tick(AVoxelClipmapActor& Owner, FExternalLodStream& Stream, UMaterialInterface& Terrain,
    UMaterialInterface& Water, FIntPoint CameraChunk, int64 ArenaLimit, int32 UploadKiBPerFrame, int32 PagesPerFrame,
    const TMap<FIntPoint, uint32>& LoadedSections, TConstArrayView<FClipmapRing0FaceLutGpu> FaceLut)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamNativePagesGT);
    const FExternalLodConfig Target = Stream.GetConfig();
    if (Status.WorldSerial != Target.World.Serial || Status.Epoch != Target.Epoch || Status.Source != Target.Source)
    {
        Status.bMemoryPressure = false;
        Status.WorldSerial = Target.World.Serial;
        Status.Epoch = Target.Epoch;
        Status.Source = Target.Source;
    }
    ON_SCOPE_EXIT { Stream.ReportArenaPressure(Target, Status.bMemoryPressure); };
    const uint32 UploadBudget = uint32(FMath::Clamp(UploadKiBPerFrame, 1, 2048)) * 1024;
    const uint32 AtlasBytesScheduled = PumpVoxyAtlas(Owner, Stream, Terrain, Target, UploadBudget);
    const bool bOwnerHidden = Owner.IsHidden();
    if (bOwnerWasHidden && !bOwnerHidden) bRetestBootstrapMask = true;
    bOwnerWasHidden = bOwnerHidden;
    if (ActiveArena && ActiveArena->Pump() && ArenaRelease.IsEnabled())
    {
        Stream.ReportArenaSpaceFreed(Committed.World.Serial, Committed.Epoch, Committed.Source, ArenaRelease.Advance(),
            {ActiveArena->GetLargestAllocatableGeometryBytes(), ActiveArena->GetLargestFreeBrickCount()});
    }
    if (PendingArena && PendingArena != ActiveArena) PendingArena->Pump();
    if (Batch && (Batch->Config.Epoch != Target.Epoch || Batch->Config.World != Target.World)) CancelPending();
    if (DeferredBootstrap && (DeferredBootstrap->Config.Epoch != Target.Epoch
        || DeferredBootstrap->Config.World != Target.World)) DeferredBootstrap.Reset();
    if (Target.bVoxyModels && (Status.bVoxyAtlasError || !VoxyAtlas || !VoxyAtlas->bMaterialsReady)) return;
    if (BootstrapReceipt)
    {
        // The first drawable publication has a fixed receipt. Incoming page
        // revisions cannot move the finish line while this command is in flight.
        if (bOwnerHidden)
        {
            DeferBootstrap();
            return;
        }
        if (BootstrapReceipt->Sequence.Load() == 0) return;
        if (FindDrawablePage(*Batch, CameraChunk, LoadedSections) == INDEX_NONE) DeferBootstrap();
        else Commit(LoadedSections);
        return;
    }
    if (!Batch)
    {
        auto Ready = Stream.TakeReady();
        if (!Ready && bRetestBootstrapMask) Ready = MoveTemp(DeferredBootstrap);
        bRetestBootstrapMask = false;
        if (!Ready || !Target.Epoch || Ready->Config.Epoch != Target.Epoch || Ready->Config.World != Target.World
            || Target.Source == EExternalLodSource::Builtin) return;
        if (Target.bVoxyModels && Ready->VoxyModels.ContainsByPredicate([this](const FExternalLodVoxyModelPtr& Model)
            { return !VoxyAtlas->Installed[Model->GpuSlot]; }))
        {
            FailVoxyAtlas(TEXT("geometry references a texture with no render fence receipt"));
            Ready->Resolve(FExternalLodBatchFeedback::EState::Cancelled);
            return;
        }
        if (Ready->Config.Epoch != Committed.Epoch)
        {
            bool bDrawable = !bOwnerHidden && FindDrawablePage(*Ready, CameraChunk, LoadedSections) != INDEX_NONE;
            if (DeferredBootstrap)
            {
                // Newer pages replace earlier observations with the same native key before GPU upload.
                TSet<FExternalLodKey> Newest;
                for (const auto& Mesh : Ready->Meshes) Newest.Add(Mesh.Key);
                const FIntPoint Radius(FMath::Clamp(Ready->Config.Radius, MinRadiusChunks, MaxRadiusChunks));
                const FIntRect DrawChunks(CameraChunk - Radius, CameraChunk + Radius);
                int64 RetainedBytes = Ready->ReservedMeshBytes;
                for (const auto& Mesh : DeferredBootstrap->Meshes)
                {
                    if (Newest.Contains(Mesh.Key)) continue;
                    RetainedBytes += Mesh.StagingBytes;
                    if (!bDrawable && !bOwnerHidden)
                        bDrawable = HasExternalLodDrawableFace(Mesh, DrawChunks, LoadedSections, Ready->Config.World.MinY);
                }
                // Candidate-only CPU geometry may wait on near coverage, but
                // must leave capacity for another bounded transaction to supply a visible page.
                const int64 BootstrapLimit = FClipmapStreamScheduler::GetExternalStagingLimit() / 2;
                if (!bDrawable && RetainedBytes > BootstrapLimit)
                {
                    Ready->Resolve(FExternalLodBatchFeedback::EState::BootstrapCpuCapacity, RetainedBytes, BootstrapLimit);
                    return;
                }
                for (auto& Mesh : DeferredBootstrap->Meshes)
                {
                    if (Newest.Contains(Mesh.Key)) continue;
                    Ready->ReservedMeshBytes += Mesh.StagingBytes;
                    DeferredBootstrap->ReservedMeshBytes -= Mesh.StagingBytes;
                    Ready->Meshes.Add(MoveTemp(Mesh));
                }
                DeferredBootstrap.Reset();
            }
            if (!bDrawable)
            {
                const int64 BootstrapLimit = FClipmapStreamScheduler::GetExternalStagingLimit() / 2;
                if (Ready->ReservedMeshBytes > BootstrapLimit)
                {
                    Ready->Resolve(FExternalLodBatchFeedback::EState::BootstrapCpuCapacity, Ready->ReservedMeshBytes, BootstrapLimit);
                    return;
                }
                Ready->Resolve(FExternalLodBatchFeedback::EState::Accepted);
                if (!Ready->Meshes.IsEmpty()) DeferredBootstrap = MoveTemp(Ready);
                return;
            }
        }
        PendingArena = Ready->Config.Epoch == Committed.Epoch ? ActiveArena
            : FClipmapArena::Create(ArenaLimit, NativeArenaBrickLimit, Owner.GetWorld()->GetFeatureLevel(),
                FClipmapArena::EGeometryLayout::ExternalLod);
        if (!PendingArena)
        {
            Status.bMemoryPressure = true;
            if (Ready->Config.Epoch != Committed.Epoch)
            {
                // Keep the previously admitted, unpublished candidate geometry.
                Batch = MoveTemp(Ready);
                DeferBootstrap();
            }
            else Ready->Resolve(FExternalLodBatchFeedback::EState::ArenaCapacity);
            return;
        }
        Batch = MoveTemp(Ready);
        Preparing.SetNum(Batch->Meshes.Num());
        SetFaceLut(FaceLut);
    }

    UploadProgress.RefreshFences(*PendingArena);

    const double Deadline = FPlatformTime::Seconds() + ClipmapScheduleBudgetSeconds;
    const int32 Slot = UploadProgress.FindSlot(*PendingArena);
    const uint32 Limit = UploadBudget - FMath::Min(UploadBudget, AtlasBytesScheduled);
    uint32 BatchBytes = 0;
    TArray<FClipmapArenaUpload> Uploads;
    while (UploadProgress.Page() < Batch->Meshes.Num() && FPlatformTime::Seconds() < Deadline && Uploads.Num() < FMath::Clamp(PagesPerFrame, 1, 8))
    {
        auto& Mesh = Batch->Meshes[UploadProgress.Page()];
        if (UploadProgress.Piece() == Mesh.Pieces.Num())
        {
            UploadProgress.AdvancePage();
            continue;
        }
        if (Slot == INDEX_NONE) break;
        FPackedTileMesh& Piece = Mesh.Pieces[UploadProgress.Piece()];
        const uint32 Bytes = uint32(Piece.GetGpuBytes());
        if ((BatchBytes || AtlasBytesScheduled) && BatchBytes + Bytes > Limit) break;
        FClipmapArenaAllocation Allocation;
        if (!PendingArena->Allocate(Piece, Allocation))
        {
            const int64 GeometryRequired = PendingArena->GetAlignedGeometryBytes(Piece);
            if (!Status.bMemoryPressure && UE_LOG_ACTIVE(LogExternalClipmap, Warning))
            {
                const auto Free = PendingArena->GetFreeGeometry();
                UE_LOG(LogExternalClipmap, Warning,
                    TEXT("Native Clipmap arena full for %s epoch=%u revision=%llu page=%s detail=%u bytes=%u used=%lld reserved=%lld "
                         "geometryRequired=%lld geometryFree=%lld largestGeometry=%u bricksRequired=%d largestBrickRange=%u"),
                    ExternalLodSourceName(Batch->Config.Source), Batch->Config.Epoch, Batch->Revision, *Mesh.Key.Origin.ToString(),
                    Mesh.Key.Detail, Bytes, PendingArena->GetUsedBytes(), PendingArena->GetReservedBytes(), GeometryRequired,
                    Free.Bytes, Free.LargestRangeBytes, Piece.Bricks.Num(), PendingArena->GetLargestFreeBrickCount());
            }
            Status.bMemoryPressure = true;
            if (UploadProgress.RecordAllocationFailure())
            {
                if (Batch->Config.Epoch != Committed.Epoch) DeferBootstrap();
                else
                {
                    ArenaRelease.Enable();
                    const int64 AllocationRequired = GeometryRequired + Piece.GetBrickGpuBytes();
                    Batch->Resolve(FExternalLodBatchFeedback::EState::ArenaCapacity, AllocationRequired,
                        FMath::Max<int64>(0, ArenaLimit - PendingArena->GetUsedBytes()), ArenaRelease.Current(),
                        {uint32(GeometryRequired), uint32(Piece.Bricks.Num())});
                    CancelPending();
                }
                return;
            }
            break;
        }
        UploadProgress.RecordAllocationSuccess();
        Status.bMemoryPressure = false;
        Append(Mesh.Key, Piece, Allocation, Preparing[UploadProgress.Page()],
            Batch->Config.Source == EExternalLodSource::DistantHorizons);
        // Keep the first layout's CPU faces until the drawable receipt is
        // accepted, so an intervening near-mask change can defer that layout.
        if (Batch->Config.Epoch != Committed.Epoch) Uploads.Emplace(Allocation, FPackedTileMesh(Piece));
        else Uploads.Emplace(Allocation, MoveTemp(Piece));
        BatchBytes += Bytes;
        UploadProgress.AdvancePiece();
    }
    if (!Uploads.IsEmpty())
    {
        PendingArena->QueueUploads(Slot, MoveTemp(Uploads), BatchBytes);
        UploadProgress.RecordQueued(Slot);
        Status.UploadBytes += BatchBytes;
    }
    if (UploadProgress.IsComplete(Batch->Meshes.Num()))
    {
        if (Batch->Config.Epoch == Committed.Epoch) Commit(LoadedSections);
        else
        {
            const int32 DrawablePage = bOwnerHidden ? INDEX_NONE : FindDrawablePage(*Batch, CameraChunk, LoadedSections);
            if (DrawablePage == INDEX_NONE) DeferBootstrap();
            else PublishBootstrap(Owner, Terrain, Water, CameraChunk, DrawablePage, LoadedSections);
        }
    }
}

void FExternalLodRenderer::UpdateCoverage(const FExternalLodConfig& Target, FIntPoint LayoutCenter, int32 MaxVoxel,
    bool bNearMaskReady, uint64 NearMaskRevision, const FIntRect& NearMaskBounds,
    const TMap<FIntPoint, uint32>& LoadedSections)
{
    Coverage.Advance(Target, Committed, Status.AppliedRevision, LayoutCenter * ChunkEdge,
        MaxVoxel, bNearMaskReady, NearMaskRevision, NearMaskBounds, LoadedSections);
}

void FExternalLodRenderer::RefreshMask(const TMap<FIntPoint, uint32>& LoadedSections, const FIntRect& Affected, int32 MinY)
{
    bRetestBootstrapMask = true;
    UClipmapRingComponent* Component = Ring.Get();
    if (!Component) return;
    for (auto& Pair : Residents)
    {
        FResidentPage& Page = Pair.Value;
        if (!Page.bMasked && (Affected.Area() == 0 || !Affected.Intersect(ChunkBounds(Page.Geometry.WorldBounds)))) continue;
        const bool bMasked = FullyMasked(Page.Geometry.WorldBounds, LoadedSections, MinY);
        if (bMasked == Page.bMasked) continue;
        Page.bMasked = bMasked;
        Status.MaskedPages += bMasked ? 1 : -1;
        TArray<FClipmapRingRoute> Routes;
        Routes.Init(NativeMaterialRoute(Committed, bMasked), Page.Geometry.Tiles.Num());
        Component->SetStreamRoutes(Page.Slot, MoveTemp(Routes));
    }
}

void FExternalLodRenderer::SetFaceLut(TConstArrayView<FClipmapRing0FaceLutGpu> FaceLut)
{
    for (const auto& Arena : {ActiveArena, PendingArena == ActiveArena ? nullptr : PendingArena})
    {
        if (!Arena || FaceLut.IsEmpty()) continue;
        TArray<FClipmapRing0FaceLutGpu> Entries(FaceLut);
        Arena->UpdateRing0FaceLut(MoveTemp(Entries));
    }
}

FExternalLodStatus FExternalLodRenderer::GetStatus() const
{
    FExternalLodStatus Result = Status;
    if (ActiveArena)
    {
        Result.ArenaBytes += ActiveArena->GetUsedBytes();
        Result.ArenaReservedBytes += ActiveArena->GetReservedBytes();
    }
    if (PendingArena && PendingArena != ActiveArena)
    {
        Result.ArenaBytes += PendingArena->GetUsedBytes();
        Result.ArenaReservedBytes += PendingArena->GetReservedBytes();
    }
    if (VoxyAtlas) Result.VoxyAtlasBytes += VoxyAtlas->Texture->GetAllocatedBytes();
    if (ActiveVoxyTexture && (!VoxyAtlas || VoxyAtlas->Texture.Get() != ActiveVoxyTexture.Get()))
        Result.VoxyAtlasBytes += ActiveVoxyTexture->GetAllocatedBytes();
    if (Batch)
    {
        Result.StagingPagesRemaining = Batch->Meshes.Num() - UploadProgress.Page();
        Result.PendingPages = Result.StagingPagesRemaining;
    }
    Result.UploadFencesPending = UploadProgress.FenceCount();
    if (VoxyAtlas && VoxyAtlas->Receipt) ++Result.UploadFencesPending;
    if (DeferredBootstrap)
    {
        Result.PendingPages += DeferredBootstrap->Meshes.Num();
        Result.BootstrapWaitingForDrawable = DeferredBootstrap->Meshes.Num();
    }
    if (BootstrapReceipt)
    {
        Result.BootstrapEpoch = Batch->Config.Epoch;
        Result.BootstrapRevision = Batch->Revision;
    }
    Result.Coverage = Coverage.GetStatus();
    if (const UClipmapRingComponent* Component = Ring.Get())
    {
        const auto View = Component->GetViewStats();
        Result.SolidBatches = int32(View.Batches - View.WaterBatches);
        Result.WaterBatches = int32(View.WaterBatches);
    }
    return Result;
}
}
