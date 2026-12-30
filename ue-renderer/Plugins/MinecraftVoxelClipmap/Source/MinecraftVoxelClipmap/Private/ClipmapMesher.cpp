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

// Octants use X + 2*Z + 4*Y. The masks are in EFace order.
constexpr uint8 CanopySide[] = {0xaa, 0x55, 0xf0, 0x0f, 0xcc, 0x33};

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

uint8 SliceCornerAo(const FQuad& Quad, int32 MinU, int32 MinV, int32 MaxU, int32 MaxV);

// Keep the same coarse greedy partition before cutting holes. Making a
// hole in the input mask instead can change the rest of the entire slice.
// N holes split a rectangle into at most N+1 uncut row bands and 2N
// runs in cut rows. All pieces stay on the full grid.
void ExcludeCanopyCells(TArray<FQuad>& Out, const FQuad& Quad, const uint32* CutRows)
{
    static_assert(TileEdge == 32);
    const int32 X0 = Quad.MinU / 2, X1 = Quad.MaxU / 2;
    const int32 Y0 = Quad.MinV / 2, Y1 = Quad.MaxV / 2;
    const uint32 Columns = (~0u << X0) & (~0u >> (TileEdge - X1));
    const auto Add = [&](int32 Left, int32 Top, int32 Right, int32 Bottom)
    {
        if (Left == Right || Top == Bottom) return;
        FQuad& Piece = Out.Add_GetRef(Quad);
        Piece.MinU = uint8(2 * Left);
        Piece.MinV = uint8(2 * Top);
        Piece.MaxU = uint8(2 * Right);
        Piece.MaxV = uint8(2 * Bottom);
        Piece.Ao = SliceCornerAo(Quad, Piece.MinU, Piece.MinV, Piece.MaxU, Piece.MaxV);
    };
    int32 Start = Y0;
    for (int32 Y = Y0; Y < Y1; ++Y)
    {
        uint32 Holes = CutRows[Y] & Columns;
        if (!Holes) continue;
        Add(X0, Start, X1, Y);
        int32 X = X0;
        do
        {
            const int32 At = FMath::CountTrailingZeros(Holes);
            Add(X, Y, At, Y + 1);
            X = At + 1;
            Holes &= Holes - 1;
        } while (Holes);
        Add(X, Y, X1, Y + 1);
        Start = Y + 1;
    }
    if (Start == Y0) Out.Add(Quad);
    else Add(X0, Start, X1, Y1);
}

void Greedy(TArray<FMaskVoxel>& Mask, int32 Edge, int32 HalfStep, int32 HalfPlane, int32 Face,
    bool bAllowLightGradient, TArray<FQuad>& Out, const uint32* CutRows)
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
            const FQuad Quad{Key.Material, uint8(HalfPlane), uint8(U * HalfStep), uint8(V * HalfStep),
                uint8((U + Width) * HalfStep), uint8((V + Height) * HalfStep), uint8(Face), Key.Sky, Key.Ao, false,
                Key.bVegetation, Key.PackedMaterialId, Key.PackedTint, Light, Key.WaterTopDrop, Key.WaterBottomRise,
                Key.bWaterReceiver};
            if (CutRows) ExcludeCanopyCells(Out, Quad, CutRows);
            else Out.Add(Quad);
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

// A face covers four octants. Number them in the same U,V order on
// either side of a shared plane. The occupied half along a ray owns
// the inset face only if the half in front of it was removed.
uint8 CanopyQuarters(uint8 Octants, int32 Face)
{
    const int32 Axis = Face / 2;
    const uint8 U = CanopySide[2 * UAxis(Axis)], V = CanopySide[2 * VAxis(Axis)];
    const uint8 M = Octants & CanopySide[Face];
    return uint8(int32((M & ~U & ~V) != 0) | (int32((M & U & ~V) != 0) << 1)
        | (int32((M & ~U & V) != 0) << 2) | (int32((M & U & V) != 0) << 3));
}

