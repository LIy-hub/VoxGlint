#include "MinecraftVoxelClipmap.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "Camera/CameraActor.h"
#include "ClipmapArena.h"
#include "ClipmapBuild.h"
#include "ClipmapStreamScheduler.h"
#include "VoxelPyramidStore.h"
#include "ClipmapTileComponent.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "PyramidLayoutCache.h"
#include "SceneInterface.h"
#include "ShaderCompiler.h"
#include "UnrealClient.h"
#include "VoxelClipmapActor.h"

namespace MinecraftVoxelClipmap
{
namespace
{
class FTerrainFixture final : public IVoxelSource
{
public:
    explicit FTerrainFixture(bool bInVarySky = false, bool bInWaterBed = false)
        : bVarySky(bInVarySky), bWaterBed(bInWaterBed) {}

    bool Visit(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit, FString& Error) override
    {
        if (IsInGameThread())
        {
            Error = TEXT("Source is running on the GameThread.");
            return false;
        }
        FSourceVoxel Voxel;
        for (int32 Z = Box.Min.Z; Z < Box.Max.Z; ++Z)
        {
            for (int32 X = Box.Min.X; X < Box.Max.X; ++X)
            {
                const bool bWater = (X & 255) < 103 && (Z & 511) < 190;
                const int32 Height = bWater ? 63 : 63 + ((X & 63) >= 30 && (Z & 127) >= 95);
                Voxel.Position = FIntVector(X, Height, Z);
                Voxel.LinearRGBA = bWater ? FLinearColor(0.04f, 0.17f, 0.61f) : FLinearColor(0.12f, 0.45f, 0.04f);
                Voxel.Roughness = bWater ? 0.18f : 0.83f;
                Voxel.SkyLight = bVarySky && !bWater && (X & 127) < 32 ? 9 : 15;
                Voxel.Channel = bWater ? EChannel::Water : EChannel::Solid;
                Voxel.bOpaque = !bWater;
                if (!Emit(Voxel))
                {
                    return false;
                }
                // The coverage probe samples green/blue chroma in the viewport, including the transmitted bed.
                if (bWater && bWaterBed && !Emit({FIntVector(X, Height - 2, Z), FLinearColor(0.035f, 0.42f, 0.16f),
                    0.90f, 0.0f, 13, EChannel::Solid, true}))
                {
                    return false;
                }
            }
        }
        return true;
    }

private:
    const bool bVarySky;
    const bool bWaterBed;
};

class FSeamFixture final : public IVoxelSource
{
public:
    bool Visit(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit, FString&) override
    {
        const FSourceVoxel Blocks[] = {
            {FIntVector(127, 0, 0), FLinearColor::White, 1.0f, 0.0f, 15},
            {FIntVector(128, 0, 0), FLinearColor::Red, 0.0f, 1.0f, 4},
            {FIntVector(129, 0, 0), FLinearColor::Green, 1.0f, 0.0f, 11},
            {FIntVector(129, 1, 0), FLinearColor::Blue, 0.0f, 0.0f, 15, EChannel::Water, false},
            {FIntVector(130, 0, 0), FLinearColor::Blue, 0.0f, 0.0f, 15, EChannel::Water, false},
        };
        for (const FSourceVoxel& Block : Blocks)
        {
            const FIntVector& P = Block.Position;
            if (P.X >= Box.Min.X && P.X < Box.Max.X && P.Y >= Box.Min.Y && P.Y < Box.Max.Y
                && P.Z >= Box.Min.Z && P.Z < Box.Max.Z && !Emit(Block))
            {
                return false;
            }
        }
        return true;
    }
};

class FTopAoFixture final : public IVoxelSource
{
public:
    bool Visit(const FSourceBox& Box, TFunctionRef<bool(const FSourceVoxel&)> Emit, FString&) override
    {
        const FSourceVoxel Blocks[] = {
            {FIntVector(-1, MaxBlockY - 1, -1), FLinearColor::Green, 0.92f, 0.0f, 11, EChannel::Solid, true, true},
            {FIntVector(0, MaxBlockY - 2, -1), FLinearColor::White},
            {FIntVector(0, MaxBlockY - 1, -2), FLinearColor::White},
            {FIntVector(-3, MinBlockY, -3), FLinearColor::Blue, 0.16f, 0.0f, 15, EChannel::Water, false},
        };
        for (const FSourceVoxel& Voxel : Blocks)
        {
            const FIntVector& P = Voxel.Position;
            if (P.X >= Box.Min.X && P.X < Box.Max.X && P.Y >= Box.Min.Y && P.Y < Box.Max.Y
                && P.Z >= Box.Min.Z && P.Z < Box.Max.Z && !Emit(Voxel))
            {
                return false;
            }
        }
        return true;
    }

