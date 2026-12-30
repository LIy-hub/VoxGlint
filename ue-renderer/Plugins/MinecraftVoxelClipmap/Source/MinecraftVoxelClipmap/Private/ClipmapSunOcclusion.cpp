#include "ClipmapSunOcclusion.h"

#include "Async/Async.h"
#include "ClipmapExternalLodData.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Rendering/Texture2DResource.h"

namespace MinecraftVoxelClipmap
{
DEFINE_LOG_CATEGORY_STATIC(LogClipmapSun, Log, All);

static TAutoConsoleVariable<int32> CVarClipmapTerrainShadows(TEXT("mcue.Clipmap.TerrainShadows"), 1,
    TEXT("Directional terrain shadows. 0: disable, 1: enable, 2: show visibility and grid statistics."));

FClipmapSunTile::FClipmapSunTile(FIntPoint InOrigin, int32 WidthBlocks)
    : Origin(InOrigin), Step(FMath::Max(2, WidthBlocks / 16)), Edge(WidthBlocks / Step)
{
    check(Edge > 0 && Edge <= 16);
    Tops.Init(MIN_int16, Edge * Edge);
}

void FClipmapSunTile::AddTop(FIntPoint Min, FIntPoint Max, float Y)
{
    const FIntPoint First = (Min - Origin) / Step;
    const FIntPoint End = (Max - Origin + FIntPoint(Step - 1)) / Step;
    const int16 Height = int16(FMath::Clamp(FMath::RoundToInt(Y * 4.0f), -32767, 32767));
    for (int32 Row = FMath::Max(0, First.Y); Row < FMath::Min(End.Y, Edge); ++Row)
    for (int32 Col = FMath::Max(0, First.X); Col < FMath::Min(End.X, Edge); ++Col)
    {
        int16& Cell = Tops[Row * Edge + Col];
        Cell = FMath::Max(Cell, Height);
    }
}

FClipmapSunTile::FPtr FClipmapSunTile::FromMesh(const FTileMesh& Mesh)
{
    const FIntPoint OriginXZ(Mesh.Origin.X, Mesh.Origin.Z);
    const int32 Scale = Mesh.Key.GetVoxelSize();
    FPtr Tile;
    const auto Add = [&](FIntPoint Min, FIntPoint Max, float Y)
    {
        if (!Tile) Tile = MakeShared<FClipmapSunTile, ESPMode::ThreadSafe>(OriginXZ, TileEdge * Scale);
        Tile->AddTop(Min, Max, Y);
    };
    if (Mesh.Packed)
    {
        for (const FPackedClipmapBrick& Brick : Mesh.Packed->Bricks)
        {
            if (Brick.Channel != EChannel::Solid) continue;
            const int32 Cell = Brick.Gpu.SignedVoxelSize;
            for (int32 I = 0; I < Brick.QuadCount; ++I)
            {
                const auto Quad = Mesh.Packed->Quads[Brick.FirstQuad + I];
                if (Quad.GetFace() != EFace::PositiveY) continue;
                const FIntVector P = Brick.Gpu.BrickWorldOrigin + Quad.GetPosition() * Cell;
                const FIntPoint Min(P.X, P.Z);
                // Top face cyclic tangents are U=Z and V=X.
                Add(Min, Min + FIntPoint(Quad.GetSpanV(), Quad.GetSpanU()) * Cell, float(P.Y + Cell));
            }
        }
    }
    else
    {
        // Legacy meshes share vertices and insert edge points. Every triangle
        // belongs to one axis-aligned quad, so the union of its triangles'
        // bounds covers exactly that quad, including split half-voxel edges.
        const FMeshBuffers& Solid = Mesh.Solid;
        const auto Position = [&Solid](int32 Index) { return Solid.VertexWords[2 * Solid.Indices[Index]]; };
        for (int32 I = 0; I + 2 < Solid.SurfaceIndexCount; I += 3)
        {
            const uint32 A = Position(I);
            if ((A & VertexSkirt) || EFace((A >> 18) & 7) != EFace::PositiveY) continue;
            FIntVector Lo = DecodePositionInHalfVoxels(A), Hi = Lo;
            for (int32 J = 1; J < 3; ++J)
            {
                const FIntVector Corner = DecodePositionInHalfVoxels(Position(I + J));
                Lo = Lo.ComponentMin(Corner);
                Hi = Hi.ComponentMax(Corner);
            }
            Add(OriginXZ + FIntPoint(Lo.X, Lo.Z) * Scale / 2,
                OriginXZ + (FIntPoint(Hi.X, Hi.Z) * Scale + FIntPoint(1)) / 2, Mesh.Origin.Y + Hi.Y * Scale * 0.5f);
        }
    }
    return Tile;
}

void FClipmapSunTile::AppendNative(FPtr& Tile, const FPackedTileMesh& Mesh, int32 WidthBlocks)
{
    for (const FPackedClipmapBrick& Brick : Mesh.Bricks)
    {
        if (Brick.Channel != EChannel::Solid && Brick.Channel != EChannel::VoxyMasked) continue;
        const FIntVector P = Brick.Gpu.BrickWorldOrigin;
        const FIntPoint Base(P.X, P.Z);
        for (int32 Face = 0; Face < Brick.QuadCount; ++Face)
        {
            FPackedClipmapQuad Wide[ExternalLodQuadStride];
            const auto* Data = ReadExternalLodQuad(Mesh, Brick, Face, Wide);
            if ((Data[3].Word1 & 7u) != uint32(EFace::PositiveY)) continue;
            if (!Tile) Tile = MakeShared<FClipmapSunTile, ESPMode::ThreadSafe>(Base, WidthBlocks);
            if (Data[3].Word0 & ExternalLodQuadVoxyModel)
            {
                FVector Lo, Hi;
                DecodeExternalLodVoxyBounds(Data, Lo, Hi);
                Tile->AddTop(Base + FIntPoint(FMath::FloorToInt32(Lo.X), FMath::FloorToInt32(Lo.Z)),
                    Base + FIntPoint(FMath::CeilToInt32(Hi.X), FMath::CeilToInt32(Hi.Z)), P.Y + float(Lo.Y));
            }
            else
            {
                Tile->AddTop(Base + FIntPoint(int32(Data[0].Word0), int32(Data[0].Word1)),
                    Base + FIntPoint(int32(Data[1].Word0), int32(Data[1].Word1)),
                    P.Y + int32(Data[2].Word0) / float(ExternalLodWaterUnits));
            }
        }
    }
}

void FClipmapSunRaster::Build(TConstArrayView<FClipmapSunTile::FPtr> Tiles, FIntPoint InCenter, int32 InFarStep)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_RasterSunHeights);
    Center = InCenter;
    FarStep = InFarStep;
    NumTiles = Tiles.Num();
    ResidentBytes = 0;
    Pixels.Init(FFloat16(Unknown), Side * Pitch);
    for (int32 Layer = 0; Layer < 2; ++Layer)
    {
        Known[Layer] = 0;
        const int32 Spacing = Layer ? FarStep : 2;
        const FIntPoint Corner = Center - FIntPoint(Side / 2 * Spacing);
        for (const auto& Tile : Tiles)
        {
            const FClipmapSunTile& Page = *Tile;
            if (!Layer) ResidentBytes += sizeof(Page) + Page.Tops.GetAllocatedSize();
            const FIntPoint Base = Page.Origin - Corner;
            const int32 Width = Page.Step * Page.Edge;
            if (Base.X >= Side * Spacing || Base.Y >= Side * Spacing || Base.X + Width <= 0 || Base.Y + Width <= 0)
                continue;
            for (int32 Z = 0; Z < Page.Edge; ++Z)
            for (int32 X = 0; X < Page.Edge; ++X)
            {
                const int16 Code = Page.Tops[Z * Page.Edge + X];
                if (Code == MIN_int16) continue;
                const float Elevation = float(Code) * 0.25f;
                const FIntPoint Min = Base + FIntPoint(X, Z) * Page.Step;
                const FIntPoint Max = Min + FIntPoint(Page.Step);
                if (Max.X <= 0 || Max.Y <= 0) continue;
                const FIntPoint End = (Max + FIntPoint(Spacing - 1)) / Spacing;
                for (int32 Row = FMath::Max(0, Min.Y / Spacing); Row < FMath::Min(Side, End.Y); ++Row)
                for (int32 Col = FMath::Max(0, Min.X / Spacing); Col < FMath::Min(Side, End.X); ++Col)
                {
                    FFloat16& Pixel = Pixels[Row * Pitch + Layer * Side + Col];
                    const float Old = float(Pixel);
                    if (Old == Unknown) ++Known[Layer];
                    if (Elevation > Old) Pixel = FFloat16(Elevation);
                }
            }
        }
    }
}