// Emit a rectangle, or the two maximal strips of an L or diagonal.
// No separate half-cell mesh, interior faces or extra vertex fields.
int32 EmitCanopyPatch(TArray<FQuad>& Quads, const FQuad& Base, uint8 Bits, int32 Plane)
{
    if (!Bits) return 0;
    const auto Add = [&](int32 Left, int32 Top, int32 Right, int32 Bottom)
    {
        FQuad& Q = Quads.Add_GetRef(Base);
        Q.Plane = uint8(Plane);
        Q.MinU = Base.MinU + Left;
        Q.MinV = Base.MinV + Top;
        Q.MaxU = Base.MinU + Right;
        Q.MaxV = Base.MinV + Bottom;
        if (Base.Ao != 255) Q.Ao = SliceCornerAo(Base, Q.MinU, Q.MinV, Q.MaxU, Q.MaxV);
    };
    const uint8 Low = Bits & 3, High = Bits >> 2;
    if (Low == High || !Low || !High)
    {
        Add(!(Bits & 5), !Low, 1 + int32((Bits & 10) != 0), 1 + int32(High != 0));
        return 1;
    }
    Add(!(Low & 1), 0, 1 + (Low >> 1), 1);
    Add(!(High & 1), 1, 1 + (High >> 1), 2);
    return 2;
}

int32 EmitCanopyFace(TArray<FQuad>& Quads, const FQuad& Base, uint8 Trim, bool bOpen)
{
    const uint8 Removed = CanopyQuarters(Trim, Base.Face);
    const uint8 Inset = Removed & ~CanopyQuarters(Trim, Base.Face ^ 1);
    const int32 Count = bOpen ? EmitCanopyPatch(Quads, Base, 15 ^ Removed, Base.Plane) : 0;
    return Count + EmitCanopyPatch(Quads, Base, Inset, Base.Plane - FaceSign(Base.Face));
}

// Group only equal, vertically continuous pieces of measured L1 wood.
// Each column remains inside its page. A strip may keep one complete
// side attached to a branch or another strip across the coarse grid.
struct FTrunkRuns
{
    static constexpr int32 Budget = 32, Stride = TileEdge * TileEdge;
    struct FRun
    {
        uint16 Start;
        uint8 Length, Rank;
    };
    FRun Best[Budget / 2];
    int32 Count = 0;

    static bool MatchesLeaves(uint16 LogId, uint16 LeafId)
    {
        const auto Log = MinecraftAnvil::GetCanonicalBlockVisualKey(CanonicalVisualIndexFromMaterialId(LogId));
        const auto Leaf = MinecraftAnvil::GetCanonicalBlockVisualKey(CanonicalVisualIndexFromMaterialId(LeafId));
        return Log.EndsWith("_log") && Leaf.EndsWith("_leaves") && Leaf.Left(Leaf.Len() - 7) == Log.Left(Log.Len() - 4);
    }

