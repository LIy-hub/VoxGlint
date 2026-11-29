#include "ClipmapBuild.h"

#include "Algo/BinarySearch.h"
#include "Algo/Unique.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace MinecraftVoxelClipmap
{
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

struct FMaskVoxel
{
    uint32 Material;
    uint8 Sky;
    uint8 Ao;
    bool bAgainstWater = false;

    bool operator==(const FMaskVoxel& Other) const
    {
        return Sky == Other.Sky && Ao == Other.Ao && Material == Other.Material && bAgainstWater == Other.bAgainstWater;
    }
};

struct FMeshScratch
{
    TArray<FCellMaterial> Shading;
    TArray<FMaskVoxel> Mask;

    void Load(const FWorkingTile& Tile)
    {
        Shading.SetNumUninitialized(TileCells, EAllowShrinking::No);
        for (const FCellMaterial& Material : Tile.Cells)
        {
            Shading[Material.Index] = Material;
        }
    }
};

uint8 SampleNear(const FLayout& Layout, const FWorkingTile& Tile, const FIntVector& Local)
{
    if (uint32(Local.X) < TileEdge && uint32(Local.Y) < TileEdge && uint32(Local.Z) < TileEdge)
    {
        return Tile.GetOccupancy(Local);
    }
    const int32 Step = Tile.Key.GetVoxelSize();
    return Layout.Sample(Tile.Origin + Local * Step + FIntVector(Step / 2));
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

void Greedy(TArray<FMaskVoxel>& Mask, int32 Edge, int32 HalfStep, int32 HalfPlane, int32 Face, TArray<FQuad>& Out)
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
            int32 Width = 1, Height = 1;
            if (A == B && C == D)
            {
                while (U + Width < Edge && Mask[Start + Width] == Key)
                {
                    ++Width;
                }
            }
            if (A == D && B == C)
            {
                for (; V + Height < Edge; ++Height)
                {
                    int32 Column = 0;
                    while (Column < Width && Mask[Start + Height * Edge + Column] == Key)
                    {
                        ++Column;
                    }
                    if (Column < Width)
                    {
                        break;
                    }
                }
            }

            Out.Add({Key.Material, uint8(HalfPlane), uint8(U * HalfStep), uint8(V * HalfStep),
                uint8((U + Width) * HalfStep), uint8((V + Height) * HalfStep), uint8(Face), Key.Sky, Key.Ao, false});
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

template <typename FSample>
int32 SurfaceSlice(FWorkingTile& Tile, FMeshScratch& Scratch, int32 Face, int32 Layer, int32 Subdiv, const FSample& Sample)
{
    const int32 Axis = Face / 2;
    const int32 Sign = FaceSign(Face);
    const int32 Edge = TileEdge * Subdiv;
    const int32 HalfPlane = (Layer + (Sign > 0 ? 1 : 0)) * 2;
    const int32 NeighborPlane = Sign > 0 ? (Layer + 1) * Subdiv : Layer * Subdiv - 1;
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
            const uint8 Neighbor = Sample(FacePosition(Axis, NeighborPlane, U, V));
            if (FaceVisible(Cell, Neighbor))
            {
                ++VisibleFaces;
                const FCellMaterial& Shading = Scratch.Shading[CellIndex(Local)];
                // Preserve the shore contour as a quad edge where water meets a solid face.
                Mask = {Shading.Word, Shading.Sky, FaceAo(Axis, NeighborPlane, U, V, Sample), (Neighbor & WaterCell) != 0};
            }
        }
    }
    Greedy(Scratch.Mask, Edge, 2 / Subdiv, HalfPlane, Face, Tile.Quads);
    return VisibleFaces;
}

const FWorkingTile* NeighborAtSide(const FLayout& Layout, const FWorkingTile& Tile, int32 Face)
{
    const int32 Axis = Face / 2;
    const int32 Span = TileEdge * Tile.Key.GetVoxelSize();
    FIntVector P = Tile.Origin + FIntVector(Span / 2);
    P.Y = FMath::Min(P.Y, MaxBlockY - 1);
    P[Axis] = Tile.Origin[Axis] + (FaceSign(Face) > 0 ? Span : -1);
    return Layout.FindTile(P);
}