void FClipmapSunOcclusion::Reset()
{
    // A worker owns only its immutable snapshots. Forgetting the future prevents
    // an old world's texture from being installed in a successor.
    Pending = {};
    Texture.Reset();
    Bound.Reset();
    FarStep = 0;
    BoundMode = -1;
    NextBuildAt = 0.0;
    bDirty = true;
    bReportedFailure = false;
}

void FClipmapSunOcclusion::Tick(FIntPoint CenterChunk, int32 Radius, TConstArrayView<UMaterialInstanceDynamic*> Materials,
    TFunctionRef<void(FTiles&)> Gather)
{
    const int32 Mode = FMath::Clamp(CVarClipmapTerrainShadows.GetValueOnGameThread(), 0, 2);
    const double Now = FPlatformTime::Seconds();
    const int32 TargetStep = FMath::Max(4, FMath::DivideAndRoundUp(Radius * ChunkEdge, FClipmapSunRaster::Side / 2));
    const FIntPoint Target = CenterChunk * ChunkEdge;
    bool bRebind = BoundMode != Mode || Bound.Num() != Materials.Num();
    if (!bRebind)
        for (int32 I = 0; I < Materials.Num(); ++I) bRebind |= Bound[I].Get() != Materials[I];

    if (Pending.IsValid() && Pending.IsReady())
    {
        auto Data = Pending.Consume();
        if (Data->Center == Target && Data->FarStep == TargetStep && Mode)
        {
            constexpr uint32 Width = FClipmapSunRaster::Pitch, Height = FClipmapSunRaster::Side;
            const bool bFirst = !Texture;
            if (bFirst)
            {
                Texture.Reset(UTexture2D::CreateTransient(Width, Height, PF_R16F));
                if (!Texture)
                {
                    UE_CLOG(!bReportedFailure, LogClipmapSun, Error, TEXT("Failed to allocate directional terrain height grid."));
                    bReportedFailure = bDirty = true;
                    NextBuildAt = Now + 2.0;
                    return;
                }
                Texture->SRGB = false;
                Texture->NeverStream = true;
                Texture->Filter = TF_Bilinear;
                Texture->AddressX = Texture->AddressY = TA_Clamp;
                Texture->UpdateResource();
            }
            bRebind |= FarStep != TargetStep || Center != Target;
            Center = Target;
            FarStep = TargetStep;
            UE_CLOG(Mode == 2 || bFirst, LogClipmapSun, Display,
                TEXT("Clipmap sun center=(%d,%d) steps=2/%d tiles=%d cells=%d/%d resident=%lld upload=%d"),
                Center.X, Center.Y, FarStep, Data->NumTiles, Data->Known[0], Data->Known[1], Data->ResidentBytes,
                Data->Pixels.Num() * int32(sizeof(FFloat16)));
            auto* Upload = Data.Release();
            auto* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, Width, Height);
            Texture->UpdateTextureRegions(0, 1, Region, Width * sizeof(FFloat16), sizeof(FFloat16),
                reinterpret_cast<uint8*>(Upload->Pixels.GetData()),
                [Upload](uint8*, const FUpdateTextureRegion2D* Area) { delete Upload; delete Area; });
        }
        else bDirty = true;
    }
    if (bRebind)
    {
        const FVector2D WorldCenter(double(Center.Y) * 100.0, -double(Center.X) * 100.0);
        const FVector2f High(WorldCenter), Low(WorldCenter - FVector2D(High));
        Bound.Reset();
        BoundMode = Mode;
        for (auto* Material : Materials)
        {
            Bound.Add(Material);
            if (!Material) continue;
            if (Texture) Material->SetTextureParameterValue(TEXT("ClipmapSunHeights"), Texture.Get());
            Material->SetVectorParameterValue(TEXT("ClipmapSunGridHigh"),
                FLinearColor(High.X, High.Y, float(FarStep), Texture ? float(Mode) : 0.0f));
            Material->SetVectorParameterValue(TEXT("ClipmapSunGridLow"), FLinearColor(Low.X, Low.Y, 0, 0));
        }
    }
    // At most one worker per actor, 4 MiB/s even during active streaming.
    // Sun rotation is evaluated in the shader and requires no update.
    if (!Mode || Pending.IsValid() || Now < NextBuildAt || (!bDirty && FarStep == TargetStep && Center == Target)) return;
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SnapshotSunTiles);
    FTiles Tiles;
    Gather(Tiles);
    bDirty = false;
    NextBuildAt = Now + 0.25;
    Pending = Async(EAsyncExecution::ThreadPool, [Tiles = MoveTemp(Tiles), Target, TargetStep]
    {
        auto Grid = MakeUnique<FClipmapSunRaster>();
        Grid->Build(Tiles, Target, TargetStep);
        return Grid;
    });
}
}