    bool UsesSaveWaterSurfaces() const override { return true; }
};

FIntVector PackedCornerPosition(const FPackedClipmapQuad& Quad, int32 Corner)
{
    const int32 Face = int32(Quad.GetFace());
    const int32 Axis = Face / 2;
    FIntVector Position = Quad.GetPosition();
    Position[Axis] += (Face & 1) == 0;
    Position[(Axis + 1) % 3] += Corner == 1 || Corner == 2 ? Quad.GetSpanU() : 0;
    Position[(Axis + 2) % 3] += Corner >= 2 ? Quad.GetSpanV() : 0;
    return Position;
}

int64 MeasureLegacyGpuBytes(const FBuildResult& Legacy)
{
    int64 Bytes = 0;
    for (const FTileMesh& Tile : Legacy.Tiles)
    {
        Bytes += Tile.Solid.GetUploadBytes() + Tile.Water.GetUploadBytes();
    }
    return Bytes;
}

struct FPackedGeometryEvidence
{
    FString Error;
    FBuildStats Legacy, Packed;
    int64 LegacyGpuBytes = 0;
    int32 SeamSolidArea = 0;
    int32 SolidWaterArea = 0;
    int32 WaterSolidArea = 0;
    bool bHalfGrid = false;
    bool bFindRealAo = false;
    bool bFindTop = false;
    bool bFindSaveWater = false;
};

FPackedGeometryEvidence VerifyPackedTerrain()
{
    const TAtomic<bool> Stop{false};
    const FBuildCancellation Cancellation{Stop, nullptr};
    FBuildSettings Settings;
    FTerrainFixture Terrain;
    FBuildResult Legacy = Build(FIntPoint(-3, 5), Terrain, Cancellation, Settings);
    FPackedGeometryEvidence Result;
    Result.Legacy = Legacy.Stats;
    Result.LegacyGpuBytes = MeasureLegacyGpuBytes(Legacy);
    Result.Error = Legacy.Error;
    if (!Result.Error.IsEmpty()) return Result;
    Legacy.Tiles.Empty();

    Settings.Backend = EClipmapBackend::PackedArena;
    const FBuildResult Packed = Build(FIntPoint(-3, 5), Terrain, Cancellation, Settings);
    FSeamFixture Seam;
    const FBuildResult Mixed = Build(FIntPoint::ZeroValue, Seam, Cancellation, Settings);
    FTopAoFixture AoFixture;
    const FBuildResult Ao = Build(FIntPoint::ZeroValue, AoFixture, Cancellation, Settings);
    Result.Packed = Packed.Stats;
    for (const FBuildResult* Built : {&Packed, &Mixed, &Ao})
    {
        if (!Built->Error.IsEmpty())
        {
            Result.Error = Built->Error;
            return Result;
        }
        for (const FTileMesh& Tile : Built->Tiles)
        {
            if (!Tile.Packed || !Tile.LocalBounds.IsValid || Tile.Packed->Bricks.IsEmpty()
                || !Tile.Solid.Indices.IsEmpty() || !Tile.Water.Indices.IsEmpty())
            {
                Result.Error = TEXT("Unexpected empty brick or duplicate Legacy vertex/index data.");
                return Result;
            }
            int32 Offset = 0;
            for (const FPackedClipmapBrick& Brick : Tile.Packed->Bricks)
            {
                const int32 Step = FMath::Abs(Brick.Gpu.SignedVoxelSize);
                if (!Brick.LocalBounds.IsValid || Brick.FirstQuad != Offset || Brick.QuadCount <= 0
                    || Step == 0 || Brick.QuadCount > Tile.Packed->Quads.Num() - Offset)
                {
                    Result.Error = TEXT("Invalid packed side ranges or brick metadata.");
                    return Result;
                }
                Offset += Brick.QuadCount;
                for (int32 Index = Brick.FirstQuad; Index < Offset; ++Index)
                {
                    const FPackedClipmapQuad& Quad = Tile.Packed->Quads[Index];
                    const int32 Face = int32(Quad.GetFace());
                    const int32 Axis = Face / 2;
                    const FIntVector Min = PackedCornerPosition(Quad, 0);
                    const FIntVector Max = PackedCornerPosition(Quad, 2);
                    const bool bWater = Brick.Channel == EChannel::Water;
                    const uint32 Flags = GetPackedClipmapMaterial(Quad.GetMaterialId()).Properties >> 16;
                    if (Face >= 6 || Min.GetMin() < 0 || Max.GetMax() > TileEdge || bool(Flags & PackedWater) != bWater)
                    {
                        Result.Error = TEXT("Packed face crossed a brick or was stored in the wrong material channel.");
                        return Result;
                    }
                    if (Built == &Packed) continue;
                    const FIntVector World = Brick.Gpu.BrickWorldOrigin + Min * Step;
                    const int32 Area = Quad.GetSpanU() * Quad.GetSpanV() * Step * Step;
                    if (Built == &Mixed && Tile.Key.Lod == 1 && Axis == 0)
                    {
                        Result.bHalfGrid |= Step == 1;
                        if (!bWater && Face == int32(EFace::NegativeX) && World.X == 128) Result.SeamSolidArea += Area;
                        if (World.X == 130) (bWater ? Result.WaterSolidArea : Result.SolidWaterArea) += Area;
                    }
                    if (Built == &Ao)
                    {
                        Result.bFindRealAo |= World == FIntVector(0, MaxBlockY - 1, -1) && Face == int32(EFace::PositiveX)
                            && Quad.GetCornerAo() == 0xB8 && Quad.GetSkyLight() == 11 && (Flags & PackedVegetation);
                        Result.bFindTop |= World == FIntVector(-1, MaxBlockY, -1) && Face == int32(EFace::PositiveY);
                        Result.bFindSaveWater |= bWater && Brick.Gpu.SignedVoxelSize == -1 && Brick.Gpu.BrickWorldOrigin.Y == MinBlockY;
                    }
                }
            }
            if (Offset != Tile.Packed->Quads.Num())
            {
                Result.Error = TEXT("A packed quad is unreachable from the brick table.");
                return Result;
            }
        }
    }
    return Result;
}

struct FEdgeKey
{
    FIntVector A, B;
    bool operator==(const FEdgeKey&) const = default;
    friend uint32 GetTypeHash(const FEdgeKey& Key)
    {
        return HashCombine(GetTypeHash(Key.A), GetTypeHash(Key.B));
    }
};

bool VertexLess(const FIntVector& A, const FIntVector& B)
{
    if (A.X != B.X) { return A.X < B.X; }
    if (A.Y != B.Y) { return A.Y < B.Y; }
    return A.Z < B.Z;
}

void BalanceEdge(TMap<FEdgeKey, int32>& Balances, FIntVector A, FIntVector B)
{
    const bool bForward = VertexLess(A, B);
    const FEdgeKey Key = bForward ? FEdgeKey{A, B} : FEdgeKey{B, A};
    int32& Balance = Balances.FindOrAdd(Key, 0);
    Balance += bForward ? 1 : -1;
    if (Balance == 0)
    {
        Balances.Remove(Key);
    }
}

void AddStraightEdge(TSet<FEdgeKey>& Edges, FIntVector A, FIntVector B)
{
    const FIntVector Delta = B - A;
    if ((Delta.X != 0) + (Delta.Y != 0) + (Delta.Z != 0) == 1
        && FMath::Abs(Delta.X) + FMath::Abs(Delta.Y) + FMath::Abs(Delta.Z) > 1)
    {
        Edges.Add(VertexLess(A, B) ? FEdgeKey{A, B} : FEdgeKey{B, A});
    }
}

struct FVerification
{
    FBuildStats Stats;
    FString Error;
    int32 CandidateLodTiles[LevelCount]{};
    int64 HalfVertices = 0;
    int32 SeamSolidArea = 0;
    int32 SolidWaterFaceArea = 0;
    int32 WaterSolidFaceArea = 0;
};

FString VerifyCoverage(const FBuildResult& Built, FIntPoint Center, int32 (&CandidateLodTiles)[LevelCount])
{
    FLayout CandidateLayout;
    if (!CandidateLayout.Schedule(Center, false, Built.Settings, false) || CandidateLayout.Tiles.Num() != Built.Stats.TileCount)
    {
        return TEXT("Candidate layout could not be reproduced for the fixture.");
    }
    // Check the full horizontal extent including snapped margins, and every Z/Y slab.
    constexpr int32 MinY = MinBlockY;
    const FIntPoint NorthWest(Center.X - RadiusChunks, Center.Y - RadiusChunks);
    const FIntPoint SouthEast(Center.X + RadiusChunks, Center.Y + RadiusChunks);
    FIntPoint Min = NorthWest, Max = SouthEast;
    for (const FWorkingTile& Tile : CandidateLayout.Tiles)
    {
        if (Tile.Key.Lod >= LevelCount)
        {
            return TEXT("Invalid tile level.");
        }
        ++CandidateLodTiles[Tile.Key.Lod];
        const int32 Scale = Tile.Key.GetVoxelSize();
        const int32 Span = TileEdge * Scale;
        if (Tile.Origin != FIntVector(Tile.Key.Coordinate.X * Span, MinY + Tile.Key.Coordinate.Y * Span,
            Tile.Key.Coordinate.Z * Span) || Tile.Origin.Y < MinY || Tile.Origin.Y >= MaxBlockY)
        {
            return TEXT("A tile does not match its world-aligned key or the height range.");
        }
        Min.X = FMath::Min(Min.X, Tile.Origin.X / ChunkEdge);
        Min.Y = FMath::Min(Min.Y, Tile.Origin.Z / ChunkEdge);
        Max.X = FMath::Max(Max.X, (Tile.Origin.X + Span) / ChunkEdge);
        Max.Y = FMath::Max(Max.Y, (Tile.Origin.Z + Span) / ChunkEdge);
    }
    const FIntPoint Extent = Max - Min;
    if (Extent.X > 2 * RadiusChunks + 64 || Extent.Y > 2 * RadiusChunks + 64)
    {
        return TEXT("Unexpected extent after clipmap snapping.");
    }

    constexpr int32 MaxHeightTiles = (MaxBlockY - MinBlockY) / TileEdge;
    TArray<uint8> Coverage;
    Coverage.Init(0, Extent.X * Extent.Y * MaxHeightTiles);
    const auto Index = [Extent](int32 X, int32 Y, int32 Z) { return (Y * Extent.Y + Z) * Extent.X + X; };
    for (const FWorkingTile& Tile : CandidateLayout.Tiles)
    {
        const int32 WidthChunks = TileEdge / ChunkEdge * Tile.Key.GetVoxelSize();
        const FIntPoint Start(Tile.Origin.X / ChunkEdge - Min.X, Tile.Origin.Z / ChunkEdge - Min.Y);
        const int32 StartY = (Tile.Origin.Y - MinY) / TileEdge;
        const int32 EndY = FMath::Min(StartY + Tile.Key.GetVoxelSize(), MaxHeightTiles);
        for (int32 Y = StartY; Y < EndY; ++Y)
        {
            for (int32 Z = Start.Y; Z < Start.Y + WidthChunks; ++Z)
            {
                for (int32 X = Start.X; X < Start.X + WidthChunks; ++X)
                {
                    uint8& Entry = Coverage[Index(X, Y, Z)];
                    if (Entry != 0)
                    {
                        return TEXT("Overlapping clipmap coverage.");
                    }
                    Entry = Tile.Key.Lod + 1;
                }
            }
        }
    }
    for (int32 Y = 0; Y < MaxHeightTiles; ++Y)
    {
        for (int32 Z = 0; Z < Extent.Y; ++Z)
        {
            for (int32 X = 0; X < Extent.X; ++X)
            {
                const int32 Current = Coverage[Index(X, Y, Z)];
                if (Current == 0 || (X + 1 < Extent.X && FMath::Abs(Current - Coverage[Index(X + 1, Y, Z)]) > 1)
                    || (Z + 1 < Extent.Y && FMath::Abs(Current - Coverage[Index(X, Y, Z + 1)]) > 1))
                {
                    return TEXT("Clipmap hole or neighbor LOD jump larger than 2:1.");
                }
            }
        }
    }
    if (Built.Tiles.Num() != Built.Stats.NonEmptyTiles)
    {
        return TEXT("The populated mesh count does not match the build statistics.");
    }
    for (const FTileMesh& Tile : Built.Tiles)
    {
        const FWorkingTile* Candidate = CandidateLayout.FindTile(Tile.Origin);
        if (!Candidate || Candidate->Key != Tile.Key || Candidate->Origin != Tile.Origin)
        {
            return TEXT("A mesh does not belong to a scheduled tile.");
        }
    }
    return FString();
}

FVerification Verify(FBuildResult Built, FIntPoint Center, bool bCheckFixture)
{
    FVerification Verified;
    Verified.Stats = Built.Stats;
    Verified.Error = MoveTemp(Built.Error);
    if (!Verified.Error.IsEmpty())
    {
        return Verified;
    }
    Verified.Error = VerifyCoverage(Built, Center, Verified.CandidateLodTiles);
    if (!Verified.Error.IsEmpty())
    {
        return Verified;
    }

    TMap<FEdgeKey, int32> SolidEdges;
    TSet<FIntVector> Positions;
    TSet<FEdgeKey> StraightEdges;
    const FIntPoint Min = (Center - FIntPoint(RadiusChunks)) * ChunkEdge;
    const FIntPoint Max = (Center + FIntPoint(RadiusChunks)) * ChunkEdge;
    for (const FTileMesh& Tile : Built.Tiles)
    {
        if (!Tile.LocalBounds.IsValid || (Tile.Solid.Indices.IsEmpty() && Tile.Water.Indices.IsEmpty()))
        {
            Verified.Error = TEXT("An empty tile was included in the mesh output.");
            return Verified;
        }
        for (const FMeshBuffers* Mesh : {&Tile.Solid, &Tile.Water})
        {
            const bool bWater = Mesh == &Tile.Water;
            const int32 Step = Tile.Key.GetVoxelSize();
            if (Mesh->VertexWords.Num() % 2 != 0 || Mesh->Indices.Num() % 3 != 0
                || Mesh->SurfaceIndexCount < 0 || Mesh->SurfaceIndexCount > Mesh->Indices.Num() || Mesh->SurfaceIndexCount % 3 != 0)
            {
                Verified.Error = TEXT("Invalid packed buffer size or invalid skirt range.");
                return Verified;
            }
            for (int32 I = 0; I < Mesh->VertexWords.Num(); I += 2)
            {
                const uint32 Word0 = Mesh->VertexWords[I], Word1 = Mesh->VertexWords[I + 1];
                const FIntVector Half = DecodePositionInHalfVoxels(Word0);
                const uint32 Fractions = (Word0 >> 27) & 7;
                if (Half.GetMax() > TileEdge * 2 || ((Word0 >> 18) & 7) >= 6 || Word0 >> 31
                    || (Fractions && Step == 1) || ((Word1 & MaterialWater) != 0) != bWater
                    || (bWater && (Word1 & MaterialOpaque)))
                {
                    Verified.Error = TEXT("Packed vertex outside its tile or stored in the wrong channel.");
                    return Verified;
                }
                Verified.HalfVertices += Fractions != 0;
                const FIntVector World = Tile.Origin + Half * Step / 2;
                if (World.X < Min.X || World.X > Max.X || World.Z < Min.Y || World.Z > Max.Y
                    || World.Y < MinBlockY || World.Y > MaxBlockY)
                {
                    Verified.Error = TEXT("Mesh vertex lies outside the requested 128-chunk radius or world height.");
                    return Verified;
                }
                Positions.Add(World);
            }

            for (int32 Index = 0; Index < Mesh->Indices.Num(); Index += 3)
            {
                FIntVector P[3];
                uint32 Word0[3], Word1[3];
                for (int32 Corner = 0; Corner < 3; ++Corner)
                {
                    const uint32 Vertex = Mesh->Indices[Index + Corner];
                    if (Vertex >= uint32(Mesh->VertexWords.Num() / 2))
                    {
                        Verified.Error = TEXT("Vertex index out of bounds.");
                        return Verified;
                    }
                    Word0[Corner] = Mesh->VertexWords[Vertex * 2];
                    Word1[Corner] = Mesh->VertexWords[Vertex * 2 + 1];
                    P[Corner] = Tile.Origin + DecodePositionInHalfVoxels(Word0[Corner]) * Step / 2;
                }
                const uint32 Face = (Word0[0] >> 18) & 7;
                const uint32 Axis = Face / 2;
                const bool bSkirt = Index >= Mesh->SurfaceIndexCount;
                const FIntVector AB = P[1] - P[0], AC = P[2] - P[0];
                const FIntVector Normal(AB.Y * AC.Z - AB.Z * AC.Y, AB.Z * AC.X - AB.X * AC.Z,
                    AB.X * AC.Y - AB.Y * AC.X);
                if (Normal[Axis] * ((Face & 1) ? -1 : 1) <= 0
                    || Normal[(Axis + 1) % 3] || Normal[(Axis + 2) % 3])
                {
                    Verified.Error = TEXT("Degenerate triangle, invalid face axis or reversed winding.");
                    return Verified;
                }
                for (int32 Corner = 0; Corner < 3; ++Corner)
                {
                    if (((Word0[Corner] >> 18) & 7) != Face || ((Word0[Corner] & VertexSkirt) != 0) != bSkirt)
                    {
                        Verified.Error = TEXT("Triangle uses inconsistent vertex attributes or skirt flags.");
                        return Verified;
                    }
                }
                if (!bWater && !bSkirt)
                {
                    BalanceEdge(SolidEdges, P[0], P[1]);
                    BalanceEdge(SolidEdges, P[1], P[2]);
                    BalanceEdge(SolidEdges, P[2], P[0]);
                }
                if (bSkirt)
                {
                    const int32 Offset = P[0][Axis] - Tile.Origin[Axis];
                    const int32 Height = FMath::Max3(P[0].Y, P[1].Y, P[2].Y) - FMath::Min3(P[0].Y, P[1].Y, P[2].Y);
                    if (Axis == 1 || (Offset != 0 && Offset != TileEdge * Step) || Height > Step)
                    {
                        Verified.Error = TEXT("Skirt is outside the vertical tile boundary or deeper than one voxel.");
                        return Verified;
                    }
                }
                AddStraightEdge(StraightEdges, P[0], P[1]);
                AddStraightEdge(StraightEdges, P[1], P[2]);
                AddStraightEdge(StraightEdges, P[2], P[0]);
                if (bCheckFixture && Tile.Key.Lod == 1 && !bSkirt)
                {
                    if (!bWater)
                    {
                        // The coarse solid channel leaves the fine water receiver bit clear.
                        constexpr uint32 ExpectedSolidVertex = 0x8080u | (16u << 24) | MaterialEmissive;
                        for (int32 Corner = 0; Corner < 3; ++Corner)
                        {
                            if (Word1[Corner] != ExpectedSolidVertex
                                || ((Word0[Corner] >> 23) & 15) != 11)
                            {
                                Verified.Error = FString::Printf(TEXT("Mixed solid vertex has material 0x%08x and sky light %u (expected 0x%08x and 11)."),
                                    Word1[Corner], (Word0[Corner] >> 23) & 15, ExpectedSolidVertex);
                                return Verified;
                            }
                        }
                    }
                    if (Face == uint32(EFace::NegativeX) && P[0].X == 128 && !bWater)
                    {
                        Verified.SeamSolidArea += FMath::Abs(Normal.X);
                    }
                    if (Axis == 0 && P[0].X == 130)
                    {
                        (bWater ? Verified.WaterSolidFaceArea : Verified.SolidWaterFaceArea) += FMath::Abs(Normal.X);
                    }
                }
            }
        }
    }
    if (!SolidEdges.IsEmpty())
    {
        const auto First = SolidEdges.CreateConstIterator();
        Verified.Error = FString::Printf(TEXT("%d base solid edges have unmatched winding. First edge is %s to %s."),
            SolidEdges.Num(), *First.Key().A.ToString(), *First.Key().B.ToString());
    }
    for (const FEdgeKey& Edge : StraightEdges)
    {
        const FIntVector Delta = Edge.B - Edge.A;
        const FIntVector Step = Delta / Delta.GetMax();
        for (FIntVector P = Edge.A + Step; P != Edge.B; P += Step)
        {
            if (Positions.Contains(P))
            {
                Verified.Error = FString::Printf(TEXT("T-junction vertex %s on edge %s to %s."),
                    *P.ToString(), *Edge.A.ToString(), *Edge.B.ToString());
                return Verified;
            }
        }
    }
    return Verified;
}

class FWaitForClipmapTest final : public IAutomationLatentCommand
{
public:
    FWaitForClipmapTest(FAutomationTestBase& InTest, TFuture<FVerification>&& InFuture, bool bInSeamFixture)
        : Test(InTest), Future(MoveTemp(InFuture)), bSeamFixture(bInSeamFixture)
    {
    }