void AddSkirts(const FLayout& Layout, FWorkingTile& Tile, const FMeshScratch& Scratch)
{
    const int32 Step = Tile.Key.GetVoxelSize();
    for (int32 Face : {0, 1, 4, 5})
    {
        const int32 Axis = Face / 2;
        const int32 Sign = FaceSign(Face);
        const FWorkingTile* Neighbor = NeighborAtSide(Layout, Tile, Face);
        if (!Neighbor || Neighbor->Key.Lod < Tile.Key.Lod || (Neighbor->Key.Lod == Tile.Key.Lod && Sign < 0))
        {
            continue; // One skirt per shared segment. The finer tile owns mixed-LOD skirts.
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
                            const FCellMaterial& Shading = Scratch.Shading[CellIndex(Local)];
                            Current = {Shading.Word, Shading.Sky, 255};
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
                            uint8(Face), Previous.Sky, 255, true});
                    }
                    Start = T;
                    Previous = Current;
                }
            }
        }
    }
}

int32 MakeQuads(const FLayout& Layout, FWorkingTile& Tile, FMeshScratch& Scratch)
{
    Scratch.Load(Tile);
    int32 VisibleFaces = 0;
    for (int32 Face = 0; Face < 6; ++Face)
    {
        const int32 Axis = Face / 2;
        const int32 BorderLayer = FaceSign(Face) > 0 ? TileEdge - 1 : 0;
        const FWorkingTile* Neighbor = Axis == 1 ? nullptr : NeighborAtSide(Layout, Tile, Face);
        const bool bMixedBoundary = Neighbor && Neighbor->Key.Lod < Tile.Key.Lod;
        for (int32 Layer = 0; Layer < TileEdge; ++Layer)
        {
            if (Layer == BorderLayer && bMixedBoundary)
            {
                const int32 HalfStep = Tile.Key.GetVoxelSize() / 2;
                VisibleFaces += SurfaceSlice(Tile, Scratch, Face, Layer, 2, [&](const FIntVector& P)
                {
                    return Layout.Sample(Tile.Origin + P * HalfStep + FIntVector(HalfStep / 2));
                });
            }
            else
            {
                VisibleFaces += SurfaceSlice(Tile, Scratch, Face, Layer, 1, [&](const FIntVector& P)
                {
                    return SampleNear(Layout, Tile, P);
                });
            }
        }
    }
    AddSkirts(Layout, Tile, Scratch);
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

uint32 AddVertex(FMeshBuffers& Mesh, TMap<uint64, uint32>& VertexIndices, FIntVector P, const FQuad& Q, uint8 Ao)
{
    const uint32 Position = uint32(P.X / 2) | (uint32(P.Y / 2) << 6) | (uint32(P.Z / 2) << 12)
        | (uint32(Q.Face) << 18) | (uint32(Ao) << 21) | (uint32(Q.Sky) << 23)
        | (uint32(P.X & 1) << 27) | (uint32(P.Y & 1) << 28) | (uint32(P.Z & 1) << 29)
        | (Q.bSkirt ? VertexSkirt : 0);
    // The water bit separates the two index spaces. All lighting and seam attributes stay bit-exact.
    const uint64 Key = (uint64(Q.Material) << 32) | Position;
    uint32& Index = VertexIndices.FindOrAdd(Key, MAX_uint32);
    if (Index == MAX_uint32)
    {
        Index = Mesh.VertexWords.Num() / 2;
        Mesh.VertexWords.Add(Position);
        Mesh.VertexWords.Add(Q.Material);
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
        Edge.Add(AddVertex(Mesh, VertexIndices, P, Q, Ao));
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
        Starts[I] = AddVertex(Mesh, VertexIndices, Corners[I], Quad, Ao[I]);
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
    TArray<FLinePoint>& LocalPoints, TMap<uint64, uint32>& VertexIndices, FTileMesh& Mesh, FBuildStats& Stats,
    bool bUseSaveWaterSurfaces)
{
    Mesh.Key = Tile.Key;
    Mesh.Origin = Tile.Origin;
    if (Tile.Quads.IsEmpty())
    {
        return;
    }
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
    if (bUseSaveWaterSurfaces && Tile.Key.Lod == 0)
    {
        for (int32 Index = 0; Index < Mesh.Water.VertexWords.Num(); Index += 2)
        {
            Mesh.Water.VertexWords[Index] |= VertexSaveWater;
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
                const float WaterOffset = (Buffer->VertexWords[Index] & VertexSaveWater) != 0 ? 1.0f / 9.0f : 0.0f;
                Mesh.LocalBounds += FVector3f(P.Z * 0.5f, -P.X * 0.5f, P.Y * 0.5f - WaterOffset);
            }
        }
        Stats.Vertices += Buffer->VertexWords.Num() / 2;
        Stats.Triangles += Buffer->Indices.Num() / 3;
        Stats.SkirtTriangles += (Buffer->Indices.Num() - Buffer->SurfaceIndexCount) / 3;
        Stats.BufferBytes += Buffer->GetBufferBytes();
        Stats.AllocatedMeshBytes += Buffer->VertexWords.GetAllocatedSize() + Buffer->Indices.GetAllocatedSize();
    }
    Mesh.MeshHash = MeshHash.Finalize();
}
}