    void Consider(const FWorkingTile& Tile, const FMeshScratch& Scratch, const FCellMaterial& Cell, FIntVector P)
    {
        const uint8 Wood = Cell.LogOctants();
        const uint8 Cross = Wood & 15;
        if ((Cell.Shape & FCellMaterial::Mixed) || Cross != Wood >> 4 ||
            !(Cross == 1 || Cross == 2 || Cross == 4 || Cross == 8 || Cross == 3 || Cross == 5 || Cross == 10 || Cross == 12))
            return;
        const auto& Shading = Scratch.Shading;
        const auto& Grid = Tile.Occupancy;
        const uint16 Id = Cell.PackedMaterialId;
        const auto Safe = [&](int32 I)
        {
            if (!(Grid[I] & SolidCell) || Shading[I].PackedMaterialId != Id || Shading[I].Shape != Cell.Shape)
                return false;
            if (((Grid[I + 1] & 7) && Wood != 0xaa) || ((Grid[I - 1] & 7) && Wood != 0x55)
                || ((Grid[I + TileEdge] & 7) && Wood != 0xcc) || ((Grid[I - TileEdge] & 7) && Wood != 0x33))
                return false;
            for (int32 Y = -1; Y <= 1; ++Y)
            for (int32 Z = -1; Z <= 1; ++Z)
            for (int32 X = -1; X <= 1; ++X)
            {
                const int32 J = I + Stride * Y + TileEdge * Z + X;
                if ((Grid[J] & WaterCell) || ((Grid[J] & SolidCell) && !Shading[J].LeafOctants()
                    && (!Shading[J].LogOctants() || Shading[J].PackedMaterialId != Id))) return false;
                if (Tile.Lighting && ((!Tile.Lighting->Faces.IsEmpty() && Tile.Lighting->Faces[J])
                    || (!Tile.Lighting->Nibbles.IsEmpty()
                        && ((Tile.Lighting->Nibbles[J / 2] >> ((J & 1) * 4)) & 15)))) return false;
            }
            return true;
        };
        // Visit the beginning of each maximal safe run once. At a
        // junction the opposing subcells must really touch. A leaf
        // without an explicit child pattern cannot prove that contact.
        const int32 First = Cell.Index;
        if ((P.Y > 1 && Safe(First - Stride)) || !Safe(First)) return;
        int32 Length = 1;
        while (P.Y + Length < TileEdge - 1 && Safe(First + Length * Stride)) ++Length;
        if (Length < 2) return;
        const auto Joins = [&](int32 I, bool bBelow)
        {
            if (!(Grid[I] & SolidCell)) return false;
            const FCellMaterial& End = Shading[I];
            const uint8 Leaf = End.LeafOctants();
            if (End.PackedMaterialId != Id && (!Leaf || Leaf == 255 || !MatchesLeaves(Id, End.PackedMaterialId)))
                return false;
            const uint8 Occupied = Leaf ? Leaf : End.LogOctants();
            return (Occupied & Wood & (bBelow ? 0xf0 : 0x0f)) != 0;
        };
        if (!Joins(First - Stride, true) || !Joins(First + Length * Stride, false)) return;

        // A bare log ID also occurs in buildings. Require a nearby crown
        // of the same species in addition to the local material guard.
        int32 Leaves = 0;
        const int32 Top = P.Y + Length - 1;
        for (int32 Y = Top; Y < FMath::Min(TileEdge, Top + 6) && Leaves < 2; ++Y)
        for (int32 Z = FMath::Max(0, P.Z - 2); Z <= FMath::Min(TileEdge - 1, P.Z + 2) && Leaves < 2; ++Z)
        for (int32 X = FMath::Max(0, P.X - 2); X <= FMath::Min(TileEdge - 1, P.X + 2); ++X)
        {
            const int32 I = Y * Stride + Z * TileEdge + X;
            if ((Grid[I] & SolidCell) && Shading[I].LeafOctants()
                && MatchesLeaves(Id, Shading[I].PackedMaterialId) && ++Leaves == 2) break;
        }
        if (Leaves < 2) return;

        // Stable local order breaks ties. Reserve whole runs, longest
        // first, with a preference for wide trunks at equal height.
        const uint8 Rank = uint8(Length * 2 + int32((Cross & (Cross - 1)) != 0));
        int32 At = Count;
        while (At && Best[At - 1].Rank < Rank) --At;
        if (At >= Budget / 2) return;
        Count = FMath::Min(Count + 1, Budget / 2);
        for (int32 I = Count - 1; I > At; --I) Best[I] = Best[I - 1];
        Best[At] = {Cell.Index, uint8(Length), Rank};
    }
};

