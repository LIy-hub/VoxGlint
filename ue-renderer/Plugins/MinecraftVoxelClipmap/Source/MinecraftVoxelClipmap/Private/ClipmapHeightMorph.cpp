#include "ClipmapHeightMorph.h"

namespace MinecraftVoxelClipmap
{
FClipmapHeightMask::FPtr FClipmapHeightMask::Build(const FTileMesh& Mesh)
{
    static_assert(TileEdge == 32);
    if (Mesh.Key.Lod >= LevelCount - 1 || !Mesh.Packed || Mesh.Packed->Bricks.IsEmpty()) return {};
    const auto& Packed = *Mesh.Packed;
    const auto& Solid = Packed.Bricks[0];
    if (Solid.FirstQuad != 0 || Solid.Gpu.SignedVoxelSize != Mesh.Key.GetVoxelSize()
        || Solid.Channel != EChannel::Solid || Solid.bWaterReceiver) return {};
    // Water tops, cropped sides, and the matching solid receivers stay at their
    // exact saved elevations. Never separate them from the shoreline.
    for (const auto& Brick : Packed.Bricks)
        if (Brick.Channel != EChannel::Solid || Brick.bWaterReceiver) return {};

    // A solid mip includes the occupied lower half of a cell. An odd top plane
    // can therefore approach the next even height. Use one decision per lattice
    // point so top, side, and any incident faces move identically. Greedy edges
    // may contain T-junctions. Pin the entire edge, not just its two endpoints.
    constexpr int32 N = TileEdge + 1;
    uint32 Top[N * N]{}, Pinned[N * N]{};
    const auto Index = [](const FIntVector& P) { return P.Z * N + P.X; };
    const auto Corners = [](const FPackedClipmapQuad& Q, FIntVector (&P)[4])
    {
        const int32 Face = int32(Q.GetFace()), Axis = Face / 2;
        P[0] = Q.GetPosition();
        P[0][Axis] += 1 - (Face & 1);
        P[1] = P[0];
        P[1][(Axis + 1) % 3] += Q.GetSpanU();
        P[3] = P[0];
        P[3][(Axis + 2) % 3] += Q.GetSpanV();
        P[2] = P[1] + (P[3] - P[0]);
    };
    FIntVector P[4];
    bool bAnyTop = false;
    for (int32 At = 0; At < Solid.QuadCount; ++At)
    {
        const auto& Quad = Packed.Quads[At];
        if (int32(Quad.GetFace()) >= 6) return {};
        Corners(Quad, P);
        if (P[2].GetMax() > TileEdge) return {};
        if (Quad.GetFace() == EFace::PositiveY && (P[0].Y & 1))
        {
            bAnyTop = true;
            for (const FIntVector& V : P)
                if (V.X > 0 && V.X < TileEdge && V.Z > 0 && V.Z < TileEdge)
                    Top[Index(V)] |= 1u << V.Y;
        }
        for (int32 I = 0; I < 4; ++I)
        {
            const FIntVector& A = P[I];
            const FIntVector& B = P[(I + 1) & 3];
            if (!(A.Y & 1) || A.Y != B.Y) continue;
            const int32 Length = FMath::Abs(A.X - B.X) + FMath::Abs(A.Z - B.Z);
            if (Length <= 1) continue;
            int32 Vertex = Index(A);
            const int32 Stride = (Index(B) - Vertex) / Length;
            for (int32 J = 0; J <= Length; ++J, Vertex += Stride) Pinned[Vertex] |= 1u << A.Y;
        }
    }
    if (!bAnyTop) return {};
    // Only full-grid corners move. A half-grid surface can touch an odd
    // height H or sit at H + 0.5, inside the sweep [H, H + MaxLift].
    // Round its XZ footprint out to the supporting full-grid corners.
    // This pins both ends of an edge at a T-junction, the four corners
    // below a face interior, and only the shared point at a corner.
    static_assert(FClipmapHeightMorph::MaxLift >= 0.5f && FClipmapHeightMorph::MaxLift < 1.0f);
    for (int32 B = 1; B < Packed.Bricks.Num(); ++B)
    {
        const auto& Detail = Packed.Bricks[B];
        const int32 Step = Detail.Gpu.SignedVoxelSize;
        if (Step <= 0 || Step * 2 != Mesh.Key.GetVoxelSize()) return {};
        const FIntVector Offset = (Detail.Gpu.BrickWorldOrigin - Solid.Gpu.BrickWorldOrigin) / Step;
        for (int32 At = 0; At < Detail.QuadCount; ++At)
        {
            const auto& Quad = Packed.Quads[Detail.FirstQuad + At];
            if (int32(Quad.GetFace()) >= 6) return {};
            Corners(Quad, P);
            const FIntVector Low = Offset + P[0], High = Offset + P[2];
            if (Low.GetMin() < 0 || High.GetMax() > TileEdge * 2) return {};
            uint32 Heights = 0;
            for (int32 Y = (Low.Y / 2) | 1; Y <= High.Y / 2; Y += 2)
                Heights |= 1u << Y;
            if (!Heights) continue;
            for (int32 Z = Low.Z / 2; Z <= (High.Z + 1) / 2; ++Z)
            for (int32 X = Low.X / 2; X <= (High.X + 1) / 2; ++X)
                Pinned[Z * N + X] |= Heights;
        }
    }
    for (int32 At = 0; At < N * N; ++At) Top[At] &= ~Pinned[At];
    auto Mask = MakeShared<FClipmapHeightMask, ESPMode::ThreadSafe>();
    Mask->Words.SetNumZeroed(FMath::DivideAndRoundUp(Solid.QuadCount, 8));
    for (int32 At = 0; At < Solid.QuadCount; ++At)
    {
        Corners(Packed.Quads[At], P);
        for (int32 I = 0; I < 4; ++I)
        {
            const FIntVector& V = P[I];
            if ((V.Y & 1) && (Top[Index(V)] & (1u << V.Y)))
            {
                Mask->Words[At / 8] |= 1u << ((At & 7) * 4 + I);
                ++Mask->MovingCorners;
            }
        }
    }
    return Mask->MovingCorners ? FClipmapHeightMask::FPtr(Mask) : FClipmapHeightMask::FPtr();
}
}