bool BuildMeshes(FLayout& Layout, FBuildResult& Result, const FBuildCancellation& Cancellation)
{
    TArray<FLinePoint> WorldPoints;
    const int64 BufferLimit = Result.Settings.bLimitLayoutMemory ? LayoutBufferLimitBytes : MAX_int64;
    int64 QuadBytes = 0;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_MakeGreedyQuads);
        FMeshScratch Scratch;
        for (FWorkingTile& Tile : Layout.Tiles)
        {
            if (Cancellation.IsCancelled())
            {
                return false;
            }
            if (Tile.Cells.IsEmpty())
            {
                continue;
            }
            Result.Stats.UnmergedSurfaceTriangles += 2ll * MakeQuads(Layout, Tile, Scratch);
            Tile.Cells.Empty();
            QuadBytes += int64(Tile.Quads.GetAllocatedSize());
            for (const FQuad& Q : Tile.Quads)
            {
                for (int32 Corner = 0; Corner < 4; ++Corner)
                {
                    const FIntVector P = QuadCorner(Q, Corner);
                    for (uint8 Axis = 0; Axis < 3; ++Axis)
                    {
                        if (LineAtTileBoundary(P, Axis))
                        {
                            WorldPoints.Add({ToWorld(Tile, P), Axis});
                        }
                    }
                }
            }
            if (QuadBytes + int64(WorldPoints.GetAllocatedSize()) > BufferLimit)
            {
                Result.bMemoryBudgetExceeded = true;
                return false;
            }
        }
    }
    for (FWorkingTile& Tile : Layout.Tiles)
    {
        Tile.Occupancy.Empty();
    }

    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StitchAndPack);
    SortPoints(WorldPoints);
    TArray<FLinePoint> LocalPoints;
    TMap<uint64, uint32> VertexIndices;
    Result.Tiles.Reserve(Layout.Tiles.Num());
    for (FWorkingTile& Tile : Layout.Tiles)
    {
        if (Cancellation.IsCancelled())
        {
            return false;
        }
        BuildTileBuffers(Tile, WorldPoints, LocalPoints, VertexIndices, Result.Tiles.AddDefaulted_GetRef(), Result.Stats,
            Layout.bUseSaveWaterSurfaces);
        QuadBytes -= int64(Tile.Quads.GetAllocatedSize());
        Tile.Quads.Empty();
        if (Result.Stats.AllocatedMeshBytes + QuadBytes + int64(WorldPoints.GetAllocatedSize()) > BufferLimit)
        {
            Result.bMemoryBudgetExceeded = true;
            return false;
        }
    }
    Result.Stats.TileCount = Result.Tiles.Num();
    Result.Stats.AllocatedMeshBytes += Result.Tiles.GetAllocatedSize();
    return true;
}
}