// The smallest box containing all sampled leaves and logs restores
// thin crowns, their true height and full gaps between separate trees.
// For shapes spanning all axes, use an empty edge instead. Both forms
// are connected supersets of the source and are closed on every side.
int32 PrepareCanopyEdges(FWorkingTile& Tile, FMeshScratch& Scratch)
{
    struct FEdgePick
    {
        uint16 Index;
        uint8 Trim, Rank;
        int32 Column() const { return Index % (TileEdge * TileEdge); }
    };
    // Guarantee each eligible 2x2 group one edge. Reuse empty groups'
    // slots for a second, distinct column. A page still has at most
    // 225 cuts. A box changes up to six exterior faces (one patch each)
    // and an edge changes four (eight patches). Each touched coarse
    // face can add three splits. A hidden face instead needs at most
    // two caps and one inset. Both shapes thus add <=24 quads each,
    // including indirect greedy fragmentation and sub-brick packing.
    constexpr int32 Group = 2, Groups = (TileEdge - 2) / Group;
    constexpr int32 Limit = Groups * Groups;
    static_assert(Groups * Group == TileEdge - 2 && Limit <= 255);
    FEdgePick Picks[Limit + FTrunkRuns::Budget]{}, Runners[Limit]{};
    FTrunkRuns Trunks;
    constexpr int32 Stride[] = {1, TileEdge * TileEdge, TileEdge};
    const auto LocalAt = [](int32 I)
    {
        return FIntVector(I % TileEdge, I / (TileEdge * TileEdge), (I / TileEdge) % TileEdge);
    };
    for (const FCellMaterial& Cell : Tile.Cells)
    {
        if (!Cell.Shape || Cell.Shape == 0xff) continue;
        const FIntVector P = LocalAt(Cell.Index);
        if (!P.GetMin() || P.GetMax() == TileEdge - 1) continue;
        if (Cell.LogOctants())
        {
            if (Tile.Key.Lod == 1 && !Tile.bAllOpaque && !Tile.UniformBlockLight) Trunks.Consider(Tile, Scratch, Cell, P);
            continue;
        }
        uint32 Air = 0;
        uint8 Required = Cell.LeafOctants();
        for (int32 Face = 0; Face < 6; ++Face)
        {
            const int32 Other = Cell.Index + FaceSign(Face) * Stride[Face / 2];
            const uint8 Occupied = Tile.Occupancy[Other] & 7;
            if (!Occupied) Air |= 1u << Face;
            else if (!(Occupied & SolidCell) || !Scratch.Shading[Other].LeafOctants())
                Required |= CanopySide[Face]; // Preserve the complete contact with water, trunks and other solids.
        }
        if (!Air || Required == 0xff) continue;
        FEdgePick Best{};
        uint8 Trim = 0;
        uint32 EmptySides = 0;
        for (int32 Face = 0; Face < 6; ++Face)
            if (!(Required & CanopySide[Face]))
            {
                Trim |= CanopySide[Face];
                EmptySides |= 1u << Face;
            }
        constexpr uint32 Up = 1u << int32(EFace::PositiveY);
        const int32 Axes = int32(FMath::CountBits(EmptySides));
        // On distant levels a whole cluster may occupy one child.
        // Only shrink that far if a sampled leaf actually joins it.
        if (Axes == 3)
        {
            bool bAttached = false;
            for (int32 Face = 0; Face < 6; ++Face)
            {
                if ((EmptySides | Air) & (1u << Face)) continue;
                const int32 Other = Cell.Index + FaceSign(Face) * Stride[Face / 2];
                if (CanopyQuarters(Required, Face) & CanopyQuarters(Scratch.Shading[Other].LeafOctants(), Face ^ 1))
                {
                    bAttached = true;
                    break;
                }
            }
            // Do not turn an unsupported sample into a floating speck
            // or choose an arbitrary edge that loses the last contact.
            if (!bAttached) continue;
        }
        if (Trim)
        {
            // Do not hollow out a sealed cavity below an otherwise open top.
            if (Axes == 1 && Air == (1u << (FMath::CountTrailingZeros(EmptySides) ^ 1))) continue;
            const int32 Gain = 2 * int32((EmptySides & Up & Air) != 0) + int32(Axes >= 2);
            Best = {Cell.Index, Trim, uint8(P.Y + 32 * (4 + Gain))};
        }
        else for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            const uint32 Ends = 3u << (2 * Axis);
            for (int32 Side = 0; Side < 4; ++Side)
            {
                const int32 A = 2 * UAxis(Axis) + (Side & 1);
                const int32 B = 2 * VAxis(Axis) + (Side >> 1);
                const uint32 Sides = (1u << A) | (1u << B);
                const uint8 Edge = CanopySide[A] & CanopySide[B];
                if (!(Air & Sides) || (Required & Edge)) continue;
                // Prefer top silhouettes with exposed ends. Fixed local
                // traversal breaks ties independently of camera or timing.
                const uint8 Rank = uint8(P.Y + 32 * (FMath::CountBits(Air & Ends)
                    + int32((Air & Sides) == Sides) + 2 * int32((Sides & Air & Up) != 0)));
                if (Rank > Best.Rank) Best = {Cell.Index, Edge, Rank};
            }
        }
        if (!Best.Trim) continue;
        const int32 Slot = (P.Z - 1) / Group * Groups + (P.X - 1) / Group;
        FEdgePick& Pick = Picks[Slot];
        FEdgePick& Runner = Runners[Slot];
        if (Best.Rank > Pick.Rank)
        {
            if (Best.Column() != Pick.Column()) Runner = Pick;
            Pick = Best;
        }
        else if (Best.Column() != Pick.Column() && Best.Rank > Runner.Rank) Runner = Best;
    }

    // Compact in group order. Rank spare candidates with a bounded
    // histogram, then distribute ties evenly rather than filling one
    // end of the page first. No sort, random state or camera input.
    uint8 ByRank[256]{};
    int32 Count = 0;
    for (int32 I = 0; I < Limit; ++I)
    {
        if (!Picks[I].Trim) continue;
        Picks[Count++] = Picks[I];
        if (Runners[I].Trim) ++ByRank[Runners[I].Rank];
    }
    if (!Count && !Trunks.Count) return 0;
    if (Count && Count < Limit)
    {
        int32 Remaining = Limit - Count;
        int32 Cutoff = 255;
        while (Cutoff > 0 && Remaining > ByRank[Cutoff]) Remaining -= ByRank[Cutoff--];
        int32 Error = ByRank[Cutoff] / 2;
        for (const auto& Runner : Runners)
        {
            if (!Runner.Trim || Runner.Rank < Cutoff) continue;
            if (Runner.Rank == Cutoff)
            {
                Error += Remaining;
                if (Error < ByRank[Cutoff]) continue;
                Error -= ByRank[Cutoff];
            }
            checkSlow(Count < Limit);
            Picks[Count++] = Runner;
        }
    }
    // Four lateral patches per cell plus at most three greedy splits
    // per patch and two cap strips per end. At most 576 added quads.
    int32 Left = FTrunkRuns::Budget;
    for (int32 I = 0; I < Trunks.Count; ++I)
    {
        const auto& Run = Trunks.Best[I];
        if (Run.Length > Left) continue;
        Left -= Run.Length;
        for (int32 J = 0; J < Run.Length; ++J)
        {
            const uint16 At = uint16(Run.Start + J * FTrunkRuns::Stride);
            Picks[Count++] = {At, uint8(~Scratch.Shading[At].LogOctants()), 0};
        }
    }
    for (int32 I = 0; I < Count; ++I) Scratch.Shading[Picks[I].Index].TrimOctants = Picks[I].Trim;

    // For an occupied neighbor the ordinary mesher sees no exterior.
    // Emit the recessed surface *and* the revealed part of the opposite
    // crown, using that crown's own material and the same fine occupancy.
    int32 HiddenPatches = 0;
    for (int32 I = 0; I < Count; ++I)
    {
        const FEdgePick& Pick = Picks[I];
        const FIntVector P = LocalAt(Pick.Index);
        const FCellMaterial& Cell = Scratch.Shading[Pick.Index];
        for (int32 Face = 0; Face < 6; ++Face)
        {
            if (!(Pick.Trim & CanopySide[Face])) continue;
            const int32 Axis = Face / 2;
            const int32 Other = Pick.Index + FaceSign(Face) * Stride[Axis];
            if (!(Tile.Occupancy[Other] & SolidCell)) continue;
            const FCellMaterial& Peer = Scratch.Shading[Other];
            checkSlow(Peer.LeafOctants() || (Cell.LogOctants() && Peer.LogOctants()));
            const uint8 U = uint8(2 * P[UAxis(Axis)]), V = uint8(2 * P[VAxis(Axis)]);
            const uint8 Plane = uint8(2 * (P[Axis] + 1 - (Face & 1)));
            // The opaque trunk has zero neighbor sky. Newly exposed
            // end caps instead see the air beside the removed half.
            uint8 Sky = Tile.GetSky(P);
            if (Cell.LogOctants())
            {
                for (int32 Side : {0, 1, 4, 5})
                    if (!(Cell.LogOctants() & CanopySide[Side]))
                        Sky = FMath::Max(Sky, Tile.GetSky(LocalAt(Pick.Index + FaceSign(Side) * Stride[Side / 2])));
            }
            // Both surfaces see the newly opened space in this cell.
            // Only the owner of each face may contribute retained light.
            // A shaped cell currently has no light of its own (the two
            // encodings share a word), unlike the adjacent full crown.
            const uint8 Medium = Tile.GetBlockLight(P);
            const uint8 InnerLight = FMath::Max(Medium, Tile.GetRetainedBlockLight(P, Face));
            const FQuad Inner{Cell.Word, Plane, U, V, uint8(U + 2), uint8(V + 2), uint8(Face), Sky, 255, false,
                Cell.bVegetation, Cell.PackedMaterialId, Cell.PackedTint, QuantizeClipmapBlockLight(InnerLight)};
            HiddenPatches += EmitCanopyFace(Tile.Quads, Inner, Pick.Trim, false);
            const uint8 Exposed = CanopyQuarters(Pick.Trim, Face) & ~CanopyQuarters(Peer.TrimOctants, Face ^ 1);
            if (!Exposed) continue;
            const uint8 Light = FMath::Max(Medium, Tile.GetRetainedBlockLight(LocalAt(Other), Face ^ 1));
            const FQuad Cap{Peer.Word, Plane, U, V, uint8(U + 2), uint8(V + 2), uint8(Face ^ 1), Sky, 255, false,
                Peer.bVegetation, Peer.PackedMaterialId, Peer.PackedTint, QuantizeClipmapBlockLight(Light)};
            HiddenPatches += EmitCanopyPatch(Tile.Quads, Cap, Exposed, Plane);
        }
    }
    return HiddenPatches;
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
    uint32 CutRows[TileEdge]{};
    bool bHasCuts = false;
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
                // SameSurface already splits the shore at bAgainstWater. Keep
                // that ownership through merging, without promoting a coarse
                // bed to a fine caustics receiver. Exclude ceilings over water.
                if (Step > 1 && Layout.bUseSaveWaterSurfaces && (Cell & SolidCell)
                    && Mask.bAgainstWater && Face != int32(EFace::NegativeY))
                    Mask.BlockLight |= ClipmapCoarseWaterContact;
                if (Shading.TrimOctants & CanopySide[Face])
                {
                    checkSlow(Subdiv == 1 && !Neighbor && Step > 1);
                    const FQuad Base{Mask.Material, uint8(HalfPlane), uint8(2 * U), uint8(2 * V),
                        uint8(2 * U + 2), uint8(2 * V + 2), uint8(Face), Mask.Sky, Mask.Ao, false,
                        Mask.bVegetation, Mask.PackedMaterialId, Mask.PackedTint, Mask.BlockLight};
                    VisibleFaces += EmitCanopyFace(Tile.Quads, Base, Shading.TrimOctants, true) - 1;
                    CutRows[V] |= 1u << U;
                    bHasCuts = true;
                }
            }
        }
    }
    Greedy(Scratch.Mask, Edge, 2 / Subdiv, HalfPlane, Face, bPackBlockLight && Step == 1, Tile.Quads,
        bHasCuts ? CutRows : nullptr);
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
    int32 VisibleFaces = bPackBlockLight && Tile.bUsesAdjacentSky && Tile.Key.Lod > 0 && !Tile.UniformOccupancy
        ? PrepareCanopyEdges(Tile, Scratch) : 0;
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
    // A water surface cannot itself be a solid receiver. Use that otherwise
    // impossible pair of flags on legacy solids; saved water has its own tag.
    const uint32 Contact = IsClipmapCoarseWaterContact(Q.BlockLight) ? MaterialWater | VertexWaterReceiver : 0u;
    const uint32 Material = WaterCode ? (Q.Material & 0x00FFFFFFu) | (WaterCode << 24)
        : (Q.Material & ~MaterialOpaque) | (Q.bWaterReceiver ? VertexWaterReceiver : 0u) | Contact;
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
        const bool bHalfGrid = ((Quad.Plane | Quad.MinU | Quad.MinV | Quad.MaxU | Quad.MaxV) & 1) != 0;
        check(!bHalfGrid || Step >= 2);
        check(!Quad.bWaterReceiver || (!Channel && !bHalfGrid && Step == 1));
        check(Quad.BlockLight < 16 || Step == 1 || (!Channel && IsClipmapCoarseWaterContact(Quad.BlockLight)));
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