    bool Update() override
    {
        if (!Future.IsReady())
        {
            return false;
        }
        const FVerification Result = Future.Consume();
        if (!Result.Error.IsEmpty())
        {
            Test.AddError(Result.Error);
            return true;
        }
        const FBuildStats& S = Result.Stats;
        const double Average = S.TileCount ? double(S.Vertices) / S.TileCount : 0.0;
        Test.AddInfo(FString::Printf(TEXT("radius=%d tiles=%d candidate_lods=%d/%d/%d/%d/%d nonempty=%d source=%lld mixed=%lld "
            "vertices=%lld average=%.2f triangles=%lld unmerged=%lld skirt_triangles=%lld half_vertices=%lld buffers=%lld bytes allocated=%lld bytes worker=%.2f ms"),
            RadiusChunks, S.TileCount, Result.CandidateLodTiles[0], Result.CandidateLodTiles[1], Result.CandidateLodTiles[2],
            Result.CandidateLodTiles[3], Result.CandidateLodTiles[4], S.NonEmptyTiles, S.SourceVoxels, S.MixedCells, S.Vertices, Average, S.Triangles,
            S.UnmergedSurfaceTriangles, S.SkirtTriangles, Result.HalfVertices, S.BufferBytes, S.AllocatedMeshBytes, S.WorkerMs));
        for (int32 Level = 0; Level < LevelCount; ++Level)
        {
            Test.TestTrue(FString::Printf(TEXT("Level %d has candidate tiles"), Level), Result.CandidateLodTiles[Level] > 0);
        }
        Test.TestTrue(TEXT("Mixed LOD produced fractional transition vertices"), Result.HalfVertices > 0);
        if (bSeamFixture)
        {
            Test.TestEqual(TEXT("Five 1-block inputs were assigned once"), S.SourceVoxels, int64(5));
            Test.TestEqual(TEXT("Only one coarse cell has solid and water"), S.MixedCells, int64(1));
            Test.TestEqual(TEXT("Exactly three of four coarse side patches survive"), Result.SeamSolidArea, 6);
            Test.TestEqual(TEXT("Solid owns the 2 by 2 interface"), Result.SolidWaterFaceArea, 8);
            Test.TestEqual(TEXT("Water does not overlap the solid interface"), Result.WaterSolidFaceArea, 0);
        }
        else
        {
            Test.TestEqual(TEXT("Complete 128-chunk radius source"), S.SourceVoxels, int64(4096) * 4096);
            Test.TestTrue(TEXT("Skirts produced"), S.SkirtTriangles > 0);
            Test.TestTrue(TEXT("Greedy triangles take less than half the unmerged surface triangles"),
                S.Triangles * 2 < S.UnmergedSurfaceTriangles);
        }
        return true;
    }

private:
    FAutomationTestBase& Test;
    TFuture<FVerification> Future;
    bool bSeamFixture;
};

void QueueVerification(FAutomationTestBase& Test, FIntPoint Center, TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source, bool bSeam)
{
    TFuture<FBuildResult> Build = IMinecraftVoxelClipmapModule::Get().BuildAsync(Center, MoveTemp(Source));
    TFuture<FVerification> Verified = Async(EAsyncExecution::ThreadPool, [Build = MoveTemp(Build), Center, bSeam]() mutable
    {
        return Verify(Build.Consume(), Center, bSeam);
    });
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FWaitForClipmapTest>(Test, MoveTemp(Verified), bSeam));
}

class FClipmapFlight final : public IAutomationLatentCommand
{
public:
    FClipmapFlight(FAutomationTestBase& InTest, AVoxelClipmapActor& InClipmap, ACameraActor& InCamera, FString InEvidence)
        : Test(InTest), Clipmap(&InClipmap), Camera(&InCamera), Evidence(MoveTemp(InEvidence))
        , InitialResources(GetLiveTileResources() + GetLivePackedArenaResources()), TestStart(FPlatformTime::Seconds())
        , bCaptureImages(!FParse::Param(FCommandLine::Get(), TEXT("ClipmapProfileOnly"))) {}

    bool Update() override
    {
        const double Now = FPlatformTime::Seconds();
        if (TeardownTime > 0.0)
        {
            const bool bReleased = GetLiveTileResources() + GetLivePackedArenaResources() == InitialResources;
            if ((!bReleased || !Csv.IsReady()) && Now - TeardownTime < 15.0)
            {
                return false;
            }
            Test.TestTrue(TEXT("All tile RHI resource owners retired after scene removal"), bReleased);
            Test.TestTrue(TEXT("CSV profiler wrote the flight capture"), Csv.IsReady());
            if (bCaptureImages)
            {
                for (const TCHAR* Frame : {TEXT("warm"), TEXT("before-switch"), TEXT("after-switch"), TEXT("end-flight")})
                {
                    CheckTerrainCoverage(Frame);
                }
            }
            return true;
        }
        if (!Clipmap.IsValid() || !Camera.IsValid())
        {
            Test.AddError(TEXT("The flight world was destroyed during the render test."));
            return true;
        }
        const FStreamingStatus Status = Clipmap->GetStreamingStatus();
        if (StartTime == 0.0)
        {
            if (Status.CommittedLayouts != 0 && (!GShaderCompilingManager || !GShaderCompilingManager->IsCompiling())
                && ++WarmFrames >= 24)
            {
                Capture(TEXT("warm"));
                StartTime = Now;
                FCsvProfiler::Get()->BeginCapture(-1, Evidence, TEXT("flight"));
            }
            else if (Now - TestStart > 100.0)
            {
                Test.AddError(TEXT("Initial layout did not reach the scene."));
                Clipmap->Destroy();
                Camera->Destroy();
                return true;
            }
            return false;
        }

        bObservedRetirement |= Status.RetiringTiles > 0;
        bObservedReuse |= Status.ReusedTiles > 0;
        const double Time = Now - StartTime;
        const double DistanceBlocks = FMath::Min(Time, FlightSeconds) * SpeedBlocksPerSecond;
        Camera->SetActorLocation(InitialCamera + Direction * (DistanceBlocks * BlockCentimeters));
        if (Status.CommittedLayouts == 1 && Status.PendingUploads > 0 && Status.PendingUploads <= Clipmap->MaxTilesPerFrame
            && !bCapturedPreSwitch)
        {
            Capture(TEXT("before-switch"));
            bCapturedPreSwitch = true;
        }
        if (Status.CommittedLayouts >= 2 && !bCapturedPostSwitch)
        {
            Capture(TEXT("after-switch"));
            bCapturedPostSwitch = true;
        }
        if (Time >= FlightSeconds && EndFrame == 0)
        {
            Capture(TEXT("end-flight"));
            EndFrame = GFrameCounter;
        }
        if (EndFrame == 0 || GFrameCounter - EndFrame < 4)
        {
            return false;
        }

        Test.TestTrue(TEXT("The 128-chunk radius starts with at least 300 visible tiles"), Status.VisibleTiles >= 300);
        Test.TestTrue(TEXT("The player flew past the original radius"), DistanceBlocks / ChunkEdge > RadiusChunks);
        Test.TestTrue(TEXT("Streaming committed multiple layouts"), Status.CommittedLayouts >= 3);
        Test.TestTrue(TEXT("Streaming retired tiles and reused equivalent geometry"), bObservedRetirement && bObservedReuse);
        Test.TestEqual(TEXT("The upload rate reached the cap without exceeding it"), Status.PeakUploadsPerFrame, Clipmap->MaxTilesPerFrame);
        const FLodLayoutStatus Layout = Clipmap->GetLodLayoutStatus();
        if (Layout.CommittedBuild.Backend == EClipmapBackend::PackedArena)
        {
            Test.TestTrue(TEXT("Packed ring proxy count fits the selected clipmap rings"),
                Layout.Packed.RingProxies > 0 && Layout.Packed.RingProxies <= LevelCount);
            Test.TestTrue(TEXT("Main-view brick culling submits a nonempty strict subset"),
                Layout.Packed.ViewVisibleSubBricks > 0 && Layout.Packed.ViewVisibleSubBricks < Layout.Packed.ResidentSubBricks);
            Test.TestTrue(TEXT("GPU staging stays inside its fixed ring"),
                Layout.Packed.StagingPeakInFlightBytes > 0 && Layout.Packed.StagingPeakInFlightBytes <= ClipmapStagingBytes);
            Test.AddInfo(FString::Printf(TEXT("Packed flight rings=%d view_bricks=%d/%d view_quads=%lld/%lld arena_used=%lld ")
                TEXT("arena_reserve=%lld staging_peak=%lld fragmentation=%.5f hzb_culled_tiles=%d"),
                Layout.Packed.RingProxies, Layout.Packed.ViewVisibleSubBricks, Layout.Packed.ResidentSubBricks,
                Layout.Packed.ViewVisibleQuads, Layout.Packed.ResidentQuads, Layout.Packed.ArenaUsedBytes,
                Layout.Packed.ArenaReservedBytes, Layout.Packed.StagingPeakInFlightBytes, Layout.Packed.ArenaFragmentation,
                Layout.Packed.HzbCulledTiles));
        }
        Test.AddInfo(FString::Printf(TEXT("DX12/SM6 radius=%d speed=%.0f blocks/s distance=%.1f chunks layouts=%d "
            "visible=%d peak=%d tiles/frame output=%s"), RadiusChunks, SpeedBlocksPerSecond, DistanceBlocks / ChunkEdge,
            Status.CommittedLayouts, Status.VisibleTiles, Status.PeakUploadsPerFrame, *Evidence));
        Csv = FCsvProfiler::Get()->EndCapture();
        Clipmap->Destroy();
        Camera->Destroy();
        TeardownTime = Now;
        return false;
    }

