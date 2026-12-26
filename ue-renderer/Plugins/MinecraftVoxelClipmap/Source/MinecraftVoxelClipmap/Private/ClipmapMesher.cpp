#include "ClipmapBuild.h"
#include "ClipmapPackedData.h"

#include "Algo/BinarySearch.h"
#include "Algo/Unique.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace MinecraftVoxelClipmap
{
void FMeshScratch::Load(const FWorkingTile& Tile)
{
    Shading.SetNumUninitialized(TileCells, EAllowShrinking::No);
    for (const FCellMaterial& Material : Tile.Cells)
    {
        Shading[Material.Index] = Material;
    }
}

int64 FMeshScratch::GetAllocatedSize() const
{
    int64 Bytes = int64(Shading.GetAllocatedSize()) + Mask.GetAllocatedSize();
    for (const auto& Channel : BrickQuads)
    {
        for (const auto& Brick : Channel) Bytes += Brick.GetAllocatedSize();
    }
    for (const auto& Light : BrickLight) Bytes += Light.GetAllocatedSize();
    return Bytes;
}

namespace
{
constexpr int32 HalfTile = TileEdge * 2;
constexpr uint8 NoFace = 255;

int32 UAxis(int32 Axis) { return (Axis + 1) % 3; }
int32 VAxis(int32 Axis) { return (Axis + 2) % 3; }
int32 FaceSign(int32 Face) { return (Face & 1) ? -1 : 1; }

FIntVector FacePosition(int32 Axis, int32 Plane, int32 U, int32 V)
{
    if (Axis == 0) { return FIntVector(Plane, U, V); }
    if (Axis == 1) { return FIntVector(V, Plane, U); }
    return FIntVector(U, V, Plane);
}

bool FaceVisible(uint8 Cell, uint8 Neighbor)
{
    // Solid owns a solid/water interface. The water channel owns water/air faces only.
    return Cell & SolidCell ? !(Neighbor & SolidCell) : (Cell & WaterCell) && Neighbor == 0;
}

uint8 SampleNear(const FLayout& Layout, const FWorkingTile& Tile, const FIntVector& Local)
{
    if (uint32(Local.X) < TileEdge && uint32(Local.Y) < TileEdge && uint32(Local.Z) < TileEdge)
    {
        return Tile.GetOccupancy(Local);
    }
    const int32 Step = Tile.Key.GetVoxelSize();
    return Layout.Sample(Tile.Origin + Local * Step + FIntVector(Step / 2));
}

uint8 SampleSkyNear(const FLayout& Layout, const FWorkingTile& Tile, const FIntVector& Local)
{
    if (uint32(Local.X) < TileEdge && uint32(Local.Y) < TileEdge && uint32(Local.Z) < TileEdge)
        return Tile.GetSky(Local);
    const int32 Step = Tile.Key.GetVoxelSize();
    return Layout.SampleSky(Tile.Origin + Local * Step + FIntVector(Step / 2));
}

uint8 SampleBlockLightNear(const FLayout& Layout, const FWorkingTile& Tile, const FIntVector& Local)
{
    if (uint32(Local.X) < TileEdge && uint32(Local.Y) < TileEdge && uint32(Local.Z) < TileEdge)
        return Tile.GetBlockLight(Local);
    const int32 Step = Tile.Key.GetVoxelSize();
    return Layout.SampleBlockLight(Tile.Origin + Local * Step + FIntVector(Step / 2));
}

int32 SavedWaterTopEighths(const FLayout& Layout, const FWorkingTile& Tile, const FIntVector& Local)
{
    const int32 Top = Tile.Origin.Y + (Local.Y + 1) * Tile.Key.GetVoxelSize();
    const int32 Drop = Tile.GetWaterTopDrop(Local);
    const bool bSubmerged = Drop == 0 && (SampleNear(Layout, Tile, Local + FIntVector(0, 1, 0)) & WaterCell);
    return 8 * (Top - Drop) - int32(!bSubmerged);
}

const FWorkingTile* FindFineWaterTile(const FLayout& Layout, const FWorkingTile& Tile, FIntVector Local)
{
    if (Local.GetMin() >= 0 && Local.GetMax() < TileEdge) return &Tile;
    const FWorkingTile* Neighbor = Layout.FindTile(Tile.Origin + Local);
    return Neighbor && Neighbor->Key.Lod == 0 ? Neighbor : nullptr;
}

bool IsWaterReceiver(const FLayout& Layout, const FWorkingTile& Tile, FIntVector Outside, int32 Face, uint8 Neighbor)
{
    if (Tile.Key.Lod != 0 || (Neighbor & (SolidCell | WaterCell)) != WaterCell) return false;
    const FWorkingTile* WaterTile = FindFineWaterTile(Layout, Tile, Outside);
    if (!WaterTile) return false;
    if (Face == int32(EFace::PositiveY) || !Layout.bUseSaveWaterSurfaces) return true;

    // A saved water column fills the entire adjacent cell only below another fine water cell.
    if (WaterTile->GetWaterTopDrop(Tile.Origin + Outside - WaterTile->Origin)) return false;
    const FIntVector Above = Outside + FIntVector(0, 1, 0);
    const FWorkingTile* AboveTile = FindFineWaterTile(Layout, Tile, Above);
    return AboveTile && (AboveTile->GetOccupancy(Tile.Origin + Above - AboveTile->Origin) & WaterCell);
}

bool SavedWaterFace(const FLayout& Layout, const FWorkingTile& Tile, const FIntVector& Local, int32 Face,
    const FIntVector& Outside, int32 SampleStep, uint8 Neighbor, uint8& TopDrop, uint8& BottomRise)
{
    const int32 Step = Tile.Key.GetVoxelSize();
    const int32 Axis = Face / 2;
    if (Face == int32(EFace::PositiveY))
    {
        const uint8 Drop = Tile.GetWaterTopDrop(Local);
        if (Neighbor && !Drop) return false;
        TopDrop = Drop + 1;
        return true;
    }
    if (Neighbor & SolidCell) return false;
    const FIntVector Across = Tile.Origin + Outside * SampleStep + FIntVector(SampleStep / 2);
    const int32 Base = (Tile.Origin.Y + Local.Y * Step) * 8;
    const int32 Low = Axis == 1 ? Base : 8 * (Tile.Origin.Y + Outside.Y * SampleStep);
    int32 CoveredTop = Low;
    if (Neighbor & WaterCell)
    {
        const bool bSameTile = uint32(Outside[Axis]) < uint32(TileEdge * Step / SampleStep);
        const FWorkingTile* Other = bSameTile ? &Tile : Layout.FindTile(Across);
        check(Other);
        const FIntVector OtherLocal = (Across - Other->Origin) / Other->Key.GetVoxelSize();
        CoveredTop = SavedWaterTopEighths(Layout, *Other, OtherLocal);
    }
    if (Axis == 1) return CoveredTop < Base || !Neighbor;

    // A coarse side only owns the interval above the neighbor's real water top.
    // Clip each finer seam segment independently while its nominal endpoints are known.
    const int32 High = Low + 8 * SampleStep;
    const int32 VisibleLow = FMath::Max(Low, CoveredTop);
    const int32 VisibleHigh = FMath::Min(High, SavedWaterTopEighths(Layout, Tile, Local));
    if (VisibleHigh <= VisibleLow) return false;
    if (VisibleHigh < High) TopDrop = ((High - VisibleHigh) >> 3) + 1;
    if (VisibleLow > Low) BottomRise = (VisibleLow - Low + 1) >> 3;
    return true;
}

template <typename FSample>
uint8 FaceAo(int32 Axis, int32 Plane, int32 U, int32 V, const FSample& Sample)
{
    uint8 Packed = 0;
    for (int32 Corner = 0; Corner < 4; ++Corner)
    {
        const int32 Du = (Corner == 1 || Corner == 2) ? 1 : -1;
        const int32 Dv = Corner >= 2 ? 1 : -1;
        const bool bSideU = (Sample(FacePosition(Axis, Plane, U + Du, V)) & OpaqueCell) != 0;
        const bool bSideV = (Sample(FacePosition(Axis, Plane, U, V + Dv)) & OpaqueCell) != 0;
        const bool bDiagonal = (Sample(FacePosition(Axis, Plane, U + Du, V + Dv)) & OpaqueCell) != 0;
        const uint8 Brightness = bSideU && bSideV ? 0 : 3 - bSideU - bSideV - bDiagonal;
        Packed |= Brightness << (2 * Corner);
    }
    return Packed;
}

int32 LightSlope(const FMaskVoxel& Start, const FMaskVoxel& Next)
{
    if (!Start.SameSurface(Next)) return 0;
    const int32 Delta = int32(Next.RawBlockLight) - Start.RawBlockLight;
    return FMath::Abs(Delta) == 1 ? Delta : 0;
}

void Greedy(TArray<FMaskVoxel>& Mask, int32 Edge, int32 HalfStep, int32 HalfPlane, int32 Face,
    bool bAllowLightGradient, TArray<FQuad>& Out)
{
    for (int32 V = 0; V < Edge; ++V)
    {
        for (int32 U = 0; U < Edge; ++U)
        {
            const int32 Start = V * Edge + U;
            if (Mask[Start].Sky == NoFace)
            {
                continue;
            }

            const FMaskVoxel Key = Mask[Start];
            const uint8 A = Key.Ao & 3, B = (Key.Ao >> 2) & 3, C = (Key.Ao >> 4) & 3, D = Key.Ao >> 6;
            const bool bTrimmedWaterEdge = Key.WaterTopDrop || Key.WaterBottomRise;
            const bool bMergeU = A == B && C == D && !(bTrimmedWaterEdge && Face / 2 == 0);
            const bool bMergeV = A == D && B == C && !(bTrimmedWaterEdge && Face / 2 == 2);
            int32 DeltaU = 0, DeltaV = 0;
            if (bAllowLightGradient && Key.RawBlockLight > 0)
            {
                if (bMergeU && U + 1 < Edge) DeltaU = LightSlope(Key, Mask[Start + 1]);
                if (bMergeV && V + 1 < Edge) DeltaV = LightSlope(Key, Mask[Start + Edge]);
            }
            const auto Matches = [&](const FMaskVoxel& Cell, int32 DU, int32 DV)
            {
                if (DeltaU == 0 && DeltaV == 0) return Cell == Key;
                const int32 Level = Key.RawBlockLight + DU * DeltaU + DV * DeltaV;
                return Level <= 15 && Key.SameSurface(Cell)
                    && Cell.BlockLight == QuantizeClipmapBlockLight(uint8(FMath::Max(0, Level)));
            };
            int32 Width = 1, Height = 1;
            if (bMergeU)
            {
                while (U + Width < Edge && Matches(Mask[Start + Width], Width, 0))
                {
                    ++Width;
                }
            }
            if (bMergeV)
            {
                for (; V + Height < Edge; ++Height)
                {
                    int32 Column = 0;
                    while (Column < Width && Matches(Mask[Start + Height * Edge + Column], Column, Height))
                    {
                        ++Column;
                    }
                    if (Column < Width)
                    {
                        break;
                    }
                }
            }

            // An affine field preserves the one-level falloff on both axes with
            // one rectangle. Each covered cell must still agree after quantization.
            DeltaU = Width > 1 ? DeltaU : 0;
            DeltaV = Height > 1 ? DeltaV : 0;
            const uint8 Peak = Key.RawBlockLight + FMath::Max(0, DeltaU) * (Width - 1)
                + FMath::Max(0, DeltaV) * (Height - 1);
            const uint8 Light = (DeltaU || DeltaV) && QuantizeClipmapBlockLight(Peak)
                ? PackClipmapFaceLight(Peak, DeltaU, DeltaV) : Key.BlockLight;
            Out.Add({Key.Material, uint8(HalfPlane), uint8(U * HalfStep), uint8(V * HalfStep),
                uint8((U + Width) * HalfStep), uint8((V + Height) * HalfStep), uint8(Face), Key.Sky, Key.Ao, false,
                Key.bVegetation, Key.PackedMaterialId, Key.PackedTint, Light, Key.WaterTopDrop, Key.WaterBottomRise,
                Key.bWaterReceiver});
            for (int32 Row = 0; Row < Height; ++Row)
            {
                for (int32 Column = 0; Column < Width; ++Column)
                {
                    Mask[Start + Row * Edge + Column].Sky = NoFace;
                }
            }
        }
    }
}

template <typename FSample, typename FSky, typename FBlockLight>
int32 SurfaceSlice(const FLayout& Layout, FWorkingTile& Tile, FMeshScratch& Scratch, int32 Face, int32 Layer, int32 Subdiv,
    const FSample& Sample, const FSky& Sky, const FBlockLight& BlockLight, bool bPackBlockLight)
{
    const int32 Axis = Face / 2;
    const int32 Sign = FaceSign(Face);
    const int32 Edge = TileEdge * Subdiv;
    const int32 HalfPlane = (Layer + (Sign > 0 ? 1 : 0)) * 2;
    const int32 NeighborPlane = Sign > 0 ? (Layer + 1) * Subdiv : Layer * Subdiv - 1;
    const int32 Step = Tile.Key.GetVoxelSize();
    const int32 SampleStep = Step / Subdiv;
    Scratch.Mask.SetNumUninitialized(Edge * Edge, EAllowShrinking::No);
    int32 VisibleFaces = 0;
    for (int32 V = 0; V < Edge; ++V)
    {
        for (int32 U = 0; U < Edge; ++U)
        {
            const FIntVector Local = FacePosition(Axis, Layer, U / Subdiv, V / Subdiv);
            const uint8 Cell = Tile.GetOccupancy(Local);
            FMaskVoxel& Mask = Scratch.Mask[V * Edge + U];
            Mask.Sky = NoFace;
            if (!Cell)
            {
                continue;
            }
            const FIntVector Outside = FacePosition(Axis, NeighborPlane, U, V);
            const uint8 Neighbor = Sample(Outside);
            const bool bSavedWater = Layout.bUseSaveWaterSurfaces && (Cell & WaterCell);
            uint8 WaterTopDrop = 0, WaterBottomRise = 0;
            const bool bVisible = bSavedWater
                ? SavedWaterFace(Layout, Tile, Local, Face, Outside, SampleStep, Neighbor, WaterTopDrop, WaterBottomRise)
                : FaceVisible(Cell, Neighbor);
            if (bVisible)
            {
                ++VisibleFaces;
                const FCellMaterial& Shading = Tile.UniformOccupancy ? Tile.UniformMaterial : Scratch.Shading[CellIndex(Local)];
                uint8 ReceiverLight = 0;
                if (bPackBlockLight && (Cell & SolidCell) && !(Shading.Word & MaterialEmissive))
                {
                    ReceiverLight = Tile.bUsesAdjacentSky
                        ? FMath::Max(BlockLight(Outside), Tile.GetRetainedBlockLight(Local, Face)) : Shading.BlockLight;
                }
                // Preserve the shore contour as a quad edge where water meets a solid face.
                const uint8 Ao = bSavedWater ? 255 : FaceAo(Axis, NeighborPlane, U, V, Sample);
                Mask = {Shading.Word, Tile.bUsesAdjacentSky ? Sky(Outside) : Shading.Sky, Ao,
                    (Neighbor & WaterCell) != 0, Shading.bVegetation, Shading.PackedMaterialId, Shading.PackedTint,
                    QuantizeClipmapBlockLight(ReceiverLight), FMath::Min<uint8>(ReceiverLight, 15), WaterTopDrop, WaterBottomRise,
                    (Cell & SolidCell) && IsWaterReceiver(Layout, Tile, Outside, Face, Neighbor)};
            }
        }
    }
    Greedy(Scratch.Mask, Edge, 2 / Subdiv, HalfPlane, Face, bPackBlockLight && Step == 1, Tile.Quads);
    return VisibleFaces;
}

const FWorkingTile* NeighborAtSide(const FLayout& Layout, const FWorkingTile& Tile, int32 Face)
{
    const int32 Axis = Face / 2;
    const int32 Span = TileEdge * Tile.Key.GetVoxelSize();
    FIntVector P = Tile.Origin + FIntVector(Span / 2);
    P.Y = FMath::Min(P.Y, Layout.MinY + Layout.Height - 1);
    P[Axis] = Tile.Origin[Axis] + (FaceSign(Face) > 0 ? Span : -1);
    return Layout.FindTile(P);
}

void AddSkirts(const FLayout& Layout, FWorkingTile& Tile, const FMeshScratch& Scratch, bool bPackBlockLight)
{
    const int32 Step = Tile.Key.GetVoxelSize();
    for (int32 Face : {0, 1, 4, 5})
    {
        const int32 Axis = Face / 2;
        const int32 Sign = FaceSign(Face);
        const FWorkingTile* Neighbor = NeighborAtSide(Layout, Tile, Face);
        // Emit skirts on both sides of mixed-LOD joins so the camera in the inner ring sees an
        // inward-facing skirt on the coarser side instead of backface-culling an outward-only skirt.
        if (!Neighbor || (Neighbor->Key.Lod == Tile.Key.Lod && Sign < 0))
        {
            continue;
        }

        const int32 Tangent = Axis == 0 ? 2 : 0;
        const int32 SideCell = Sign > 0 ? TileEdge - 1 : 0;
        for (int32 Y = 0; Y < TileEdge; ++Y)
        {
            int32 Start = 0;
            FMaskVoxel Previous{0, NoFace, 255};
            for (int32 T = 0; T <= TileEdge; ++T)
            {
                FMaskVoxel Current{0, NoFace, 255};
                if (T < TileEdge)
                {
                    FIntVector Local(0, Y, 0);
                    Local[Axis] = SideCell;
                    Local[Tangent] = T;
                    const uint8 Cell = Tile.GetOccupancy(Local);
                    if ((Cell & SolidCell) && FaceVisible(Cell, SampleNear(Layout, Tile, Local + FIntVector(0, 1, 0))))
                    {
                        FIntVector Across = Tile.Origin + Local * Step + FIntVector(Step / 2);
                        Across[Axis] = Tile.Origin[Axis] + (Sign > 0 ? TileEdge * Step : -1);
                        Across.Y = Tile.Origin.Y + (Y + 1) * Step - 1;
                        const uint8 Other = Layout.Sample(Across);
                        // A real height step already has a side face. Skirts are extra cover only
                        // where both solids have a top edge at this height. Duplicating this
                        // surface under translucent water would accumulate coverage at tile joins.
                        if ((Cell & (SolidCell | WaterCell)) == (Other & (SolidCell | WaterCell))
                            && FaceVisible(Other, Layout.Sample(Across + FIntVector(0, 1, 0))))
                        {
                            const FCellMaterial& Shading = Tile.UniformOccupancy ? Tile.UniformMaterial : Scratch.Shading[CellIndex(Local)];
                            const uint8 Sky = Tile.bUsesAdjacentSky ? Layout.SampleSky(Across + FIntVector(0, 1, 0)) : Shading.Sky;
                            uint8 ReceiverLight = 0;
                            if (bPackBlockLight && !(Shading.Word & MaterialEmissive))
                            {
                                const uint8 Level = Tile.bUsesAdjacentSky
                                    ? FMath::Max(Layout.SampleBlockLight(Across + FIntVector(0, 1, 0)),
                                        Tile.GetRetainedBlockLight(Local, Face)) : Shading.BlockLight;
                                ReceiverLight = QuantizeClipmapBlockLight(Level);
                            }
                            Current = {Shading.Word, Sky, 255, false, Shading.bVegetation,
                                Shading.PackedMaterialId, Shading.PackedTint, ReceiverLight};
                        }
                    }
                }
                if (!(Current == Previous))
                {
                    if (Previous.Sky != NoFace)
                    {
                        Tile.Quads.Add({Previous.Material, uint8(Sign > 0 ? HalfTile : 0),
                            uint8(2 * (Axis == 0 ? Y : Start)), uint8(2 * (Axis == 0 ? Start : Y)),
                            uint8(2 * (Axis == 0 ? Y + 1 : T)), uint8(2 * (Axis == 0 ? T : Y + 1)),
                            uint8(Face), Previous.Sky, 255, true, Previous.bVegetation,
                            Previous.PackedMaterialId, Previous.PackedTint, Previous.BlockLight});
                    }
                    Start = T;
                    Previous = Current;
                }
            }
        }
    }
}

int32 MakeQuads(const FLayout& Layout, FWorkingTile& Tile, FMeshScratch& Scratch, bool bPackBlockLight)
{
    if (!Tile.UniformOccupancy) Scratch.Load(Tile);
    int32 VisibleFaces = 0;
    for (int32 Face = 0; Face < 6; ++Face)
    {
        const int32 Axis = Face / 2;
        const int32 BorderLayer = FaceSign(Face) > 0 ? TileEdge - 1 : 0;
        const FWorkingTile* Neighbor = Axis != 1 || Tile.bAllOpaque ? NeighborAtSide(Layout, Tile, Face) : nullptr;
        const bool bMixedBoundary = Neighbor && Neighbor->Key.Lod < Tile.Key.Lod;
        if (Tile.bAllOpaque && Neighbor && Neighbor->bAllOpaque && !bMixedBoundary) continue;
        for (int32 Layer = Tile.bAllOpaque ? BorderLayer : 0; Layer < (Tile.bAllOpaque ? BorderLayer + 1 : TileEdge); ++Layer)
        {
            if (Layer == BorderLayer && bMixedBoundary)
            {
                const int32 HalfStep = Tile.Key.GetVoxelSize() / 2;
                VisibleFaces += SurfaceSlice(Layout, Tile, Scratch, Face, Layer, 2, [&](const FIntVector& P)
                {
                    return Layout.Sample(Tile.Origin + P * HalfStep + FIntVector(HalfStep / 2));
                }, [&](const FIntVector& P)
                {
                    return Layout.SampleSky(Tile.Origin + P * HalfStep + FIntVector(HalfStep / 2));
                }, [&](const FIntVector& P)
                {
                    return Layout.SampleBlockLight(Tile.Origin + P * HalfStep + FIntVector(HalfStep / 2));
                }, bPackBlockLight);
            }
            else
            {
                VisibleFaces += SurfaceSlice(Layout, Tile, Scratch, Face, Layer, 1, [&](const FIntVector& P)
                {
                    return SampleNear(Layout, Tile, P);
                }, [&](const FIntVector& P)
                {
                    return SampleSkyNear(Layout, Tile, P);
                }, [&](const FIntVector& P)
                {
                    return SampleBlockLightNear(Layout, Tile, P);
                }, bPackBlockLight);
            }
        }
    }
    AddSkirts(Layout, Tile, Scratch, bPackBlockLight);
    return VisibleFaces;
}

struct FLinePoint
{
    FIntVector P;
    uint8 Axis;

    bool SameLine(const FLinePoint& Other) const
    {
        return Axis == Other.Axis && P[UAxis(Axis)] == Other.P[UAxis(Axis)] && P[VAxis(Axis)] == Other.P[VAxis(Axis)];
    }

    bool operator==(const FLinePoint&) const = default;

    bool operator<(const FLinePoint& Other) const
    {
        if (Axis != Other.Axis)
        {
            return Axis < Other.Axis;
        }
        if (P[UAxis(Axis)] != Other.P[UAxis(Axis)])
        {
            return P[UAxis(Axis)] < Other.P[UAxis(Axis)];
        }
        if (P[VAxis(Axis)] != Other.P[VAxis(Axis)])
        {
            return P[VAxis(Axis)] < Other.P[VAxis(Axis)];
        }
        return P[Axis] < Other.P[Axis];
    }
};

FIntVector QuadCorner(const FQuad& Q, int32 Corner)
{
    return FacePosition(Q.Face / 2, Q.Plane, (Corner == 1 || Corner == 2) ? Q.MaxU : Q.MinU,
        Corner >= 2 ? Q.MaxV : Q.MinV);
}

bool LineAtTileBoundary(const FIntVector& P, int32 Axis)
{
    const int32 U = P[UAxis(Axis)], V = P[VAxis(Axis)];
    return U == 0 || U == HalfTile || V == 0 || V == HalfTile;
}

FIntVector ToWorld(const FWorkingTile& Tile, const FIntVector& P)
{
    return Tile.Origin + P * Tile.Key.GetVoxelSize() / 2;
}

void SortPoints(TArray<FLinePoint>& Points)
{
    Points.Sort();
    Points.SetNum(Algo::Unique(Points), EAllowShrinking::No);
}

uint32 LegacyWaterVertexCode(const FWorkingTile& Tile, const FQuad& Q, const FIntVector& P)
{
    const int32 Axis = Q.Face / 2;
    const int32 Step = Tile.Key.GetVoxelSize();
    const int32 High = Axis == 0 ? Q.MaxU : Q.MaxV;
    const int32 Low = Axis == 0 ? Q.MinU : Q.MinV;
    if (Q.WaterTopDrop && (Axis == 1 || P.Y == High)) return Step + Q.WaterTopDrop - 1;
    if (Q.WaterBottomRise && P.Y == Low) return 128u | uint32(2 * Step - Q.WaterBottomRise);
    return 0;
}

uint32 AddVertex(const FWorkingTile& Tile, FMeshBuffers& Mesh, TMap<uint64, uint32>& VertexIndices,
    FIntVector P, const FQuad& Q, uint8 Ao)
{
    const uint32 WaterCode = LegacyWaterVertexCode(Tile, Q, P);
    const uint32 Position = uint32(P.X / 2) | (uint32(P.Y / 2) << 6) | (uint32(P.Z / 2) << 12)
        | (uint32(Q.Face) << 18) | (uint32(Ao) << 21) | (uint32(Q.Sky) << 23)
        | (uint32(P.X & 1) << 27) | (uint32(P.Y & 1) << 28) | (uint32(P.Z & 1) << 29)
        | (Q.bSkirt ? VertexSkirt : 0) | (WaterCode ? VertexSaveWater : 0);
    const uint32 Material = WaterCode ? (Q.Material & 0x00FFFFFFu) | (WaterCode << 24)
        : (Q.Material & ~MaterialOpaque) | (Q.bWaterReceiver ? VertexWaterReceiver : 0u);
    // Include the channel even when a water vertex uses the high byte for its offset.
    const uint64 Key = (uint64(Material) << 32) | Position;
    uint32& Index = VertexIndices.FindOrAdd(Key, MAX_uint32);
    if (Index == MAX_uint32)
    {
        Index = Mesh.VertexWords.Num() / 2;
        Mesh.VertexWords.Add(Position);
        Mesh.VertexWords.Add(Material);
    }
    return Index;
}

template <typename FInsert>
void VisitLinePoints(const TArray<FLinePoint>& Points, FIntVector Low, int32 High, uint8 Axis, const FInsert& Insert)
{
    const FLinePoint Key{Low, Axis};
    for (int32 I = Algo::LowerBound(Points, Key); I < Points.Num() && Points[I].SameLine(Key) && Points[I].P[Axis] < High; ++I)
    {
        if (Points[I].P[Axis] > Low[Axis])
        {
            Insert(Points[I].P[Axis]);
        }
    }
}

using FEdge = TArray<uint32, TInlineAllocator<HalfTile + 1>>;

void SplitEdge(const FWorkingTile& Tile, const TArray<FLinePoint>& LocalPoints, const TArray<FLinePoint>& WorldPoints,
    FMeshBuffers& Mesh, TMap<uint64, uint32>& VertexIndices, const FQuad& Q, const FIntVector& A, const FIntVector& B,
    uint8 AoA, uint8 AoB, FEdge& Edge)
{
    const uint8 Axis = A.X != B.X ? 0 : A.Y != B.Y ? 1 : 2;
    if (Axis == 1 && (Q.WaterTopDrop || Q.WaterBottomRise)) return;
    const int32 Low = FMath::Min(A[Axis], B[Axis]), High = FMath::Max(A[Axis], B[Axis]);
    const int32 Length = High - Low;
    FIntVector LowPoint = A;
    LowPoint[Axis] = Low;
    uint64 Splits = 0;
    VisitLinePoints(LocalPoints, LowPoint, High, Axis, [&](int32 P) { Splits |= 1ull << (P - Low); });
    if (LineAtTileBoundary(A, Axis))
    {
        const int32 Step = Tile.Key.GetVoxelSize();
        const int32 Origin = Tile.Origin[Axis];
        const int32 WorldHigh = Origin + High * Step / 2;
        VisitLinePoints(WorldPoints, ToWorld(Tile, LowPoint), WorldHigh, Axis, [&](int32 P)
        {
            const int32 TwiceDistance = (P - Origin) * 2;
            check(TwiceDistance % Step == 0); // Adjacent clipmap grids differ by at most one level.
            Splits |= 1ull << (TwiceDistance / Step - Low);
        });
    }

    const bool bIncreasing = A[Axis] < B[Axis];
    while (Splits)
    {
        const int32 At = bIncreasing ? FMath::CountTrailingZeros64(Splits) : 63 - FMath::CountLeadingZeros64(Splits);
        Splits &= ~(1ull << At);
        FIntVector P = LowPoint;
        P[Axis] += At;
        const int32 FromA = bIncreasing ? At : Length - At;
        const uint8 Ao = (AoA * (Length - FromA) + AoB * FromA + Length / 2) / Length;
        Edge.Add(AddVertex(Tile, Mesh, VertexIndices, P, Q, Ao));
    }
}

void Triangulate(const FWorkingTile& Tile, const TArray<FLinePoint>& LocalPoints, const TArray<FLinePoint>& WorldPoints,
    const FQuad& Quad, FMeshBuffers& Mesh, TMap<uint64, uint32>& VertexIndices)
{
    FIntVector Corners[4];
    uint8 Ao[4];
    uint32 Starts[4];
    for (int32 I = 0; I < 4; ++I)
    {
        Corners[I] = QuadCorner(Quad, I);
        Ao[I] = (Quad.Ao >> (2 * I)) & 3;
        Starts[I] = AddVertex(Tile, Mesh, VertexIndices, Corners[I], Quad, Ao[I]);
    }

    FEdge Edges[4];
    for (int32 I = 0; I < 4; ++I)
    {
        const int32 J = (I + 1) & 3;
        FEdge& Edge = Edges[I];
        Edge.Add(Starts[I]);
        SplitEdge(Tile, LocalPoints, WorldPoints, Mesh, VertexIndices, Quad, Corners[I], Corners[J], Ao[I], Ao[J], Edge);
        Edge.Add(Starts[J]);
    }

    const auto AddTriangle = [&](uint32 A, uint32 B, uint32 C)
    {
        Mesh.Indices.Add(A);
        Mesh.Indices.Add(FaceSign(Quad.Face) > 0 ? B : C);
        Mesh.Indices.Add(FaceSign(Quad.Face) > 0 ? C : B);
    };
    const auto AddHalf = [&](const FEdge& AB, const FEdge& BC)
    {
        // Split triangle ABC into DBC and ADC, with D the last AB vertex before B.
        // The two fans honor subdivisions along both edges without degenerate triangles.
        const uint32 D = AB[AB.Num() - 2];
        const uint32 C = BC.Last();
        for (int32 I = 0; I + 1 < BC.Num(); ++I)
        {
            AddTriangle(D, BC[I], BC[I + 1]);
        }
        for (int32 I = 0; I + 2 < AB.Num(); ++I)
        {
            AddTriangle(AB[I], AB[I + 1], C);
        }
    };
    const int32 Diagonal = Ao[0] + Ao[2] > Ao[1] + Ao[3] ? 1 : 0;
    AddHalf(Edges[Diagonal], Edges[Diagonal + 1]);
    AddHalf(Edges[Diagonal + 2], Edges[(Diagonal + 3) & 3]);
}

void BuildTileBuffers(const FWorkingTile& Tile, const TArray<FLinePoint>& WorldPoints,
    TArray<FLinePoint>& LocalPoints, TMap<uint64, uint32>& VertexIndices, FTileMesh& Mesh, FBuildStats& Stats)
{
    Mesh.Key = Tile.Key;
    Mesh.Origin = Tile.Origin;
    LocalPoints.Reset();
    VertexIndices.Reset();
    int32 WaterQuads = 0;
    for (const FQuad& Q : Tile.Quads)
    {
        WaterQuads += (Q.Material & MaterialWater) != 0;
        for (int32 Corner = 0; Corner < 4; ++Corner)
        {
            const FIntVector P = QuadCorner(Q, Corner);
            for (uint8 Axis = 0; Axis < 3; ++Axis)
            {
                LocalPoints.Add({P, Axis});
            }
        }
    }
    SortPoints(LocalPoints);

    Mesh.Solid.VertexWords.Reserve((Tile.Quads.Num() - WaterQuads) * 8);
    Mesh.Solid.Indices.Reserve((Tile.Quads.Num() - WaterQuads) * 6);
    Mesh.Water.VertexWords.Reserve(WaterQuads * 8);
    Mesh.Water.Indices.Reserve(WaterQuads * 6);
    for (const FQuad& Q : Tile.Quads)
    {
        FMeshBuffers& Buffer = Q.Material & MaterialWater ? Mesh.Water : Mesh.Solid;
        Triangulate(Tile, LocalPoints, WorldPoints, Q, Buffer, VertexIndices);
        if (!Q.bSkirt)
        {
            Buffer.SurfaceIndexCount = Buffer.Indices.Num();
        }
    }
    ++Stats.NonEmptyTiles;
    FXxHash128Builder MeshHash;
    for (const FMeshBuffers* Buffer : {&Mesh.Solid, &Mesh.Water})
    {
        const int32 Counts[] = {Buffer->VertexWords.Num(), Buffer->Indices.Num()};
        MeshHash.Update(Counts, sizeof(Counts));
        if (!Buffer->Indices.IsEmpty())
        {
            MeshHash.Update(Buffer->VertexWords.GetData(), Buffer->VertexWords.Num() * sizeof(uint32));
            MeshHash.Update(Buffer->Indices.GetData(), Buffer->Indices.Num() * sizeof(uint32));
            for (int32 Index = 0; Index < Buffer->VertexWords.Num(); Index += 2)
            {
                const FIntVector P = DecodePositionInHalfVoxels(Buffer->VertexWords[Index]);
                const float WaterOffset = DecodeLegacySavedWaterOffset(Buffer->VertexWords[Index], Buffer->VertexWords[Index + 1]);
                Mesh.LocalBounds += FVector3f(P.Z * 0.5f, -P.X * 0.5f, P.Y * 0.5f + WaterOffset);
            }
        }
        Stats.Vertices += Buffer->VertexWords.Num() / 2;
        Stats.Triangles += Buffer->Indices.Num() / 3;
        Stats.SkirtTriangles += (Buffer->Indices.Num() - Buffer->SurfaceIndexCount) / 3;
        Stats.BufferBytes += Buffer->GetBufferBytes();
    }
    Mesh.MeshHash = MeshHash.Finalize();
}

uint8 SliceCornerAo(const FQuad& Quad, int32 MinU, int32 MinV, int32 MaxU, int32 MaxV)
{
    if (MinU == Quad.MinU && MinV == Quad.MinV && MaxU == Quad.MaxU && MaxV == Quad.MaxV)
    {
        return Quad.Ao;
    }
    const int32 Width = Quad.MaxU - Quad.MinU;
    const int32 Height = Quad.MaxV - Quad.MinV;
    const int32 Area = Width * Height;
    uint8 Ao = 0;
    for (int32 Corner = 0; Corner < 4; ++Corner)
    {
        const int32 U = ((Corner == 1 || Corner == 2) ? MaxU : MinU) - Quad.MinU;
        const int32 V = (Corner >= 2 ? MaxV : MinV) - Quad.MinV;
        const int32 Low = (Quad.Ao & 3) * (Width - U) + ((Quad.Ao >> 2) & 3) * U;
        const int32 High = (Quad.Ao >> 6) * (Width - U) + ((Quad.Ao >> 4) & 3) * U;
        Ao |= ((Low * (Height - V) + High * V + Area / 2) / Area) << (Corner * 2);
    }
    return Ao;
}

FVector3f PackedLocalPosition(const FIntVector& Position, int32 HalfUnits, float WaterOffset)
{
    const float Scale = HalfUnits * 0.5f;
    return FVector3f(Position.Z * Scale, -Position.X * Scale, Position.Y * Scale + WaterOffset);
}

void BuildPackedTile(const FWorkingTile& Tile, FMeshScratch& Scratch, FTileMesh& Mesh, FBuildStats& Stats,
    bool bUseSaveWaterSurfaces)
{
    const int32 Step = Tile.Key.GetVoxelSize();
    const bool bLowerWater = bUseSaveWaterSurfaces;
    Mesh.Key = Tile.Key;
    Mesh.Origin = Tile.Origin;
    Mesh.Packed = MakeUnique<FPackedTileMesh>();
    FPackedTileMesh& Packed = *Mesh.Packed;
    FBox3f Bounds[2][FMeshScratch::BrickSlots];
    for (auto& Light : Scratch.BrickLight) Light.Reset();
    for (int32 Channel = 0; Channel < 2; ++Channel)
    {
        for (int32 Index = 0; Index < FMeshScratch::BrickSlots; ++Index)
        {
            Scratch.BrickQuads[Channel][Index].Reset();
            Bounds[Channel][Index].Init();
        }
    }
    for (const FQuad& Quad : Tile.Quads)
    {
        const int32 Axis = Quad.Face / 2;
        const int32 Channel = (Quad.Material & MaterialWater) != 0;
        const bool bHalfGrid = ((Quad.MinU | Quad.MinV | Quad.MaxU | Quad.MaxV) & 1) != 0;
        check(!bHalfGrid || Step >= 2);
        check(!Quad.bWaterReceiver || (!Channel && !bHalfGrid && Step == 1));
        check(Quad.BlockLight < 16 || Step == 1); // LOD0 gradients always fit one brick.
        const int32 Units = bHalfGrid ? 1 : 2;
        const int32 Plane = Quad.Plane / Units;
        const int32 Owner = Plane - (FaceSign(Quad.Face) > 0);
        const bool bSavedWater = Channel && bLowerWater;
        uint16 Material = Quad.PackedMaterialId != 0xFFFF
            ? Quad.PackedMaterialId : GetPackedClipmapMaterialId(Quad.Material, Quad.bVegetation);
        const uint16 Tint = Quad.PackedMaterialId != 0xFFFF
            ? Quad.PackedTint : GetPackedClipmapBiomeTint(Quad.Material);
        const float HighOffset = SavedWaterOffsetBlocks(Quad.WaterTopDrop, 0) / Step;
        const float LowOffset = Axis == 1 ? HighOffset : SavedWaterOffsetBlocks(0, Quad.WaterBottomRise) / Step;
        if (bSavedWater)
        {
            check(Quad.WaterTopDrop <= 16 && Quad.WaterBottomRise <= 16);
            // Water uses the six albedo bits and its own material bank. The two
            // low roughness bits carry the high bits of the side's bottom rise.
            Material = (Material & 63u) | (PackedWater << 9) | (uint16(Quad.WaterBottomRise >> 3) << 6);
        }
        for (int32 V = Quad.MinV / Units; V < Quad.MaxV / Units;)
        {
            const int32 EndV = FMath::Min(int32(Quad.MaxV) / Units, AlignDown(V, TileEdge) + TileEdge);
            for (int32 U = Quad.MinU / Units; U < Quad.MaxU / Units;)
            {
                const int32 EndU = FMath::Min(int32(Quad.MaxU) / Units, AlignDown(U, TileEdge) + TileEdge);
                const FIntVector Position = FacePosition(Axis, Owner, U, V);
                const FIntVector Grid = Position / TileEdge;
                const int32 Index = Quad.bWaterReceiver ? FMeshScratch::WaterReceiverBrick
                    : bHalfGrid ? 1 + Grid.X + 2 * Grid.Y + 4 * Grid.Z : 0;
                check(Index >= 0 && Index < FMeshScratch::BrickSlots);
                const uint8 Ao = bSavedWater ? Quad.WaterTopDrop | ((Quad.WaterBottomRise & 7u) << 5)
                    : SliceCornerAo(Quad, U * Units, V * Units, EndU * Units, EndV * Units);
                Scratch.BrickQuads[Channel][Index].Add(FPackedClipmapQuad::Pack(Position - Grid * TileEdge,
                    EndU - U, EndV - V, EFace(Quad.Face), Quad.Sky, Material, Tint, Ao));
                if (Channel == 0)
                {
                    auto& Light = Scratch.BrickLight[Index];
                    if (Quad.BlockLight && Light.IsEmpty())
                        Light.AddZeroed(Scratch.BrickQuads[0][Index].Num() - 1);
                    if (Quad.BlockLight || !Light.IsEmpty()) Light.Add(Quad.BlockLight);
                }
                FBox3f& Box = Bounds[Channel][Index];
                Box += PackedLocalPosition(FacePosition(Axis, Plane, U, V), Units, LowOffset);
                Box += PackedLocalPosition(FacePosition(Axis, Plane, EndU, EndV), Units, HighOffset);
                Stats.SkirtTriangles += Quad.bSkirt ? 2 : 0;
                U = EndU;
            }
            V = EndV;
        }
    }

    int32 QuadCount = 0, BrickCount = 0;
    for (const auto& Channel : Scratch.BrickQuads)
    {
        for (const auto& Quads : Channel)
        {
            QuadCount += Quads.Num();
            BrickCount += !Quads.IsEmpty();
        }
    }
    Packed.Quads.Reserve(QuadCount);
    Packed.Bricks.Reserve(BrickCount);
    FXxHash128Builder Hash;
    for (int32 Channel = 0; Channel < 2; ++Channel)
    {
        for (int32 Index = 0; Index < FMeshScratch::BrickSlots; ++Index)
        {
            const auto& Quads = Scratch.BrickQuads[Channel][Index];
            if (Quads.IsEmpty()) continue;
            const bool bWaterReceiver = Index == FMeshScratch::WaterReceiverBrick;
            const bool bHalfGrid = Index > 0 && !bWaterReceiver;
            const int32 Grid = bHalfGrid ? Index - 1 : 0;
            const int32 Size = bHalfGrid ? Step / 2 : Step;
            FPackedClipmapBrick& Brick = Packed.Bricks.AddDefaulted_GetRef();
            Brick.Gpu = {Tile.Origin + FIntVector(Grid & 1, (Grid >> 1) & 1, Grid >> 2) * (TileEdge * Size),
                Channel && bLowerWater ? -Size : Size};
            Brick.LocalBounds = Bounds[Channel][Index];
            Brick.FirstQuad = Packed.Quads.Num();
            Brick.QuadCount = Quads.Num();
            Brick.Channel = EChannel(Channel);
            Brick.bWaterReceiver = bWaterReceiver;
            Mesh.LocalBounds += Brick.LocalBounds;
            Packed.Quads.Append(Quads);
            if (Channel == 0 && !Scratch.BrickLight[Index].IsEmpty())
            {
                check(Scratch.BrickLight[Index].Num() == Brick.QuadCount);
                Brick.LightWordOffset = PackClipmapBlockLight(Packed.BlockLightWords, Brick.FirstQuad, Scratch.BrickLight[Index]);
            }
            Hash.Update(&Brick.LightWordOffset, sizeof(Brick.LightWordOffset));
            Hash.Update(&Brick.Gpu, sizeof(Brick.Gpu));
            Hash.Update(&Brick.QuadCount, sizeof(Brick.QuadCount));
            Hash.Update(&Brick.Channel, sizeof(Brick.Channel));
            Hash.Update(&Brick.bWaterReceiver, sizeof(Brick.bWaterReceiver));
        }
    }
    Hash.Update(Packed.Quads.GetData(), Packed.GetQuadBytes());
    if (!Packed.BlockLightWords.IsEmpty())
        Hash.Update(Packed.BlockLightWords.GetData(), Packed.GetBlockLightBytes());
    Mesh.MeshHash = Hash.Finalize();
    ++Stats.NonEmptyTiles;
    Stats.PackedSubBricks += BrickCount;
    Stats.PackedQuads += QuadCount;
    Stats.Vertices += 4ll * QuadCount;
    Stats.Triangles += 2ll * QuadCount;
    Stats.BufferBytes += Packed.GetGpuBytes();
}
}

bool MeshTile(const FLayout& Layout, FWorkingTile& Tile, FMeshScratch& Scratch, FBuildMemoryTracker& Memory)
{
    if (Tile.Cells.IsEmpty() && !Tile.UniformOccupancy) return true;
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_MakeGreedyQuads);
    const bool bPacked = Memory.Result.Settings.Backend == EClipmapBackend::PackedArena;
    Memory.Result.Stats.UnmergedSurfaceTriangles += 2ll * MakeQuads(Layout, Tile, Scratch, bPacked);
    if (bPacked && !Tile.Quads.IsEmpty())
    {
        FBuildResult& Result = Memory.Result;
        FTileMesh& Mesh = Result.Tiles.AddDefaulted_GetRef();
        BuildPackedTile(Tile, Scratch, Mesh, Result.Stats, Layout.bUseSaveWaterSurfaces);
        Memory.Bytes.ResultMetadataBytes = int64(Result.Tiles.GetAllocatedSize())
            + Result.Stats.NonEmptyTiles * int64(sizeof(FPackedTileMesh));
        Memory.Bytes.ResultBufferBytes += Mesh.Packed->GetAllocatedSize();
        if (Result.Settings.bLimitLayoutMemory && Result.Stats.PackedSubBricks > Result.Settings.CandidateTileLimit)
        {
            Result.FallbackFlags |= ELodFallbackFlags::TileCapExceeded;
        }
    }
    Memory.Bytes.MeshingScratchBytes = Scratch.GetAllocatedSize();
    Memory.Bytes.QuadBytes += Tile.Quads.GetAllocatedSize();
    const bool bWithinBudget = Memory.Record();
    Memory.Bytes.TileMaterialBytes -= Tile.Cells.GetAllocatedSize();
    Tile.Cells.Empty();
    if (Memory.Result.Settings.Backend == EClipmapBackend::PackedArena)
    {
        Memory.Bytes.QuadBytes -= Tile.Quads.GetAllocatedSize();
        Tile.Quads.Empty();
    }
    return bWithinBudget && !EnumHasAnyFlags(Memory.Result.FallbackFlags, ELodFallbackFlags::TileCapExceeded);
}

