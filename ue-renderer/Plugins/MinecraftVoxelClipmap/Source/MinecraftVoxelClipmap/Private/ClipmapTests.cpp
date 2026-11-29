#include "MinecraftVoxelClipmap.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "Camera/CameraActor.h"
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
#include "ProfilingDebugging/CsvProfiler.h"
#include "SceneInterface.h"
#include "UnrealClient.h"
#include "VoxelClipmapActor.h"

namespace MinecraftVoxelClipmap
{
namespace
{
class FTerrainFixture final : public IVoxelSource
{
public:
    explicit FTerrainFixture(bool bInVarySky = false) : bVarySky(bInVarySky) {}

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
            }
        }
        return true;
    }

private:
    const bool bVarySky;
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
    int32 LodTiles[LevelCount]{};
    int64 HalfVertices = 0;
    int32 SeamSolidArea = 0;
    int32 SolidWaterFaceArea = 0;
    int32 WaterSolidFaceArea = 0;
};

FString VerifyCoverage(const FBuildResult& Built, FIntPoint Center)
{
    // Check the full horizontal extent including snapped margins, and every Z/Y slab.
    constexpr int32 MinY = MinBlockY;
    const FIntPoint NorthWest(Center.X - RadiusChunks, Center.Y - RadiusChunks);
    const FIntPoint SouthEast(Center.X + RadiusChunks, Center.Y + RadiusChunks);
    FIntPoint Min = NorthWest, Max = SouthEast;
    for (const FTileMesh& Tile : Built.Tiles)
    {
        if (Tile.Key.Lod >= LevelCount)
        {
            return TEXT("Invalid tile level.");
        }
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
    for (const FTileMesh& Tile : Built.Tiles)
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
    Verified.Error = VerifyCoverage(Built, Center);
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
        ++Verified.LodTiles[Tile.Key.Lod];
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
                        for (int32 Corner = 0; Corner < 3; ++Corner)
                        {
                            if (Word1[Corner] != (0x8080u | (16u << 24) | MaterialOpaque | MaterialEmissive)
                                || ((Word0[Corner] >> 23) & 15) != 11)
                            {
                                Verified.Error = TEXT("Mixed cell lost solid, mixed water color into solid, or averaged outside linear RGB.");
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
        Test.AddInfo(FString::Printf(TEXT("radius=%d tiles=%d lods=%d/%d/%d/%d/%d nonempty=%d source=%lld mixed=%lld "
            "vertices=%lld average=%.2f triangles=%lld unmerged=%lld skirt_triangles=%lld half_vertices=%lld buffers=%lld bytes allocated=%lld bytes worker=%.2f ms"),
            RadiusChunks, S.TileCount, Result.LodTiles[0], Result.LodTiles[1], Result.LodTiles[2], Result.LodTiles[3],
            Result.LodTiles[4], S.NonEmptyTiles, S.SourceVoxels, S.MixedCells, S.Vertices, Average, S.Triangles,
            S.UnmergedSurfaceTriangles, S.SkirtTriangles, Result.HalfVertices, S.BufferBytes, S.AllocatedMeshBytes, S.WorkerMs));
        Test.TestTrue(TEXT("Every level has tiles"), Result.LodTiles[0] > 0 && Result.LodTiles[1] > 0
            && Result.LodTiles[2] > 0 && Result.LodTiles[3] > 0 && Result.LodTiles[4] > 0);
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
        , InitialResources(GetLiveTileResources()), TestStart(FPlatformTime::Seconds())
        , bCaptureImages(!FParse::Param(FCommandLine::Get(), TEXT("ClipmapProfileOnly"))) {}

    bool Update() override
    {
        const double Now = FPlatformTime::Seconds();
        if (TeardownTime > 0.0)
        {
            const bool bReleased = GetLiveTileResources() == InitialResources;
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
            if (Status.CommittedLayouts != 0 && ++WarmFrames >= 24)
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapRenderFlightTest, "MinecraftVoxelClipmap.RenderFlight",
    EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FClipmapRenderFlightTest::RunTest(const FString& Parameters)
{
    UWorld* World = nullptr;
    for (const FWorldContext& Context : GEngine->GetWorldContexts())
    {
        if (Context.WorldType == EWorldType::Game)
        {
            World = Context.World();
            break;
        }
    }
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
    Clipmap->SetVoxelSource(MakeShared<FTerrainFixture, ESPMode::ThreadSafe>(true));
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
}

#endif