    static inline const FVector InitialCamera{80.0 * BlockCentimeters, 48.0 * BlockCentimeters, 190.0 * BlockCentimeters};
    static inline const FVector Direction = FVector(0.96, -0.28, 0).GetSafeNormal();

private:
    void CheckTerrainCoverage(const TCHAR* Name)
    {
        FImage Image;
        if (!FImageUtils::LoadImage(*(Evidence / (FString(Name) + TEXT(".png"))), Image))
        {
            Test.AddError(FString::Printf(TEXT("Missing viewport image %s"), Name));
            return;
        }
        Image.ChangeFormat(ERawImageFormat::BGRA8, EGammaSpace::sRGB);
        const TArrayView64<const FColor> Pixels = Image.AsBGRA8();
        int32 Terrain = 0, Samples = 0;
        for (int32 Y = Image.SizeY * 3 / 5; Y < Image.SizeY * 9 / 10; Y += 4)
        {
            for (int32 X = Image.SizeX / 10; X < Image.SizeX * 9 / 10; X += 4)
            {
                const FColor Color = Pixels[int64(Y) * Image.SizeX + X];
                // Match the fixture's green/blue chroma, including terrain darkened by baked SkyLight.
                // Black background and neutral UI have neither signal.
                const int32 GreenOrBlue = FMath::Max(Color.G, Color.B);
                Terrain += GreenOrBlue > 8 && GreenOrBlue - Color.R >= FMath::Max(4, GreenOrBlue / 4);
                ++Samples;
            }
        }
        const double Fraction = double(Terrain) / FMath::Max(1, Samples);
        Test.TestTrue(FString::Printf(TEXT("%s ground coverage %.2f%%"), Name, Fraction * 100.0), Fraction > 0.98);
    }

    void Capture(const TCHAR* Name) const
    {
        if (!bCaptureImages)
        {
            return;
        }
        CSV_CUSTOM_STAT_GLOBAL(ClipmapScreenshot, 1, ECsvCustomStatOp::Accumulate);
        FScreenshotRequest::RequestScreenshot(Evidence / (FString(Name) + TEXT(".png")), false, false);
    }

    static constexpr double FlightSeconds = 18.0;
    static constexpr double SpeedBlocksPerSecond = 192.0;
    FAutomationTestBase& Test;
    TWeakObjectPtr<AVoxelClipmapActor> Clipmap;
    TWeakObjectPtr<ACameraActor> Camera;
    FString Evidence;
    TSharedFuture<FString> Csv;
    const int32 InitialResources;
    const double TestStart;
    const bool bCaptureImages;
    double StartTime = 0.0;
    double TeardownTime = 0.0;
    uint64 EndFrame = 0;
    int32 WarmFrames = 0;
    bool bObservedRetirement = false;
    bool bObservedReuse = false;
    bool bCapturedPreSwitch = false;
    bool bCapturedPostSwitch = false;
};

UWorld* FindGameWorld()
{
    for (const FWorldContext& Context : GEngine->GetWorldContexts())
    {
        if (Context.WorldType == EWorldType::Game) return Context.World();
    }
    return nullptr;
}

class FVerifyClipmapBackendSwitch final : public IAutomationLatentCommand
{
public:
    FVerifyClipmapBackendSwitch(FAutomationTestBase& InTest, AVoxelClipmapActor& InActor, ACameraActor& InCamera,
        IConsoleVariable& InBackend)
        : Test(InTest), Actor(InActor), Camera(InCamera), Backend(InBackend), OriginalValue(Backend.GetInt())
    {
        Backend.Set(0, ECVF_SetByConsole);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() > Deadline)
        {
            Test.AddError(TEXT("Timed out while switching clipmap backends."));
            return Finish();
        }
        const FStreamingStatus Stream = Actor.GetStreamingStatus();
        const FLodLayoutStatus Layout = Actor.GetLodLayoutStatus();
        if (State == EState::Legacy && Stream.CommittedLayouts == 1)
        {
            Test.TestTrue(TEXT("Console starts Legacy tile rendering"), Layout.CommittedBuild.Backend == EClipmapBackend::Legacy);
            Actor.SetLayoutLocked(true);
            Backend.Set(1, ECVF_SetByConsole);
            CheckLockedFrame = GFrameCounter + 30;
            State = EState::Locked;
        }
        else if (State == EState::Locked && GFrameCounter >= CheckLockedFrame)
        {
            Test.TestTrue(TEXT("A layout lock keeps the committed backend"),
                Stream.CommittedLayouts == 1 && Layout.CommittedBuild.Backend == EClipmapBackend::Legacy);
            Actor.SetLayoutLocked(false);
            State = EState::Packed;
        }
        else if (State == EState::Packed && Stream.CommittedLayouts >= 2)
        {
            Test.TestTrue(TEXT("Console change installs PackedArena after unlock"),
                Layout.CommittedBuild.Backend == EClipmapBackend::PackedArena && Layout.Packed.RingProxies > 0);
            Backend.Set(0, ECVF_SetByConsole);
            State = EState::BackToLegacy;
        }
        else if (State == EState::BackToLegacy && Stream.CommittedLayouts >= 3)
        {
            Test.TestTrue(TEXT("Console switches back to Legacy and detaches the ring proxies"),
                Layout.CommittedBuild.Backend == EClipmapBackend::Legacy && Layout.Packed.RingProxies == 0);
            return Finish();
        }
        return false;
    }

private:
    enum class EState : uint8 { Legacy, Locked, Packed, BackToLegacy };

    bool Finish()
    {
        Backend.Set(OriginalValue, ECVF_SetByConsole);
        Actor.Destroy();
        Camera.Destroy();
        return true;
    }