bool BuildMeshes(FLayout& Layout, FBuildMemoryTracker& Memory, const FBuildCancellation& Cancellation)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StitchAndPack);
    if (Memory.Result.Settings.Backend == EClipmapBackend::PackedArena)
    {
        Memory.Result.Stats.AllocatedMeshBytes = Memory.Bytes.GetResultBytes();
        return !Cancellation.IsCancelled() && Memory.Record();
    }
    TArray<FLinePoint> WorldPoints;
    TArray<FLinePoint> LocalPoints;
    int32 MeshCount = 0;
    for (const FWorkingTile& Tile : Layout.Tiles)
    {
        if (Cancellation.IsCancelled()) return false;
        if (Tile.Quads.IsEmpty()) continue;
        ++MeshCount;
        LocalPoints.Reset();
        for (const FQuad& Q : Tile.Quads)
        {
            for (int32 Corner = 0; Corner < 4; ++Corner)
            {
                const FIntVector P = QuadCorner(Q, Corner);
                for (uint8 Axis = 0; Axis < 3; ++Axis)
                {
                    if (LineAtTileBoundary(P, Axis))
                    {
                        LocalPoints.Add({ToWorld(Tile, P), Axis});
                    }
                }
            }
        }
        SortPoints(LocalPoints);
        WorldPoints.Append(LocalPoints);
        Memory.Bytes.MeshingScratchBytes = LocalPoints.GetAllocatedSize();
        Memory.Bytes.SeamBytes = WorldPoints.GetAllocatedSize();
        if (!Memory.Record()) return false;
    }
    SortPoints(WorldPoints);
    WorldPoints.Shrink();
    Memory.Bytes.SeamBytes = WorldPoints.GetAllocatedSize();

    TMap<uint64, uint32> VertexIndices;
    FBuildResult& Result = Memory.Result;
    Result.Tiles.Reserve(MeshCount);
    Memory.Bytes.ResultMetadataBytes = Result.Tiles.GetAllocatedSize();
    if (!Memory.Record()) return false;
    for (FWorkingTile& Tile : Layout.Tiles)
    {
        if (Cancellation.IsCancelled()) return false;
        if (Tile.Quads.IsEmpty()) continue;
        FTileMesh& Mesh = Result.Tiles.AddDefaulted_GetRef();
        BuildTileBuffers(Tile, WorldPoints, LocalPoints, VertexIndices, Mesh, Result.Stats);
        Memory.Bytes.MeshingScratchBytes = int64(LocalPoints.GetAllocatedSize()) + VertexIndices.GetAllocatedSize();
        for (const FMeshBuffers* Buffer : {&Mesh.Solid, &Mesh.Water})
        {
            Memory.Bytes.ResultBufferBytes += Buffer->VertexWords.GetAllocatedSize() + Buffer->Indices.GetAllocatedSize();
        }
        if (!Memory.Record()) return false;
        Memory.Bytes.QuadBytes -= Tile.Quads.GetAllocatedSize();
        Tile.Quads.Empty();
        for (FMeshBuffers* Buffer : {&Mesh.Solid, &Mesh.Water})
        {
            const int64 Before = Buffer->VertexWords.GetAllocatedSize() + Buffer->Indices.GetAllocatedSize();
            Buffer->VertexWords.Shrink();
            Buffer->Indices.Shrink();
            Memory.Bytes.ResultBufferBytes += int64(Buffer->VertexWords.GetAllocatedSize() + Buffer->Indices.GetAllocatedSize()) - Before;
        }
    }
    Result.Stats.AllocatedMeshBytes = Memory.Bytes.GetResultBytes();
    return true;
}
}