    FAutomationTestBase& Test;
    AVoxelClipmapActor& Actor;
    ACameraActor& Camera;
    IConsoleVariable& Backend;
    const int32 OriginalValue;
    double Deadline = FPlatformTime::Seconds() + 90.0;
    uint64 CheckLockedFrame = 0;
    EState State = EState::Legacy;
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapFullRadiusTest, "MinecraftVoxelClipmap.FullRadius",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapFullRadiusTest::RunTest(const FString& Parameters)
{
    QueueVerification(*this, FIntPoint(-3, 5), MakeShared<FTerrainFixture, ESPMode::ThreadSafe>(), false);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapMixedLodTest, "MinecraftVoxelClipmap.MixedLod",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapMixedLodTest::RunTest(const FString& Parameters)
{
    QueueVerification(*this, FIntPoint::ZeroValue, MakeShared<FSeamFixture, ESPMode::ThreadSafe>(), true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapQuadAbiTest, "MinecraftVoxelClipmap.Packed.QuadABI",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapQuadAbiTest::RunTest(const FString& Parameters)
{
    for (uint16 Material = 0; Material < 4096; ++Material)
    {
        const FIntVector Position(Material & 31, (Material >> 5) & 31, int32(Material % 2) * 31);
        const int32 SpanU = (Material & 31) + 1;
        const int32 SpanV = 32 - ((Material >> 5) & 31);
        const EFace Face = EFace(Material % 6);
        const uint8 Sky = Material & 15;
        const uint16 Tint = 4095 - Material;
        const uint8 Ao = Material & 255;
        const FPackedClipmapQuad Quad = FPackedClipmapQuad::Pack(Position, SpanU, SpanV, Face, Sky, Material, Tint, Ao);
        if (Quad.GetPosition() != Position || Quad.GetSpanU() != SpanU || Quad.GetSpanV() != SpanV
            || Quad.GetFace() != Face || Quad.GetSkyLight() != Sky || Quad.GetMaterialId() != Material
            || Quad.GetBiomeTint() != Tint || Quad.GetCornerAo() != Ao)
        {
            AddError(FString::Printf(TEXT("ABI round-trip failed at material %u."), uint32(Material)));
            return false;
        }
    }
    const FPackedClipmapQuad Upper = FPackedClipmapQuad::Pack(FIntVector(31), 32, 32, EFace::NegativeZ, 15, 4095, 4095, 255);
    TestEqual(TEXT("Exact position/span/direction/light bit layout"), Upper.Word0, 0xFBFFFFFFu);
    TestEqual(TEXT("Exact material/tint/AO bit layout"), Upper.Word1, MAX_uint32);
    for (uint8 FaceId = 0; FaceId < 6; ++FaceId)
    {
        const int32 Axis = FaceId / 2;
        const EFace Face = EFace(FaceId);
        for (uint8 Ao : {uint8(0xCC), uint8(0x33)})
        {
            const auto Quad = FPackedClipmapQuad::Pack(FIntVector::ZeroValue, 1, 32, Face, 15, 0, 4095, Ao);
            FIntVector Corners[4];
            for (uint32 Slot = 0; Slot < 4; ++Slot) Corners[Slot] = PackedCornerPosition(Quad, GetPackedClipmapCorner(Ao, Face, Slot));
            for (int32 First : {0, 3})
            {
                const FVector A(Corners[ClipmapQuadIndices[First]]);
                const FVector B(Corners[ClipmapQuadIndices[First + 1]]);
                const FVector C(Corners[ClipmapQuadIndices[First + 2]]);
                const FVector Normal = FVector::CrossProduct(B - A, C - A);
                TestTrue(TEXT("Shared triangle indices have outward Minecraft winding"), Normal[Axis] * (FaceId & 1 ? -1 : 1) > 0);
            }
            const uint8 C1 = GetPackedClipmapCorner(Ao, Face, 1), C2 = GetPackedClipmapCorner(Ao, Face, 2);
            TestTrue(TEXT("Shared diagonal preserves Legacy AO"), (C1 & 1) == (Ao == 0x33) && (C1 ^ C2) == 2);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapArenaAllocatorTest, "MinecraftVoxelClipmap.Packed.ArenaFreeList",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapArenaAllocatorTest::RunTest(const FString& Parameters)
{
    const uint32 Page = ClipmapArenaPageBytes;
    FClipmapArenaFreeList Arena(8 * Page);
    FClipmapArenaRange A, B, C, D, E;
    if (!TestTrue(TEXT("Interleaved arena allocations fill the slab"), Arena.Allocate(Page, A) && Arena.Allocate(3 * Page, B)
        && Arena.Allocate(2 * Page, C) && Arena.Allocate(2 * Page, D)))
    {
        return false;
    }
    TestFalse(TEXT("A full arena rejects allocations"), Arena.Allocate(Page, E));
    Arena.Free(B);
    Arena.Free(D);
    TestEqual(TEXT("Fragmented free total"), Arena.GetFreeSize(), 5 * Page);
    TestEqual(TEXT("Fragmented largest block"), Arena.GetLargestFree(), 3 * Page);
    TestFalse(TEXT("Nonadjacent free blocks cannot form a single allocation"), Arena.Allocate(4 * Page, E));
    Arena.Free(C);
    TestEqual(TEXT("Both adjacent free blocks coalesce"), Arena.GetLargestFree(), 7 * Page);
    if (!TestTrue(TEXT("A merged 28 KiB range can be reused"), Arena.Allocate(7 * Page, E))) return false;
    TestEqual(TEXT("Coalesced range starts after A"), E.Start, Page);
    Arena.Free(A);
    Arena.Free(E);
    TestEqual(TEXT("All pages restored"), Arena.GetLargestFree(), 8 * Page);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapArenaEqualSizeRetirementTest, "MinecraftVoxelClipmap.Packed.ArenaEqualSizeRetirement",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapArenaEqualSizeRetirementTest::RunTest(const FString&)
{
    constexpr uint32 Unit = ClipmapExternalArenaGeometryAlignment;
    FClipmapArenaFreeList Geometry(5 * Unit);
    FClipmapArenaRange Pieces[5];
    for (FClipmapArenaRange& Piece : Pieces)
        if (!TestTrue(TEXT("Fill the slab in address order"), Geometry.Allocate(Unit, Piece))) return false;
    Geometry.Free(Pieces[0]);
    Geometry.Free(Pieces[3]);

    FClipmapArenaRange Waiting;
    for (int32 Attempt = 0; Attempt < 8; ++Attempt)
        TestFalse(TEXT("Separated ranges cannot fit a contiguous request"), Geometry.Allocate(2 * Unit, Waiting));
    TestEqual(TEXT("A failed scan records the exact largest range"), Geometry.GetLargestFree(), Unit);
    const uint32 FreeBeforeReplacement = Geometry.GetFreeSize();

    FClipmapArenaRange Replacement;
    if (!TestTrue(TEXT("The failed larger request leaves smaller first-fit allocations available"),
        Geometry.Allocate(Unit, Replacement))) return false;
    TestEqual(TEXT("The equal-sized replacement uses the first range"), Replacement.Start, Pieces[0].Start);
    TestFalse(TEXT("The old range still occupies the slab"), Geometry.Allocate(2 * Unit, Waiting));

    Geometry.Free(Pieces[2]);
    TestEqual(TEXT("The equal-sized replacement creates no net free bytes"), Geometry.GetFreeSize(), FreeBeforeReplacement);
    TestEqual(TEXT("The old range joins its neighbor into one contiguous span"), Geometry.GetLargestFree(), 2 * Unit);
    if (!TestTrue(TEXT("Coalescing invalidates the failed request's upper bound"),
        Geometry.Allocate(2 * Unit, Waiting))) return false;
    TestEqual(TEXT("First-fit reuses the merged span"), Waiting.Start, Pieces[2].Start);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapPackedTerrainTest, "MinecraftVoxelClipmap.Packed.Geometry128AndTopology",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapPackedTerrainTest::RunTest(const FString& Parameters)
{
    const auto Future = MakeShared<TFuture<FPackedGeometryEvidence>>(Async(EAsyncExecution::ThreadPool, VerifyPackedTerrain));
    ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Future]
    {
        if (!Future->IsReady()) return false;
        const FPackedGeometryEvidence Evidence = Future->Consume();
        if (!Evidence.Error.IsEmpty())
        {
            AddError(Evidence.Error);
            return true;
        }
        const double Reduction = 1.0 - double(Evidence.Packed.BufferBytes) / FMath::Max<int64>(1, Evidence.LegacyGpuBytes);
        AddInfo(FString::Printf(TEXT("radius=128 legacy_gpu=%lld packed_gpu_including_bricks=%lld reduction_pct=%.4f ")
            TEXT("legacy_cpu_peak=%lld packed_cpu_peak=%lld packed_quads=%lld sub_bricks=%d"),
            Evidence.LegacyGpuBytes, Evidence.Packed.BufferBytes, 100.0 * Reduction,
            Evidence.Legacy.StagingMemoryBytes, Evidence.Packed.StagingMemoryBytes, Evidence.Packed.PackedQuads,
            Evidence.Packed.PackedSubBricks));
        TestTrue(TEXT("Packed quads and brick metadata reduce Legacy GPU payload by at least 70 percent"), Reduction >= 0.70);
        TestEqual(TEXT("The two backends sampled the same occupied source voxels"), Evidence.Packed.SourceVoxels, Evidence.Legacy.SourceVoxels);
        TestTrue(TEXT("Ordinary quads include downward skirts"), Evidence.Packed.SkirtTriangles > 0);
        TestTrue(TEXT("The mixed LOD fixture includes an exact half-grid brick"), Evidence.bHalfGrid);
        TestEqual(TEXT("Only three of four coarse side patches survive"), Evidence.SeamSolidArea, 3);
        TestEqual(TEXT("Solid owns the mixed water interface"), Evidence.SolidWaterArea, 4);
        TestEqual(TEXT("Water does not duplicate the solid side"), Evidence.WaterSolidArea, 0);
        TestTrue(TEXT("Neighbor occupancy supplies all four AO values across a tile boundary"), Evidence.bFindRealAo);
        TestTrue(TEXT("Negative coordinates and the top of the 384-block range survive"), Evidence.bFindTop);
        TestTrue(TEXT("Water keeps bottom-world origin and saved water height metadata"), Evidence.bFindSaveWater);
        return true;
    }));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapRenderFlightTest, "MinecraftVoxelClipmap.RenderFlight",
    EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FClipmapRenderFlightTest::RunTest(const FString& Parameters)
{
    UWorld* World = FindGameWorld();
    APlayerController* Player = World ? World->GetFirstPlayerController() : nullptr;
    if (!Player || !World->Scene || World->Scene->GetShaderPlatform() != SP_PCD3D_SM6)
    {
        AddError(TEXT("Run the flight in a standalone DX12/SM6 game with a local player."));
        return false;
    }
    const IConsoleVariable* Hzb = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HZBOcclusion"));
    if (!Hzb || Hzb->GetInt() == 0)
    {
        AddError(TEXT("Enable r.HZBOcclusion before running the flight."));
        return false;
    }
    AVoxelClipmapActor* Clipmap = World->SpawnActor<AVoxelClipmapActor>();
    const FRotator ViewRotation(-38.0, FClipmapFlight::Direction.Rotation().Yaw, 0.0);
    ACameraActor* Camera = World->SpawnActor<ACameraActor>(FClipmapFlight::InitialCamera, ViewRotation);
    if (!Clipmap || !Camera)
    {
        AddError(TEXT("Failed to spawn the clipmap actor or its flight camera."));
        return false;
    }
    Player->SetViewTarget(Camera);
    Clipmap->CameraTarget = Camera;
    Clipmap->SetVoxelSource(MakeShared<FTerrainFixture, ESPMode::ThreadSafe>(true, true));
    FString Evidence;
    if (!FParse::Value(FCommandLine::Get(), TEXT("ClipmapEvidence="), Evidence))
    {
        Evidence = FPaths::ProjectSavedDir() / TEXT("ClipmapFlight");
    }
    Evidence = FPaths::ConvertRelativePathToFull(Evidence);
    IFileManager::Get().MakeDirectory(*Evidence, true);
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FClipmapFlight>(*this, *Clipmap, *Camera, MoveTemp(Evidence)));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapBackendSwitchTest, "MinecraftVoxelClipmap.BackendSwitch",
    EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FClipmapBackendSwitchTest::RunTest(const FString& Parameters)
{
    UWorld* World = FindGameWorld();
    APlayerController* Player = World ? World->GetFirstPlayerController() : nullptr;
    IConsoleVariable* Backend = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VoxGlint.Clipmap.Backend"));
    if (!Player || !Backend || !World->Scene || World->Scene->GetShaderPlatform() != SP_PCD3D_SM6)
    {
        AddError(TEXT("Run the backend switch test in a standalone DX12/SM6 game."));
        return false;
    }
    AVoxelClipmapActor* Clipmap = World->SpawnActor<AVoxelClipmapActor>();
    ACameraActor* Camera = World->SpawnActor<ACameraActor>(FVector(-400, 400, 33000), FRotator(-45, 0, 0));
    if (!Clipmap || !Camera)
    {
        AddError(TEXT("Failed to spawn the backend-switch fixture."));
        return false;
    }
    Player->SetViewTarget(Camera);
    Clipmap->CameraTarget = Camera;
    Clipmap->SetVoxelSource(MakeShared<FTopAoFixture, ESPMode::ThreadSafe>());
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FVerifyClipmapBackendSwitch>(*this, *Clipmap, *Camera, *Backend));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapToroidalTest, "MinecraftVoxelClipmap.P1C.ToroidalNegativeHysteresis",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapToroidalTest::RunTest(const FString&)
{
    FToroidalRingPageTable Table;
    Table.Initialize(16);
    Table.SetBounds(FIntRect(-8, -8, 8, 8));
    TestEqual(TEXT("Mathematical positive modulo across negative worlds"), Table.PositiveMod(-17, 16), 15);
    TestEqual(TEXT("Negative coordinate wraps to its fixed slot"), Table.GetSlotIndex(FIntPoint(-1, -1)), 255);
    const auto Preserved = Table.GetSlot(FIntPoint(-7, -7));
    const auto Evicted = Table.GetSlot(FIntPoint(-8, -7));
    const uint64 PreservedAt = Preserved->Load();
    const uint64 EvictedAt = Evicted->Load();
    const int32 Kept = Table.SetBounds(FIntRect(-7, -8, 9, 8));
    TestTrue(TEXT("At least 85 percent of slots reused for a one-column shift"), Kept * 100 >= 256 * 85);
    TestEqual(TEXT("Retained slots preserve generation"), Preserved->Load(), PreservedAt);
    TestEqual(TEXT("Only leaving slots bump generation"), Evicted->Load(), EvictedAt + 1);
    TestEqual(TEXT("Default hysteresis includes half a tile"), Table.Snap(-10, 4, -8, 0.5), -8);
    TestEqual(TEXT("Cross the negative threshold"), Table.Snap(-11, 4, -8, 0.5), -12);
    TestEqual(TEXT("Repeated threshold motion stays on snapped side"), Table.Snap(-10, 4, -12, 0.5), -12);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapPriorityTest, "MinecraftVoxelClipmap.P1C.CoarseAndViewPriority",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapPriorityTest::RunTest(const FString&)
{
    FClipmapStreamView View;
    View.Position = FVector(16, 16, 16);
    View.MinY = 0;
    View.Direction = FVector(1, 0, 0);
    View.Velocity = FVector(0, 0, 1);
    const FClipmapPageKey Front{{FIntVector(4, 0, 0), 0}, false};
    const FClipmapPageKey Rear{{FIntVector(-4, 0, 0), 0}, false};
    const FClipmapPageKey Coarse{{FIntVector(-4, 0, 0), 4}, true};
    TestTrue(TEXT("Coarse bootstrap beats the higher-detail view cone"),
        ScoreClipmapPage(Coarse, View, true) > ScoreClipmapPage(Front, View, true));
    TestTrue(TEXT("Offscreen coarse loses its startup preference after the coarse gate"),
        ScoreClipmapPage(Coarse, View, false) < ScoreClipmapPage(Front, View, false));
    TestTrue(TEXT("View cone takes precedence"), ScoreClipmapPage(Front, View, false) > ScoreClipmapPage(Rear, View, false));
    const FClipmapPageKey Ahead{{FIntVector(4, 0, 2), 0}, false};
    const FClipmapPageKey Behind{{FIntVector(4, 0, -2), 0}, false};
    TestTrue(TEXT("Equal-range visible motion direction sorts first"),
        ScoreClipmapPage(Ahead, View, false) > ScoreClipmapPage(Behind, View, false));
    View.Position.Y = 168;
    View.Velocity = FVector::ZeroVector;
    const FClipmapPageKey Sea{{FIntVector(12, 1, 0), 0}, false};
    const FClipmapPageKey Sky{{FIntVector(12, 8, 0), 0}, false};
    TestTrue(TEXT("At equal distance surface pages precede high sky pages"),
        ScoreClipmapPage(Sea, View, false) > ScoreClipmapPage(Sky, View, false));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapStreamEpochTest, "MinecraftVoxelClipmap.P1C.TeleportEpochCancellation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapStreamEpochTest::RunTest(const FString&)
{
    FToroidalRingPageTable Table;
    Table.Initialize(8);
    auto Epoch = MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(1);
    auto Revision = MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(1);
    FClipmapArenaFreeList Arena(32 * ClipmapArenaPageBytes);
    TArray<FClipmapPageTicket> Old;
    for (int32 Iteration = 0; Iteration < 23; ++Iteration)
    {
        const FIntPoint At(-128 * Iteration, 128 * Iteration);
        Table.SetBounds(FIntRect(At, At + FIntPoint(8)));
        auto Slot = Table.GetSlot(At);
        FClipmapPageTicket New{Epoch, Slot, Revision, Epoch->Load(), Slot->Load(), Revision->Load(), 0, Table.GetSlotIndex(At)};
        TestTrue(TEXT("Current token can enter every stage"), New.IsCurrent());
        FClipmapArenaRange Allocation;
        TestTrue(TEXT("Each transfer fits the unchanged arena"), Arena.Allocate(ClipmapArenaPageBytes, Allocation));
        Table.Invalidate();
        TestFalse(TEXT("A teleport invalidates uploads before changing world"), New.IsCurrent());
        Epoch->IncrementExchange();
        Old.Add(New);
        Arena.Free(Allocation);
    }
    for (const auto& Ticket : Old) TestFalse(TEXT("No old-world token survives"), Ticket.IsCurrent());
    TestEqual(TEXT("Retired arena bytes coalesce"), Arena.GetLargestFree(), Arena.GetCapacity());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapStreamPressureTest, "MinecraftVoxelClipmap.P1C.PressureHysteresisAndStrict",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapStreamPressureTest::RunTest(const FString&)
{
    using F = FClipmapPressure::EDecision;
    using P = ELodExecutionPolicy;
    FClipmapPressure Policy;
    TestTrue(TEXT("Transient pressure is held"), Policy.Observe(1.0, true, false, P::GameMode) == F::None);
    TestTrue(TEXT("No repeated degrade before two seconds"), Policy.Observe(2.9, true, false, P::GameMode) == F::None);
    TestTrue(TEXT("Persistent pressure degrades"), Policy.Observe(3.0, true, false, P::GameMode) == F::Reduce);
    TestTrue(TEXT("No immediate upgrade"), Policy.Observe(4.0, false, true, P::GameMode) == F::None);
    TestTrue(TEXT("Headroom must persist"), Policy.Observe(11.9, false, true, P::GameMode) == F::None);
    TestTrue(TEXT("Sustained headroom permits re-upgrade"), Policy.Observe(12.0, false, true, P::GameMode) == F::Restore);
    TestTrue(TEXT("Strict budget failure rejects instead of reducing quality"),
        Policy.Observe(13.0, true, false, P::StrictCaptureMode) == F::Reject);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapWaterReceiverTest, "MinecraftVoxelClipmap.Water.FineWaterReceiver",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FClipmapWaterReceiverTest::RunTest(const FString&)
{
    FPyramidBrick Source;
    Source.Cells.SetNumZeroed(TileCells);
    const uint32 Sand = MakePyramidMaterial(0x1fd9cca0u | MaterialOpaque, 10, false, true);
    const uint32 Water = MakePyramidMaterial(0x1f976338u | MaterialWater, 10, false, true);
    for (int32 X = 2; X <= 5; ++X) Source.Cells[CellIndex(FIntVector(X, 25, 4))].Solid = Sand;
    for (int32 X = 2; X <= 3; ++X) Source.Cells[CellIndex(FIntVector(X, 26, 4))].Water = Water;
    Source.Cells[CellIndex(FIntVector(5, 27, 4))].Water = Water; // An air gap above this bed.
    Source.Cells[CellIndex(FIntVector(14, 27, 8))].Solid = Sand;
    Source.Cells[CellIndex(FIntVector(14, 26, 8))].Water = Water; // The 14/16 top lies below the ceiling.
    for (int32 Z : {8, 9})
    {
        Source.Cells[CellIndex(FIntVector(10, 25, Z))].Solid = Sand;
        Source.Cells[CellIndex(FIntVector(11, 25, Z))].Water = Water;
    }
    Source.Cells[CellIndex(FIntVector(11, 26, 8))].Water = Water;

    // The reserved coarse contact code must never decode an existing slope
    // as wet, and all sixteen original light levels must survive the marker.
    for (uint8 Level = 0; Level < 16; ++Level)
    {
        for (int32 U = -1; U <= 1; ++U)
        for (int32 V = -1; V <= 1; ++V)
            TestFalse(TEXT("Ordinary light slopes never tag a water contact"),
                IsClipmapCoarseWaterContact(PackClipmapFaceLight(Level, U, V)));
        const uint8 Code = Level | ClipmapCoarseWaterContact;
        TestTrue(TEXT("Coarse contact preserves the full light nibble"),
            IsClipmapCoarseWaterContact(Code) && (Code & 15u) == Level);
    }
    {
        FBuildResult Result;
        Result.Settings.Backend = EClipmapBackend::PackedArena;
        FLayout Layout;
        Layout.MinY = 0;
        Layout.Height = 64;
        Layout.bUseSaveWaterSurfaces = true;
        FWorkingTile Tile;
        Tile.Key = {FIntVector::ZeroValue, 1};
        Tile.Origin = FIntVector::ZeroValue;
        DecodePyramidBrick(Source, Tile, FIntRect(0, 0, 64, 64), true, true, Result.Stats);
        Layout.FindStreamTile = [&Tile](const FIntVector& World) -> const FWorkingTile*
        {
            return World.GetMin() >= 0 && World.GetMax() < 64 ? &Tile : nullptr;
        };
        FBuildMemoryTracker Memory{Result};
        FMeshScratch Scratch;
        if (!TestTrue(TEXT("Build a coarse shoreline"), MeshTile(Layout, Tile, Scratch, Memory))
            || !TestEqual(TEXT("One shoreline tile"), Result.Tiles.Num(), 1)) return false;
        const auto& Packed = *Result.Tiles[0].Packed;
        int32 Wet = 0, Dry = 0;
        for (const auto& Brick : Packed.Bricks)
        {
            if (Brick.Channel != EChannel::Solid) continue;
            TestFalse(TEXT("Coarse contact cannot enable fine caustics"), Brick.bWaterReceiver);
            if (!TestTrue(TEXT("Unlit bed carries a contact tail"), Brick.LightWordOffset != INDEX_NONE)) return false;
            for (int32 I = 0; I < Brick.QuadCount; ++I)
            {
                const auto& Quad = Packed.Quads[Brick.FirstQuad + I];
                const FIntVector P = Quad.GetPosition();
                if (Quad.GetFace() != EFace::PositiveY || P.Y != 25 || P.Z != 4) continue;
                const int32 Byte = (Brick.FirstQuad & 3) + I;
                const uint32 Word = Packed.BlockLightWords[Brick.LightWordOffset + Byte / 4];
                const uint8 Code = uint8(Word >> (8 * (Byte & 3)));
                if (IsClipmapCoarseWaterContact(Code)) Wet += Quad.GetSpanV();
                else Dry += Quad.GetSpanV();
                TestEqual(TEXT("Only actual submerged tops fade"), IsClipmapCoarseWaterContact(Code), P.X < 4);
            }
        }
        TestEqual(TEXT("Both wet cells retain coverage metadata"), Wet, 2);
        TestEqual(TEXT("Dry bank and air gap remain solid"), Dry, 2);
    }

    const struct { FIntVector Point; EFace Face; bool bWaterReceiver; } Probes[] =
    {
        {{5, 52, 9}, EFace::PositiveY, true}, {{7, 52, 9}, EFace::PositiveY, true},
        {{9, 52, 9}, EFace::PositiveY, false}, {{11, 52, 9}, EFace::PositiveY, false},
        {{29, 54, 17}, EFace::NegativeY, false}, {{22, 51, 17}, EFace::PositiveX, true},
        {{22, 51, 19}, EFace::PositiveX, false},
    };
    const TAtomic<bool> Stop{false};
    for (const auto Backend : {EClipmapBackend::Legacy, EClipmapBackend::PackedArena})
    {
        const bool bPacked = Backend == EClipmapBackend::PackedArena;
        FBuildResult Result;
        Result.Settings.Backend = Backend;
        FLayout Layout;
        Layout.MinY = -64;
        Layout.Height = 384;
        Layout.bUseSaveWaterSurfaces = true;
        FWorkingTile& Tile = Layout.Tiles.AddDefaulted_GetRef();
        Tile.Key = {FIntVector(4, 3, 0), 0};
        Tile.Origin = {128, 32, 0};
        DecodePyramidBrick(Source, Tile, FIntRect(128, 0, 160, 32), true, bPacked, Result.Stats);
        Layout.FindStreamTile = [&Tile](const FIntVector& World) -> const FWorkingTile*
        {
            const FIntVector Local = World - Tile.Origin;
            return Local.GetMin() >= 0 && Local.GetMax() < TileEdge ? &Tile : nullptr;
        };
        FBuildMemoryTracker Memory{Result};
        FMeshScratch Scratch;
        if (!TestTrue(TEXT("Build the actual fine terrain vertex buffers"), MeshTile(Layout, Tile, Scratch, Memory)
            && BuildMeshes(Layout, Memory, {Stop, {}})) || !TestEqual(TEXT("One receiver fixture tile"), Result.Tiles.Num(), 1)) return false;

        bool Found[UE_ARRAY_COUNT(Probes)]{};
        const auto CheckFace = [&](FIntVector Min, FIntVector Max, EFace Face, bool bWaterReceiver)
        {
            const int32 Axis = int32(Face) / 2, U = (Axis + 1) % 3, V = (Axis + 2) % 3;
            for (int32 I = 0; I < UE_ARRAY_COUNT(Probes); ++I)
            {
                const auto& Probe = Probes[I];
                const auto& P = Probe.Point;
                if (Face != Probe.Face || P[Axis] != Min[Axis] || P[U] <= Min[U] || P[U] >= Max[U]
                    || P[V] <= Min[V] || P[V] >= Max[V]) continue;
                Found[I] = true;
                TestEqual(FString::Printf(TEXT("%s receiver probe %d"), bPacked ? TEXT("Packed") : TEXT("Legacy"), I),
                    bWaterReceiver, Probe.bWaterReceiver);
            }
        };
        const FTileMesh& Mesh = Result.Tiles[0];
        if (bPacked)
        {
            if (!TestTrue(TEXT("The receiver fixture uses PackedArena"), Mesh.Packed.IsValid())) return false;
            const auto& Packed = *Mesh.Packed;
            int32 ReceiverBricks = 0;
            for (const auto& Brick : Packed.Bricks)
            {
                ReceiverBricks += Brick.bWaterReceiver;
                if (Brick.Channel != EChannel::Solid)
                {
                    TestFalse(TEXT("Water geometry never receives a solid-bed marker"), Brick.bWaterReceiver);
                    continue;
                }
                const int32 Step = Brick.Gpu.SignedVoxelSize;
                for (int32 I = 0; I < Brick.QuadCount; ++I)
                {
                    const auto& Quad = Packed.Quads[Brick.FirstQuad + I];
                    const EFace Face = Quad.GetFace();
                    const int32 Axis = int32(Face) / 2;
                    FIntVector Min = (Brick.Gpu.BrickWorldOrigin - Tile.Origin + Quad.GetPosition() * Step) * 2;
                    Min[Axis] += (int32(Face) & 1) == 0 ? 2 * Step : 0;
                    FIntVector Max = Min;
                    Max[(Axis + 1) % 3] += 2 * Quad.GetSpanU() * Step;
                    Max[(Axis + 2) % 3] += 2 * Quad.GetSpanV() * Step;
                    CheckFace(Min, Max, Face, Brick.bWaterReceiver);
                }
            }
            TestEqual(TEXT("All merged wet quads share one fine solid receiver brick"), ReceiverBricks, 1);

            const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
            const FString Cache = FPaths::CreateTempFilename(*Directory, TEXT("WaterReceiver"), TEXT(".vglod"));
            ON_SCOPE_EXIT { IFileManager::Get().Delete(*Cache); };
            FTileMesh Reloaded;
            Reloaded.Key = Mesh.Key;
            Reloaded.Origin = Mesh.Origin;
            if (TestTrue(TEXT("Fine receiver saves to the stream cache"), SaveStreamTile(Cache, 42, Mesh, [] { return true; }))
                && TestTrue(TEXT("Fine receiver reloads the saved stream cache"), RestoreStreamTile(Cache, 42, Reloaded))
                && TestTrue(TEXT("The cache restores packed geometry"), Reloaded.Packed.IsValid()))
            {
                TestTrue(TEXT("The cached wet brick retains its size and channel"), Reloaded.Packed->Bricks.ContainsByPredicate(
                    [](const auto& Brick) { return Brick.bWaterReceiver && Brick.Gpu.SignedVoxelSize == 1 && Brick.Channel == EChannel::Solid; }));
            }
            const uint32 Descriptor = PackClipmapBrickStepAndLight(1, 1024u, true);
            TestEqual(TEXT("A reserved fine step code identifies the wet solid brick"), Descriptor & 63u, PackedClipmapWaterReceiverStepCode);
            TestEqual(TEXT("The receiver leaves the light word delta intact"), Descriptor >> 6u, 1024u);
        }
        else
        {
            const auto& Solid = Mesh.Solid;
            for (int32 Index = 0; Index < Solid.Indices.Num(); Index += 3)
            {
                const uint32 A = Solid.Indices[Index] * 2, B = Solid.Indices[Index + 1] * 2, C = Solid.Indices[Index + 2] * 2;
                const FIntVector P = DecodePositionInHalfVoxels(Solid.VertexWords[A]);
                const FIntVector Q = DecodePositionInHalfVoxels(Solid.VertexWords[B]);
                const FIntVector R = DecodePositionInHalfVoxels(Solid.VertexWords[C]);
                const uint32 Receiver = Solid.VertexWords[A + 1] & VertexWaterReceiver;
                TestTrue(TEXT("Legacy triangles keep constant receiver ownership"), (Solid.VertexWords[B + 1] & VertexWaterReceiver) == Receiver
                    && (Solid.VertexWords[C + 1] & VertexWaterReceiver) == Receiver);
                CheckFace(P.ComponentMin(Q).ComponentMin(R), P.ComponentMax(Q).ComponentMax(R),
                    EFace((Solid.VertexWords[A] >> 18u) & 7u), Receiver != 0u);
            }
        }
        for (int32 I = 0; I < UE_ARRAY_COUNT(Probes); ++I)
            TestTrue(FString::Printf(TEXT("%s geometry remains at probe %d"), bPacked ? TEXT("Packed") : TEXT("Legacy"), I), Found[I]);
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapStreamLightTest, "MinecraftVoxelClipmap.P1C.SixFaceAnvilSkyLight",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapStreamLightTest::RunTest(const FString&)
{
    const auto PutSky = [](FPyramidBrick& Brick, FIntVector At, uint8 Light)
    {
        Brick.Cells[CellIndex(At)].Solid = PyramidKnownAirSky | (uint32(Light) << 24);
    };
    FPyramidBrick Main, East;
    Main.Cells.SetNumZeroed(TileCells);
    East.Cells.SetNumZeroed(TileCells);
    const FIntVector Opaque(31, 13, 14);
    Main.Cells[CellIndex(Opaque)].Solid = MakePyramidMaterial(0x7f757575 | MaterialOpaque, 0, false, true);
    const FIntVector Directions[] = {FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0),
        FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1)};
    const uint8 Lights[] = {15, 4, 12, 0, 8, 2};
    PutSky(East, FIntVector(0, Opaque.Y, Opaque.Z), Lights[0]);
    for (int32 Side = 1; Side < 6; ++Side) PutSky(Main, Opaque + Directions[Side], Lights[Side]);
    FWorkingTile A, B;
    A.Key = {FIntVector(-1, 0, -1), 0};
    B.Key = {FIntVector(0, 0, -1), 0};
    A.Origin = FIntVector(-32, 0, -32);
    B.Origin = FIntVector(0, 0, -32);
    FBuildResult Result;
    Result.Settings.Backend = EClipmapBackend::PackedArena;
    DecodePyramidBrick(Main, A, FIntRect(-32, -32, 0, 0), true, true, Result.Stats);
    DecodePyramidBrick(East, B, FIntRect(0, -32, 32, 0), false, true, Result.Stats);
    FLayout Layout;
    Layout.MinY = 0;
    Layout.Height = 32;
    Layout.FindStreamTile = [&](const FIntVector& World) -> const FWorkingTile*
    {
        if (World.Z < -32 || World.Z >= 0 || World.X < -32 || World.X >= 32) return nullptr;
        return World.X < 0 ? &A : &B;
    };
    FBuildMemoryTracker Memory{Result};
    FMeshScratch Scratch;
    TestTrue(TEXT("Packed faces mesh with exact adjacent light"), MeshTile(Layout, A, Scratch, Memory));
    if (!TestEqual(TEXT("An isolated voxel produces one packed tile"), Result.Tiles.Num(), 1)) return false;
    const auto& Mesh = *Result.Tiles[0].Packed;
    TestEqual(TEXT("All six normals emitted"), Mesh.Quads.Num(), 6);
    for (const auto& Quad : Mesh.Quads)
        TestEqual(FString::Printf(TEXT("Saved sky at neighbor of face %d"), int32(Quad.GetFace())),
            Quad.GetSkyLight(), Lights[int32(Quad.GetFace())]);

    FPyramidCell Children[8]{};
    for (FPyramidCell& Child : Children) Child.Solid = PyramidKnownAirSky | (12u << 24);
    Children[0] = {};
    Children[4].Solid = PyramidKnownAirSky;
    const FPyramidCell Parent = ReducePyramidCell(Children);
    TestEqual(TEXT("Known air stays air after mip reduction"), SelectPyramidMaterial(Parent), 0u);
    // Six lit air children (12) + one explicitly dark cave air child (0) + one unknown child ({}):
    // KnownAir = 7 -> (72 + 3) / 7 = 10. Explicitly dark cave pulls light below daylight (12), while
    // unknown/missing chunks do not decay valid sky air to black across LODs.
    TestEqual(TEXT("Unknown and explicitly dark children do not become daylight"), GetPyramidNeighborSky(Parent), uint8(10));

    FPyramidBrick Coarse, Fine;
    Coarse.Cells.SetNumZeroed(TileCells);
    Fine.Cells.SetNumZeroed(TileCells);
    const FIntVector CoarseOwner(31, 4, 5);
    Coarse.Cells[CellIndex(CoarseOwner)].Solid = MakePyramidMaterial(0x7f757575 | MaterialOpaque, 0, false, true);
    PutSky(Fine, FIntVector(0, 8, 10), 3);
    PutSky(Fine, FIntVector(0, 9, 10), 5);
    PutSky(Fine, FIntVector(0, 8, 11), 11);
    PutSky(Fine, FIntVector(0, 9, 11), 15);
    FWorkingTile C, D;
    C.Key = {FIntVector(-1, 0, 0), 1};
    C.Origin = FIntVector(-64, 0, 0);
    D.Key = {FIntVector(0, 0, 0), 0};
    D.Origin = FIntVector(0, 0, 0);
    DecodePyramidBrick(Coarse, C, FIntRect(-64, 0, 0, 64), true, true, Result.Stats);
    DecodePyramidBrick(Fine, D, FIntRect(0, 0, 32, 32), false, true, Result.Stats);
    FWorkingTile FineEmpty[2][2];
    for (int32 Y = 0; Y < 2; ++Y)
        for (int32 Z = 0; Z < 2; ++Z)
        {
            FineEmpty[Y][Z].Key = {FIntVector(0, Y, Z), 0};
            FineEmpty[Y][Z].Origin = FIntVector(0, Y * TileEdge, Z * TileEdge);
        }
    Layout.Height = 64;
    Layout.FindStreamTile = [&](const FIntVector& World) -> const FWorkingTile*
    {
        if (World.X < -64 || World.X >= 32 || World.Z < 0 || World.Z >= 64) return nullptr;
        if (World.X < 0) return &C;
        const int32 Y = World.Y / TileEdge, Z = World.Z / TileEdge;
        return Y == 0 && Z == 0 ? &D : &FineEmpty[Y][Z];
    };
    FBuildResult Seam;
    Seam.Settings.Backend = EClipmapBackend::PackedArena;
    FBuildMemoryTracker SeamMemory{Seam};
    TestTrue(TEXT("Cross-LOD boundary uses half-cell sky samples"), MeshTile(Layout, C, Scratch, SeamMemory));
    if (!TestEqual(TEXT("Coarse fixture produces one packed tile"), Seam.Tiles.Num(), 1)) return false;
    TSet<uint8> SideLight;
    for (const auto& Quad : Seam.Tiles[0].Packed->Quads)
        if (Quad.GetFace() == EFace::PositiveX) SideLight.Add(Quad.GetSkyLight());
    for (uint8 Sky : {3, 5, 11, 15})
        TestTrue(FString::Printf(TEXT("Fine neighbor %u preserved across the LOD seam"), Sky), SideLight.Contains(Sky));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapBlockLightCityTest, "MinecraftVoxelClipmap.Packed.BlockLightAffineAndCityOverhead",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapBlockLightCityTest::RunTest(const FString&)
{
    static_assert(sizeof(FPackedClipmapQuad) == 8);
    static_assert(sizeof(FPackedClipmapBrickGpu) == 16);

    // 1. Verify 6-face neighbor BlockLight + LOD1 directional retained light do not bleed.
    FPyramidBrick CoarseBrick;
    CoarseBrick.Cells.SetNumZeroed(TileCells);
    FPyramidCell LitFloorCell{MakePyramidMaterial(0x1f757575 | MaterialOpaque, 0, false, true), 0};
    // Retain level 13 on +Y (face 2) only; all other 5 faces remain 0.
    SetPyramidLight(LitFloorCell, 13u << (4 + 2 * 4));
    CoarseBrick.Cells[CellIndex(FIntVector(8, 8, 8))] = LitFloorCell;
    FWorkingTile CoarseTile;
    CoarseTile.Key = {FIntVector::ZeroValue, 1};
    CoarseTile.Origin = FIntVector::ZeroValue;
    FBuildResult CoarseResult;
    CoarseResult.Settings.Backend = EClipmapBackend::PackedArena;
    DecodePyramidBrick(CoarseBrick, CoarseTile, FIntRect(0, 0, 64, 64), true, true, CoarseResult.Stats);
    FLayout CoarseLayout;
    CoarseLayout.MinY = 0;
    CoarseLayout.Height = 64;
    CoarseLayout.FindStreamTile = [&](const FIntVector& W) -> const FWorkingTile*
    {
        return (W.X >= 0 && W.X < 64 && W.Y >= 0 && W.Y < 64 && W.Z >= 0 && W.Z < 64) ? &CoarseTile : nullptr;
    };
    FMeshScratch Scratch;
    FBuildMemoryTracker CoarseMem{CoarseResult};
    TestTrue(TEXT("Meshed coarse directional BlockLight voxel"), MeshTile(CoarseLayout, CoarseTile, Scratch, CoarseMem));
    if (!TestEqual(TEXT("Coarse directional voxel produced one tile"), CoarseResult.Tiles.Num(), 1)) return false;
    const FPackedTileMesh& CoarseMesh = *CoarseResult.Tiles[0].Packed;
    TestTrue(TEXT("Lit coarse tile emitted compact BlockLight words"), !CoarseMesh.BlockLightWords.IsEmpty());
    const auto DecodeBrickQuadLight = [](const FPackedTileMesh& Mesh, const FPackedClipmapBrick& Brick, int32 LocalIndex) -> uint8
    {
        if (Brick.LightWordOffset == INDEX_NONE) return 0;
        const int32 Byte = (Brick.FirstQuad & 3) + LocalIndex;
        return uint8((Mesh.BlockLightWords[Brick.LightWordOffset + Byte / 4] >> (8 * (Byte & 3))) & 255u);
    };
    uint8 TopLight = 0, BottomLight = 0, SideLightSum = 0;
    for (const FPackedClipmapBrick& Brick : CoarseMesh.Bricks)
    {
        for (int32 I = 0; I < Brick.QuadCount; ++I)
        {
            const EFace Face = CoarseMesh.Quads[Brick.FirstQuad + I].GetFace();
            const uint8 Code = DecodeBrickQuadLight(CoarseMesh, Brick, I);
            if (Face == EFace::PositiveY) TopLight = Code & 15u;
            else if (Face == EFace::NegativeY) BottomLight = Code & 15u;
            else SideLightSum += Code & 15u;
        }
    }
    TestEqual(TEXT("LOD1 +Y face receives quantized retained BlockLight (13 -> 12)"), TopLight, QuantizeClipmapBlockLight(13));
    TestEqual(TEXT("LOD1 -Y face receives zero bleed"), BottomLight, uint8(0));
    TestEqual(TEXT("LOD1 side faces receive zero bleed"), SideLightSum, uint8(0));

    // 2. Compare dark 32x32 city road vs streetlamp-lit 32x32 city road (lamps every 12 blocks along X/Z).
    const auto MeshRoad = [&](bool bLit, FBuildResult& Out)
    {
        FPyramidBrick Brick;
        Brick.Cells.SetNumZeroed(TileCells);
        const uint32 RoadMat = MakePyramidMaterial(0x1f484848 | MaterialOpaque, 0, false, true);
        for (int32 Z = 0; Z < TileEdge; ++Z)
        {
            for (int32 X = 0; X < TileEdge; ++X)
            {
                Brick.Cells[CellIndex(FIntVector(X, 1, Z))] = {RoadMat, 0};
                uint32 LampLight = 0;
                if (bLit)
                {
                    for (int32 LX : {4, 16, 28})
                    {
                        for (int32 LZ : {6, 24})
                        {
                            const int32 Dist = FMath::Abs(X - LX) + FMath::Abs(Z - LZ);
                            LampLight = FMath::Max<uint32>(LampLight, FMath::Max(0, 14 - Dist));
                        }
                    }
                }
                Brick.Cells[CellIndex(FIntVector(X, 2, Z))] = {PyramidKnownAirSky | PyramidKnownAirBlock | (15u << 24), LampLight};
            }
        }
        FWorkingTile Tile;
        Tile.Key = {FIntVector::ZeroValue, 0};
        Tile.Origin = FIntVector::ZeroValue;
        Out.Settings.Backend = EClipmapBackend::PackedArena;
        DecodePyramidBrick(Brick, Tile, FIntRect(0, 0, TileEdge, TileEdge), true, true, Out.Stats);
        FLayout Layout;
        Layout.MinY = 0;
        Layout.Height = TileEdge;
        Layout.FindStreamTile = [&](const FIntVector& W) -> const FWorkingTile*
        {
            return (W.X >= 0 && W.X < TileEdge && W.Y >= 0 && W.Y < TileEdge && W.Z >= 0 && W.Z < TileEdge) ? &Tile : nullptr;
        };
        FBuildMemoryTracker Mem{Out};
        return MeshTile(Layout, Tile, Scratch, Mem);
    };

    FBuildResult DarkRoad, LitRoad;
    TestTrue(TEXT("Meshed dark city road"), MeshRoad(false, DarkRoad));
    TestTrue(TEXT("Meshed streetlamp-lit city road"), MeshRoad(true, LitRoad));
    if (!TestEqual(TEXT("Dark road produced one tile"), DarkRoad.Tiles.Num(), 1)
        || !TestEqual(TEXT("Lit road produced one tile"), LitRoad.Tiles.Num(), 1)) return false;

    const FPackedTileMesh& Dark = *DarkRoad.Tiles[0].Packed;
    const FPackedTileMesh& Lit = *LitRoad.Tiles[0].Packed;
    TestEqual(TEXT("Unlit solid tile allocates zero BlockLight bytes"), Dark.GetBlockLightBytes(), int64(0));
    TestTrue(TEXT("Lit road allocates compact BlockLight bytes"), Lit.GetBlockLightBytes() > 0);
    // Affine slope greedy merging must keep the 1024-cell streetlamp road dramatically below naive per-cell splitting.
    int32 TopQuads = 0, AffineQuads = 0;
    for (const FPackedClipmapBrick& Brick : Lit.Bricks)
    {
        for (int32 I = 0; I < Brick.QuadCount; ++I)
        {
            if (Lit.Quads[Brick.FirstQuad + I].GetFace() == EFace::PositiveY)
            {
                ++TopQuads;
                const uint8 Code = DecodeBrickQuadLight(Lit, Brick, I);
                if (Code >> 4u) ++AffineQuads;
            }
        }
    }
    TestTrue(TEXT("Lit city road uses affine gradient quads"), AffineQuads > 0);
    TestTrue(TEXT("Affine merging prevents 1024-cell road explosion (< 160 top quads)"), TopQuads < 160);
    const double BytesPerQuad = double(Lit.GetBlockLightBytes()) / FMath::Max(1, Lit.Quads.Num());
    TestTrue(TEXT("Side-channel overhead stays near 1 byte/quad (<= 1.25 B/quad)"), BytesPerQuad <= 1.25);

    // Verify brick step + light word delta bit-packing roundtrip.
    for (int32 Step : {-16, -8, -4, -2, -1, 1, 2, 4, 8, 16})
    {
        for (uint32 Delta : {0u, 1u, 1024u, (1u << 25) + 77u})
        {
            const uint32 Packed = PackClipmapBrickStepAndLight(Step, Delta);
            const int32 UnpackedStep = int32((Packed & 63u) ^ 32u) - 32;
            const uint32 UnpackedDelta = Packed >> 6u;
            TestEqual(TEXT("Brick step roundtrip"), UnpackedStep, Step);
            TestEqual(TEXT("Brick light delta roundtrip"), UnpackedDelta, Delta);
        }
    }

    AddInfo(FString::Printf(
        TEXT("CityBlockLight: dark_quads=%d dark_light_bytes=%lld lit_quads=%d top_quads=%d affine_quads=%d lit_quad_bytes=%lld lit_light_bytes=%lld bytes_per_quad=%.3f"),
        Dark.Quads.Num(), Dark.GetBlockLightBytes(), Lit.Quads.Num(), TopQuads, AffineQuads,
        Lit.GetQuadBytes(), Lit.GetBlockLightBytes(), BytesPerQuad));
    return true;
}
}

#endif
