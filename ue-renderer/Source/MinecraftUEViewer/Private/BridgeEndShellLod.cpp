#include "BridgeEndShellLod.h"

#include "Async/Async.h"
#include "BridgeEndSkyContract.h"
#include "BridgeEndShellVoxels.h"
#include "Components/DirectionalLightComponent.h"
#include "Engine/Texture2D.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Hash/CityHash.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "McEndShellMeshComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/StrongObjectPtr.h"

DEFINE_LOG_CATEGORY_STATIC(LogBridgeEndShell, Log, All);

namespace
{
    using FVertex = FBridgeEndShellVertex;
    using FTriangle = FBridgeEndShellTriangle;
    using namespace BridgeEndSkyContract;

    constexpr int32 TileBlocks = FBridgeEndShellLod::TileBlocks;
    constexpr int32 ChunkBlocks = 16;
    constexpr int32 ChunksPerEdge = TileBlocks / ChunkBlocks;
    constexpr int32 ColumnsPerTile = ChunksPerEdge * ChunksPerEdge;
    constexpr int32 RenderTileChunks = 32;
    constexpr int32 RenderTileBlocks = RenderTileChunks * ChunkBlocks;
    constexpr double MinSupportedRadiusCm = 100000.0;
    constexpr double MaxSupportedRadiusCm = 2000000.0;
    constexpr double DefaultMinShellRadiusCm = 150000.0;
    constexpr double DefaultMaxShellRadiusCm = 800000.0;
    constexpr double ShellRadiusInterpSpeed = 1.8;
    constexpr double ShellSettleDistanceCm = 1.0;
    static_assert(ColumnsPerTile == 16);

    TAutoConsoleVariable<int32> CVarEndShell(TEXT("mcue.End.Shell.Enabled"), 1,
        TEXT("Draw the End shell LOD."));
    TAutoConsoleVariable<float> CVarEndShellRadius(TEXT("mcue.End.Shell.Radius"), float(DefaultRadiusCm),
        TEXT("Fixed End shell radius in UE cm when r.VoxGlint.End.AutoShellRadius is disabled."));
    TAutoConsoleVariable<int32> CVarEndAutoShellRadius(TEXT("r.VoxGlint.End.AutoShellRadius"), 1,
        TEXT("Fit the End shell radius to the effective terrain LOD distance."));
    TAutoConsoleVariable<float> CVarEndMinShellRadius(TEXT("r.VoxGlint.End.MinShellRadiusCm"), float(DefaultMinShellRadiusCm),
        TEXT("Minimum adaptive End shell radius in UE cm."));
    TAutoConsoleVariable<float> CVarEndMaxShellRadius(TEXT("r.VoxGlint.End.MaxShellRadiusCm"), float(DefaultMaxShellRadiusCm),
        TEXT("Maximum adaptive End shell radius in UE cm."));
    TAutoConsoleVariable<float> CVarEndNearFlatRadius(TEXT("mcue.End.Shell.NearFlatRadius"), float(DefaultBendStartCm),
        TEXT("Horizontal distance in cm at which the spherical LOD leaves the bottom pole."));
    TAutoConsoleVariable<float> CVarEndFullBendRadius(TEXT("mcue.End.Shell.FullBendRadius"), float(DefaultFullBendCm),
        TEXT("Horizontal distance in cm at which the spherical LOD resumes linear polar distance."));
    TAutoConsoleVariable<float> CVarEndShellCoverageFraction(TEXT("r.VoxGlint.End.ShellCoverage"), float(DefaultShellCoverage),
        TEXT("Fraction of the sphere's surface covered by the End terrain cap, from 0 to 1."));
    TAutoConsoleVariable<float> CVarEndShellFadeStartRatio(TEXT("r.VoxGlint.End.FadeStartRatio"), float(DefaultFadeStartRatio),
        TEXT("Fraction of the effective End polar cutoff at which the horizon starts fading."));
    TAutoConsoleVariable<int32> CVarEndRimDarkening(TEXT("r.VoxGlint.End.RimDarkening"), 1,
        TEXT("Darken distant End islands as they fade out."));
    TAutoConsoleVariable<FString> CVarEndShellSeed(TEXT("mcue.End.Shell.Seed"), TEXT(""),
        TEXT("Optional numeric world seed override for End seed LOD (empty uses bridge singleplayer seed or fallback)."));
    constexpr int64 DefaultFallbackSeed = 20260415LL;
    constexpr int32 WindowRecenterThresholdBlocks = 768;
    constexpr int32 WindowPrefetchThresholdBlocks = 448;
    constexpr int32 WindowEdgePaddingBlocks = 32;
    constexpr double LodDistanceUpdateThresholdCm = ChunkBlocks * BlockCm;
    // Keep several belts of outer islands visible at the smallest vanilla view distance.
    constexpr int32 MinLodRadiusBlocks = 3072;
    constexpr int32 MaxLodRadiusBlocks = MaxSeedWindowRadiusBlocks - WindowRecenterThresholdBlocks - WindowEdgePaddingBlocks;
    constexpr int32 MinViewDistanceChunks = 2;
    static_assert(MinLodRadiusBlocks < MaxLodRadiusBlocks);
#if !UE_BUILD_SHIPPING
    TAutoConsoleVariable<int32> CVarEndShellCoverage(TEXT("mcue.End.Shell.CoverageProbe"), 0,
        TEXT("Use a solid green diagnostic fill to measure the masked shell silhouette."));
#endif

    FIntPoint TileOf(FIntPoint Chunk)
    {
        constexpr int32 Mask = ChunksPerEdge - 1;
        return {(Chunk.X - (Chunk.X & Mask)) / ChunksPerEdge, (Chunk.Y - (Chunk.Y & Mask)) / ChunksPerEdge};
    }

    FIntPoint ChunkAt(FIntPoint Tile, int32 Index)
    {
        return Tile * ChunksPerEdge + FIntPoint(Index % ChunksPerEdge, Index / ChunksPerEdge);
    }

    FIntPoint ChunkAt(const FVector& PointMC)
    {
        return {FMath::FloorToInt32(PointMC.X / ChunkBlocks), FMath::FloorToInt32(PointMC.Z / ChunkBlocks)};
    }

    FVector ToFlatCm(const FVector& PositionMC)
    {
        return ToWorldCm(PositionMC);
    }

    double ClampCVar(float Value, double Default, double Min, double Max)
    {
        return FMath::IsFinite(Value) ? FMath::Clamp(double(Value), Min, Max) : Default;
    }

    FShellFrame MakeShellFrame(const FVector& PlayerCm)
    {
        const double Radius = ClampCVar(CVarEndShellRadius.GetValueOnGameThread(), DefaultRadiusCm,
            MinSupportedRadiusCm, MaxSupportedRadiusCm);
        const double Near = ClampCVar(CVarEndNearFlatRadius.GetValueOnGameThread(), DefaultBendStartCm, 0.0, 99000.0);
        const double Full = ClampCVar(CVarEndFullBendRadius.GetValueOnGameThread(), DefaultFullBendCm, Near + 100.0, 100000.0);
        const double Coverage = ClampCVar(CVarEndShellCoverageFraction.GetValueOnGameThread(), DefaultShellCoverage, 0.0, 1.0);
        return {PlayerCm, Radius, Near, FMath::Max(Near + 100.0, Full), FMath::Acos(1.0 - 2.0 * Coverage)};
    }

    FIntPoint RenderTileOf(FIntPoint Chunk)
    {
        constexpr int32 Mask = RenderTileChunks - 1;
        return {(Chunk.X - (Chunk.X & Mask)) / RenderTileChunks, (Chunk.Y - (Chunk.Y & Mask)) / RenderTileChunks};
    }

    struct FTileGeometry
    {
        FIntPoint FirstChunk;
        FVector Origin;
        TArray<FDynamicMeshVertex> Vertices;
        TArray<uint32> Indices;
        FBox Bounds{ForceInit};

        explicit FTileGeometry(FIntPoint Key)
            : FirstChunk(Key * RenderTileChunks),
              Origin(ToFlatCm(FVector((Key.X + 0.5) * RenderTileBlocks, MainIslandY, (Key.Y + 0.5) * RenderTileBlocks)))
        {}
    };

    using FTriangleSource = TSharedPtr<const TArray<FTriangle>, ESPMode::ThreadSafe>;
    struct FExploredTile
    {
        FTriangleSource WholeTile;
        TMap<FIntPoint, FTriangleSource> Columns;
    };
    using FExploredTiles = TMap<FIntPoint, FExploredTile>;

    using FPolygon = TArray<FVertex, TInlineAllocator<8>>;

    FPolygon Clip(const FPolygon& Polygon, int32 Axis, double Plane, double Sign)
    {
        FPolygon Out;
        if (Polygon.IsEmpty()) return Out;
        FVertex Last = Polygon.Last();
        double LastDist = Sign * (Last.PositionMC[Axis] - Plane);
        for (const FVertex& Next : Polygon)
        {
            const double NextDist = Sign * (Next.PositionMC[Axis] - Plane);
            if ((NextDist < 0.0) != (LastDist < 0.0))
            {
                const double Alpha = LastDist / (LastDist - NextDist);
                FVertex& Edge = Out.AddDefaulted_GetRef();
                Edge.PositionMC = FMath::Lerp(Last.PositionMC, Next.PositionMC, Alpha);
                Edge.PositionMC[Axis] = Plane;
                Edge.FrontierDist = FMath::Lerp(Last.FrontierDist, Next.FrontierDist, float(Alpha));
                Edge.Surface = FMath::Lerp(Last.Surface.ReinterpretAsLinear(), Next.Surface.ReinterpretAsLinear(),
                    float(Alpha)).ToFColor(false);
            }
            if (NextDist >= 0.0) Out.Add(Next);
            Last = Next;
            LastDist = NextDist;
        }
        return Out;
    }

    FDynamicMeshVertex MakeVertex(FTileGeometry& Tile, const FVertex& Vertex, FIntPoint Chunk,
        FVector2f Face, float FrontierDist)
    {
        const FVector Flat = ToFlatCm(Vertex.PositionMC);
        Tile.Bounds += Flat;
        FDynamicMeshVertex Out{FVector3f(Flat - Tile.Origin)};
        const double NoiseX = double((Chunk.X & 63) - Chunk.X) * ChunkBlocks;
        const double NoiseZ = double((Chunk.Y & 63) - Chunk.Y) * ChunkBlocks;
        Out.TextureCoordinate[0] = FVector2f(FrontierDist, Vertex.PositionMC.Y);
        Out.TextureCoordinate[1] = FVector2f(Vertex.PositionMC.X + NoiseX, Vertex.PositionMC.Z + NoiseZ);
        Out.TextureCoordinate[2] = Face;
        Out.TextureCoordinate[3] = FVector2f(Chunk - Tile.FirstChunk);
        Out.Color = Vertex.Surface;
        return Out;
    }

    bool SetTriangleBasis(FDynamicMeshVertex* Vertices, int32 Count)
    {
        const FVector3f Edge = Vertices[1].Position - Vertices[0].Position;
        const FVector3f Normal = FVector3f::CrossProduct(Vertices[2].Position - Vertices[0].Position, Edge).GetSafeNormal();
        const FVector3f Tangent = Edge.GetSafeNormal();
        if (Normal.IsNearlyZero()) return false;
        for (int32 I = 0; I < Count; ++I)
            Vertices[I].SetTangents(Tangent, FVector3f::CrossProduct(Normal, Tangent), Normal);
        return true;
    }

    void AppendColumn(FTileGeometry& Tile, const FTriangle& Triangle, FIntPoint Chunk)
    {
        FPolygon Polygon{Triangle.Corners[0], Triangle.Corners[1], Triangle.Corners[2]};
        const double X = double(Chunk.X) * ChunkBlocks;
        const double Z = double(Chunk.Y) * ChunkBlocks;
        Polygon = Clip(Polygon, 0, X, 1.0);
        Polygon = Clip(Polygon, 0, X + ChunkBlocks, -1.0);
        Polygon = Clip(Polygon, 2, Z, 1.0);
        Polygon = Clip(Polygon, 2, Z + ChunkBlocks, -1.0);
        if (Polygon.Num() < 3) return;

        TArray<FDynamicMeshVertex, TInlineAllocator<8>> Baked;
        const FVector SourceNormal = FVector::CrossProduct(Triangle.Corners[1].PositionMC - Triangle.Corners[0].PositionMC,
            Triangle.Corners[2].PositionMC - Triangle.Corners[0].PositionMC);
        const FVector Size = SourceNormal.GetAbs();
        const int32 Axis = Size.X >= Size.Y && Size.X >= Size.Z ? 0 : (Size.Y >= Size.Z ? 1 : 2);
        const FVector2f FaceUv(Axis == 1 ? 2 : (Axis == 2 ? 1 : 0), FMath::Sign(SourceNormal[Axis]));
        for (const FVertex& Vertex : Polygon)
            Baked.Add(MakeVertex(Tile, Vertex, Chunk, FaceUv, FMath::Clamp(Vertex.FrontierDist, -64.0f, 64.0f)));
        for (int32 I = 1; I + 1 < Baked.Num(); ++I)
        {
            FDynamicMeshVertex Face[] = {Baked[0], Baked[I], Baked[I + 1]};
            if (!SetTriangleBasis(Face, 3)) continue;
            const uint32 Start = Tile.Vertices.Num();
            Tile.Indices.Append({Start, Start + 1, Start + 2});
            Tile.Vertices.Append(Face, 3);
        }
    }

    bool ValidExploredInput(FIntPoint Min, FIntPoint Max, TConstArrayView<FTriangle> Triangles)
    {
        constexpr int32 Limit = BridgeWire::MaxChunkCoordinate;
        if (Min.X < -Limit || Min.Y < -Limit || Max.X >= Limit || Max.Y >= Limit || Triangles.Num() > 65536)
            return false;
        for (const FTriangle& Triangle : Triangles)
        {
            for (const FVertex& Vertex : Triangle.Corners)
            {
                const FVector& P = Vertex.PositionMC;
                if (P.ContainsNaN() || !FMath::IsFinite(Vertex.FrontierDist) || FMath::Abs(P.Y) > 32000.0 ||
                    P.X < Min.X * ChunkBlocks || P.X > (Max.X + 1) * ChunkBlocks ||
                    P.Z < Min.Y * ChunkBlocks || P.Z > (Max.Y + 1) * ChunkBlocks)
                    return false;
            }
        }
        return true;
    }

    void AppendVoxelFace(FTileGeometry& Tile, const FEndShellVoxelFace& Face)
    {
        const uint32 Start = Tile.Vertices.Num();
        const FVector2f FaceUv(Face.Axis == 1 ? 2 : (Face.Axis == 2 ? 1 : 0), Face.Sign);
        for (const FVertex& V : Face.Corners)
            Tile.Vertices.Add(MakeVertex(Tile, V, Face.Chunk, FaceUv, V.FrontierDist));
        SetTriangleBasis(Tile.Vertices.GetData() + Start, 4);
        Tile.Indices.Append({Start, Start + 1, Start + 2, Start, Start + 2, Start + 3});
    }

    struct FReadyTile
    {
        FIntPoint Key;
        FVector Origin;
        FBox Bounds;
        FEndShellMeshPtr Mesh;
        uint64 Hash = 0;
        int32 Vertices = 0;
    };

    struct FSeedDraws
    {
        int64 Seed = 0;
        FIntPoint Center = FIntPoint::ZeroValue;
        int32 Radius = 0;
        uint64 Revision = 0;
        uint64 Epoch = 0;
        TArray<FReadyTile> Uploads;
        TArray<FIntPoint> Retirements;
    };

    FSeedDraws BuildSeedDraws(int64 Seed, FIntPoint Center, int32 Radius, uint64 Revision, uint64 Epoch,
        ERHIFeatureLevel::Type FeatureLevel, const FExploredTiles& Explored, const TMap<FIntPoint, uint64>& Installed)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftEndShellSeedBuild);
        const double Start = FPlatformTime::Seconds();
        FSeedDraws Result{Seed, Center, Radius, Revision, Epoch};
        TMap<FIntPoint, FTileGeometry> Tiles;
        auto FindTile = [&Tiles](FIntPoint Chunk) -> FTileGeometry&
        {
            const FIntPoint Key = RenderTileOf(Chunk);
            FTileGeometry* Existing = Tiles.Find(Key);
            return Existing ? *Existing : Tiles.Emplace(Key, FTileGeometry(Key));
        };

        GenerateEndShellVoxels(Seed, Center, Radius, [](const FVector&)
        {
            // The raster material evaluates the moving accretion light on the displaced surface.
            return FVector(-0.08, 1.0, 0.12).GetSafeNormal();
        }, [&Explored, &FindTile](const FEndShellVoxelFace& Face)
        {
            const FExploredTile* Source = Explored.Find(TileOf(Face.Chunk));
            if (!Source || (!Source->WholeTile && !Source->Columns.Contains(Face.Chunk)))
                AppendVoxelFace(FindTile(Face.Chunk), Face);
        });

        for (const auto& Pair : Explored)
        {
            const FExploredTile& Source = Pair.Value;
            for (const auto& Column : Source.Columns)
            {
                if (Column.Value->IsEmpty()) continue;
                FTileGeometry& Tile = FindTile(Column.Key);
                for (const FTriangle& Triangle : *Column.Value) AppendColumn(Tile, Triangle, Column.Key);
            }
            if (!Source.WholeTile || Source.WholeTile->IsEmpty()) continue;
            const FIntPoint MinChunk = ChunkAt(Pair.Key, 0);
            const FIntPoint MaxChunk = ChunkAt(Pair.Key, ColumnsPerTile - 1);
            FTileGeometry& Tile = FindTile(MinChunk);
            for (const FTriangle& Triangle : *Source.WholeTile)
            {
                FBox Bounds(ForceInit);
                for (const FVertex& Vertex : Triangle.Corners) Bounds += Vertex.PositionMC;
                const FIntPoint Min = ChunkAt(Bounds.Min).ComponentMin(MaxChunk);
                const FIntPoint Max = ChunkAt(Bounds.Max).ComponentMin(MaxChunk);
                for (int32 Z = Min.Y; Z <= Max.Y; ++Z)
                    for (int32 X = Min.X; X <= Max.X; ++X)
                        if (!Source.Columns.Contains({X, Z})) AppendColumn(Tile, Triangle, {X, Z});
            }
        }

        int32 Triangles = 0;
        for (auto It = Tiles.CreateIterator(); It; ++It)
        {
            FTileGeometry& Tile = It.Value();
            if (Tile.Indices.IsEmpty())
            {
                It.RemoveCurrent();
                continue;
            }
            Triangles += Tile.Indices.Num() / 3;
            const uint64 IndexHash = CityHash64(reinterpret_cast<const char*>(Tile.Indices.GetData()),
                Tile.Indices.Num() * sizeof(uint32));
            const uint64 Hash = CityHash64WithSeed(reinterpret_cast<const char*>(Tile.Vertices.GetData()),
                Tile.Vertices.Num() * sizeof(FDynamicMeshVertex), IndexHash);
            const uint64* InstalledHash = Installed.Find(It.Key());
            if (!InstalledHash || *InstalledHash != Hash)
                Result.Uploads.Add({It.Key(), Tile.Origin, Tile.Bounds,
                    CookEndShellMesh(Tile.Vertices, Tile.Indices, FeatureLevel), Hash, Tile.Vertices.Num()});
            Tile.Vertices.Empty();
            Tile.Indices.Empty();
        }
        for (const auto& Pair : Installed)
            if (!Tiles.Contains(Pair.Key)) Result.Retirements.Add(Pair.Key);

        // Upload the center first upon a world change. The active radius advances only
        // after the complete window has been published.
        Result.Uploads.Sort([Center](const FReadyTile& A, const FReadyTile& B)
        {
            const FVector2D CenterPoint(Center);
            const FVector2D ACenter = (FVector2D(A.Key) + 0.5) * RenderTileBlocks;
            const FVector2D BCenter = (FVector2D(B.Key) + 0.5) * RenderTileBlocks;
            return FVector2D::DistSquared(ACenter, CenterPoint) < FVector2D::DistSquared(BCenter, CenterPoint);
        });
        UE_LOG(LogBridgeEndShell, Display,
            TEXT("End seed window built: seed=%lld center=(%d,%d) radiusBlocks=%d tiles=%d triangles=%d tileBlocks=%d uploads=%d retirements=%d ms=%.1f"),
            Seed, Center.X, Center.Y, Radius, Tiles.Num(), Triangles, RenderTileBlocks, Result.Uploads.Num(),
            Result.Retirements.Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
        return Result;
    }

    // Only the nearest live column on either side can win in a given row.
    // Store each row's two gaps (1–5) and center flag in seven bits.
    constexpr int32 LiveMaskWidth = 512;
    constexpr int32 LiveMaskReach = 4;
    constexpr int32 LiveMaskSide = LiveMaskReach * 2 + 1;
    constexpr uint8 EmptyRow = 5u | (5u << 3);

    struct FNearbyLiveRows
    {
        uint8 Rows[LiveMaskSide];

        FNearbyLiveRows() { FMemory::Memset(Rows, EmptyRow, sizeof(Rows)); }

        void Include(int32 X, int32 Z)
        {
            uint8& Row = Rows[Z + LiveMaskReach];
            if (X < 0) Row = (Row & ~7u) | FMath::Min(uint32(-X), Row & 7u);
            else if (X > 0) Row = (Row & ~(7u << 3)) | (FMath::Min(uint32(X), (Row >> 3) & 7u) << 3);
            else Row |= 1u << 6;
        }
    };

    uint32 HashLiveColumn(FIntPoint Chunk)
    {
        uint32 Key = uint32(Chunk.X) * 0x9e3779b1u ^ uint32(Chunk.Y) * 0x85ebca77u;
        Key ^= Key >> 16;
        Key *= 0x7feb352du;
        return Key ^ (Key >> 15);
    }

    struct FLiveMaskData
    {
        uint64 Epoch = 0;
        FIntPoint Min = FIntPoint::ZeroValue;
        FIntPoint Max = FIntPoint(-1, -1);
        TArray<FVector4f> Texels;
    };

    FLiveMaskData BuildLiveMask(const TArray<FIntPoint>& Live, uint64 Epoch)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftEndShellLiveMaskBuild);
        TMap<FIntPoint, FNearbyLiveRows> Masks;
        for (const FIntPoint& Column : Live)
        {
            for (int32 Z = -LiveMaskReach; Z <= LiveMaskReach; ++Z)
            {
                for (int32 X = -LiveMaskReach; X <= LiveMaskReach; ++X)
                {
                    const FIntPoint Neighbor = Column - FIntPoint(X, Z);
                    Masks.FindOrAdd(Neighbor).Include(X, Z);
                }
            }
        }
        FLiveMaskData Result;
        Result.Epoch = Epoch;
        const int32 Slots = FMath::RoundUpToPowerOfTwo(FMath::Max(LiveMaskWidth / 2, Masks.Num() * 2));
        Result.Texels.SetNumZeroed(Slots * 2);
        if (!Masks.IsEmpty())
        {
            Result.Min = FIntPoint(MAX_int32, MAX_int32);
            Result.Max = FIntPoint(MIN_int32, MIN_int32);
        }
        for (const auto& Pair : Masks)
        {
            Result.Min = Result.Min.ComponentMin(Pair.Key);
            Result.Max = Result.Max.ComponentMax(Pair.Key);
            uint32 Slot = HashLiveColumn(Pair.Key) & (Slots - 1);
            while (Result.Texels[2 * Slot].Z > 0)
                Slot = (Slot + 1) & (Slots - 1);
            Result.Texels[2 * Slot] = FVector4f(Pair.Key.X, Pair.Key.Y, 1, 0);
            FVector4f Packed(0, 0, 0, 0);
            for (int32 I = 0; I < 3; ++I)
            {
                const uint8* Rows = Pair.Value.Rows + I * 3;
                Packed[I] = uint32(Rows[0]) | (uint32(Rows[1]) << 7) | (uint32(Rows[2]) << 14);
            }
            Result.Texels[2 * Slot + 1] = Packed;
        }
        return Result;
    }
}

struct FBridgeEndShellLod::FState
{
    struct FInstalledTile
    {
        TStrongObjectPtr<UMcEndShellMeshComponent> Component;
        uint64 Hash = 0;
    };

    AActor& Owner;
    TStrongObjectPtr<UMaterialInstanceDynamic> Material;
    TStrongObjectPtr<UTexture2D> MaskTexture;
    const TSharedRef<FEndShellRenderView, ESPMode::ThreadSafe> RenderView = MakeShared<FEndShellRenderView, ESPMode::ThreadSafe>();
    TMap<FIntPoint, FInstalledTile> Draws;
    FExploredTiles Explored;
    TSet<FIntPoint> LiveColumns;
    TFuture<FLiveMaskData> MaskJob;
    TFuture<FSeedDraws> SeedJob;
    TOptional<FSeedDraws> Pending;
    uint64 ContentRevision = 0;
    uint64 InstalledRevision = 0;
    uint64 WorldEpoch = 0;
    int32 NextUpload = 0;
    bool bMaskDirty = true;
    bool bMaterialLoadAttempted = false;
    bool bMaterialReady = false;
    bool bVisible = false;
    bool bHasView = false;
    bool bBridgeHasSeed = false;
    bool bSeedBuilt = false;
    int64 BridgeWorldSeed = DefaultFallbackSeed;
    int64 BuiltSeed = 0;
    FIntPoint BuiltCenter = FIntPoint::ZeroValue;
    int32 BuiltRadius = 0;
    FShellFrame View;
    double LodArcCm = 0.0;
    double VisibleArcCm = 0.0;
    double LodDistanceCm = 0.0;

    explicit FState(AActor& InOwner) : Owner(InOwner) {}

    bool Initialize()
    {
        if (bMaterialLoadAttempted) return Material.IsValid();
        bMaterialLoadAttempted = true;
        UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McEndLod.M_McEndLod"));
        if (!Base)
        {
            UE_LOG(LogBridgeEndShell, Error, TEXT("End shell material /Game/Bridge/M_McEndLod could not be loaded."));
            return false;
        }
#if WITH_EDITOR
        if (!Base->IsComplete()) Base->CacheShaders(EMaterialShaderPrecompileMode::Background);
#endif
        Material.Reset(UMaterialInstanceDynamic::Create(Base, &Owner));
        return Material.IsValid();
    }

    int64 ResolveEffectiveSeed() const
    {
        const FString Override = CVarEndShellSeed.GetValueOnGameThread().TrimStartAndEnd();
        int64 Parsed = 0;
        if (!Override.IsEmpty())
            return LexTryParseString(Parsed, *Override) ? Parsed : int64(GetTypeHash(Override));
        return bBridgeHasSeed ? BridgeWorldSeed : DefaultFallbackSeed;
    }

    void PublishView(const FShellFrame& Frame, double Arc)
    {
        ENQUEUE_RENDER_COMMAND(UpdateEndShellView)([Target = RenderView, Frame, Arc](FRHICommandListBase&)
        {
            *Target = {Frame, Arc};
        });
    }

    void UploadMask(FLiveMaskData&& Data)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftEndShellLiveMaskUpload);
        const int32 Height = Data.Texels.Num() / LiveMaskWidth;
        if (!MaskTexture || MaskTexture->GetSizeY() != Height)
        {
            UTexture2D* Texture = UTexture2D::CreateTransient(LiveMaskWidth, Height, PF_A32B32G32R32F);
            if (!Texture) return;
            Texture->SRGB = false;
            Texture->NeverStream = true;
            Texture->Filter = TF_Nearest;
            Texture->UpdateResource();
            MaskTexture.Reset(Texture);
            Material->SetTextureParameterValue(TEXT("EndLodLiveMask"), Texture);
        }
        const auto Texels = MakeShared<TArray<FVector4f>, ESPMode::ThreadSafe>(MoveTemp(Data.Texels));
        const auto Region = MakeShared<FUpdateTextureRegion2D, ESPMode::ThreadSafe>(0, 0, 0, 0, LiveMaskWidth, Height);
        MaskTexture->UpdateTextureRegions(0, 1, &Region.Get(), LiveMaskWidth * sizeof(FVector4f),
            sizeof(FVector4f), reinterpret_cast<uint8*>(Texels->GetData()),
            [Texels, Region](uint8*, const FUpdateTextureRegion2D*) {});
        Material->SetVectorParameterValue(TEXT("EndLodLiveMaskBounds"),
            FLinearColor(Data.Min.X, Data.Min.Y, Data.Max.X, Data.Max.Y));
    }

    void TickLiveMask()
    {
        if (MaskJob.IsReady())
        {
            FLiveMaskData Mask = MaskJob.Consume();
            if (Mask.Epoch == WorldEpoch) UploadMask(MoveTemp(Mask));
        }
        if (!bMaskDirty || MaskJob.IsValid()) return;
        bMaskDirty = false;
        if (LiveColumns.IsEmpty())
        {
            Material->SetVectorParameterValue(TEXT("EndLodLiveMaskBounds"), FLinearColor(0, 0, -1, -1));
            return;
        }
        MaskJob = Async(EAsyncExecution::ThreadPool, [Columns = LiveColumns.Array(), Epoch = WorldEpoch]()
        {
            return BuildLiveMask(Columns, Epoch);
        });
    }

    void DestroyTile(FIntPoint Key)
    {
        if (FInstalledTile* Tile = Draws.Find(Key))
        {
            Tile->Component->DestroyComponent();
            Draws.Remove(Key);
        }
    }

    void InstallTile(FReadyTile&& Ready)
    {
        DestroyTile(Ready.Key);
        UMcEndShellMeshComponent* Component = NewObject<UMcEndShellMeshComponent>(&Owner);
        Component->SetWorldLocation(Ready.Origin);
        const FVector High = FVector(FVector3f(Ready.Origin));
        const FVector Low = Ready.Origin - High;
        const FIntPoint CenterChunk = Ready.Key * RenderTileChunks + FIntPoint(RenderTileChunks / 2);
        Component->SetDefaultCustomPrimitiveDataVector4(0, FVector4(High.X, High.Y, High.Z, CenterChunk.X));
        Component->SetDefaultCustomPrimitiveDataVector4(4, FVector4(Low.X, Low.Y, Low.Z, CenterChunk.Y));
        Component->SetMaterial(0, Material.Get());
        Component->Initialize(MoveTemp(Ready.Mesh), Ready.Bounds, RenderView);
        Draws.Add(Ready.Key, {TStrongObjectPtr<UMcEndShellMeshComponent>(Component), Ready.Hash});
        Component->RegisterComponent();
    }

    void TickSeedWindow(FVector2D Focus, int64 Seed, int32 DesiredRadius)
    {
        if (SeedJob.IsReady())
        {
            FSeedDraws Ready = SeedJob.Consume();
            if (Ready.Seed == Seed && Ready.Epoch == WorldEpoch)
            {
                Pending.Emplace(MoveTemp(Ready));
                NextUpload = 0;
            }
        }
        if (Pending && bMaterialReady)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftEndShellUpload);
            const double Start = FPlatformTime::Seconds();
            int32 Operations = 0;
            int32 Vertices = 0;
            while (NextUpload < Pending->Uploads.Num())
            {
                auto& Tile = Pending->Uploads[NextUpload];
                if (Operations && Vertices + Tile.Vertices > 150000) break;
                Vertices += Tile.Vertices;
                InstallTile(MoveTemp(Tile));
                ++NextUpload;
                ++Operations;
                if (Operations == 8 || FPlatformTime::Seconds() - Start > 0.001) return;
            }
            if (NextUpload < Pending->Uploads.Num()) return;
            while (!Pending->Retirements.IsEmpty())
            {
                DestroyTile(Pending->Retirements.Pop(EAllowShrinking::No));
                if (++Operations == 8 || FPlatformTime::Seconds() - Start > 0.001) return;
            }
            BuiltSeed = Pending->Seed;
            BuiltCenter = Pending->Center;
            BuiltRadius = Pending->Radius;
            InstalledRevision = Pending->Revision;
            bSeedBuilt = true;
            UE_LOG(LogBridgeEndShell, Display,
                TEXT("End shell window published: center=(%d,%d) drawTiles=%d updated=%d"),
                BuiltCenter.X, BuiltCenter.Y, Draws.Num(), Pending->Uploads.Num());
            Pending.Reset();
        }
        if (SeedJob.IsValid() || Pending) return;
        if (bSeedBuilt && Seed == BuiltSeed && DesiredRadius <= BuiltRadius && ContentRevision == InstalledRevision &&
            FVector2D::DistSquared(Focus, FVector2D(BuiltCenter)) <= FMath::Square(double(WindowPrefetchThresholdBlocks)))
            return;

        const FIntPoint Center(FMath::RoundToInt32(Focus.X / RenderTileBlocks) * RenderTileBlocks,
            FMath::RoundToInt32(Focus.Y / RenderTileBlocks) * RenderTileBlocks);
        TMap<FIntPoint, uint64> Installed;
        Installed.Reserve(Draws.Num());
        for (const auto& Pair : Draws) Installed.Add(Pair.Key, Pair.Value.Hash);
        SeedJob = Async(EAsyncExecution::ThreadPool, [Seed, Center, DesiredRadius, Revision = ContentRevision, Epoch = WorldEpoch,
            Feature = Owner.GetWorld()->GetFeatureLevel(), Sources = Explored, Hashes = MoveTemp(Installed)]()
        {
            return BuildSeedDraws(Seed, Center, DesiredRadius, Revision, Epoch, Feature, Sources, Hashes);
        });
    }

    double LoadedDistance(FVector2D Focus) const
    {
        if (!bSeedBuilt) return 0.0;
        double Blocks = BuiltRadius - FVector2D::Distance(Focus, FVector2D(BuiltCenter));
        if (Pending)
            Blocks = FMath::Min(Blocks, Pending->Radius - FVector2D::Distance(Focus, FVector2D(Pending->Center)));
        return FMath::Max(0.0, Blocks - WindowEdgePaddingBlocks) * BlockCm;
    }
};

FBridgeEndShellLod::FBridgeEndShellLod(AActor& Owner) : State(MakeUnique<FState>(Owner)) {}

FBridgeEndShellLod::~FBridgeEndShellLod()
{
    for (auto& Pair : State->Draws) Pair.Value.Component->DestroyComponent();
}

void FBridgeEndShellLod::SetWorldSeed(int64 Seed, bool bHasSeed)
{
    State->BridgeWorldSeed = bHasSeed ? Seed : DefaultFallbackSeed;
    State->bBridgeHasSeed = bHasSeed;
}

void FBridgeEndShellLod::Hide()
{
    if (State->bVisible) State->PublishView(State->View, 0.0);
    State->bVisible = false;
    State->bHasView = false;
}

void FBridgeEndShellLod::ResetWorld()
{
    Hide();
    ++State->WorldEpoch;
    ++State->ContentRevision;
    State->Pending.Reset();
    State->LiveColumns.Reset();
    State->Explored.Reset();
    State->bSeedBuilt = false;
    State->bMaskDirty = true;
    if (State->Material)
        State->Material->SetVectorParameterValue(TEXT("EndLodLiveMaskBounds"), FLinearColor(0, 0, -1, -1));
    for (auto& Pair : State->Draws) Pair.Value.Component->DestroyComponent();
    State->Draws.Reset();
}

void FBridgeEndShellLod::SetColumnLive(FIntPoint Chunk, bool bLive)
{
    if (State->LiveColumns.Contains(Chunk) == bLive) return;
    if (bLive) State->LiveColumns.Add(Chunk);
    else State->LiveColumns.Remove(Chunk);
    State->bMaskDirty = true;
}

FShellFrame FBridgeEndShellLod::Present(const FVector& FocusMC, int32 ViewDistanceChunks, float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftEndShellPresent);
    FShellFrame Frame = MakeShellFrame(ToFlatCm(FocusMC));
    const bool bDrawShell = CVarEndShell.GetValueOnGameThread() != 0 &&
        Frame.MaxPolarAngle > UE_SMALL_NUMBER && State->Initialize();
    const bool bAutoRadius = CVarEndAutoShellRadius.GetValueOnGameThread() != 0;
    const double ViewFraction = double(ViewDistanceChunks - MinViewDistanceChunks) /
        (BridgeWire::MaxViewDistance - MinViewDistanceChunks);
    const double RequestedDistance = FMath::Lerp(double(MinLodRadiusBlocks), double(MaxLodRadiusBlocks),
        FMath::Clamp(ViewFraction, 0.0, 1.0)) * BlockCm;
    if (!State->bHasView || FMath::Abs(RequestedDistance - State->LodDistanceCm) >= LodDistanceUpdateThresholdCm)
        State->LodDistanceCm = RequestedDistance;

    const double ManualCapArcCm = Frame.MaxPolarAngle * Frame.RadiusCm;
    const FVector2D Focus(FocusMC.X, FocusMC.Z);
    if (bDrawShell)
    {
        // Cold editor shader compilation can overlap the first seed job. Publish
        // static draw commands only once the shared material can render.
        if (!State->bMaterialReady) State->bMaterialReady = State->Material->Parent->IsComplete();
        const double RequiredArcCm = FMath::Max3(ManualCapArcCm, Frame.FullBendCm, State->bHasView ? State->VisibleArcCm : 0.0);
        const int32 DesiredRadius = bAutoRadius ? MaxSeedWindowRadiusBlocks : FMath::Clamp(
            FMath::CeilToInt32((RequiredArcCm / BlockCm + WindowRecenterThresholdBlocks + WindowEdgePaddingBlocks) / TileBlocks) * TileBlocks,
            1024, MaxSeedWindowRadiusBlocks);
        State->TickSeedWindow(Focus, State->ResolveEffectiveSeed(), DesiredRadius);
        State->TickLiveMask();
    }

    const double TargetLodArc = bAutoRadius ? Frame.ArcDistance(State->LodDistanceCm) : ManualCapArcCm;
    double TargetRadius = Frame.RadiusCm;
    if (bAutoRadius)
    {
        const double MinRadius = ClampCVar(CVarEndMinShellRadius.GetValueOnGameThread(), DefaultMinShellRadiusCm,
            MinSupportedRadiusCm, MaxSupportedRadiusCm);
        const double MaxRadius = ClampCVar(CVarEndMaxShellRadius.GetValueOnGameThread(), DefaultMaxShellRadiusCm,
            MinSupportedRadiusCm, MaxSupportedRadiusCm);
        TargetRadius = FMath::Clamp(State->LodDistanceCm / FMath::Max(Frame.MaxPolarAngle, 0.2), MinRadius,
            FMath::Max(MinRadius, MaxRadius));
    }
    const FShellFrame Previous = State->View;
    const double PreviousArc = State->LodArcCm;
    const double Alpha = State->bHasView ? 1.0 - FMath::Exp(-ShellRadiusInterpSpeed * DeltaSeconds) : 1.0;
    Frame.RadiusCm = FMath::Lerp(Previous.RadiusCm, TargetRadius, Alpha);
    State->LodArcCm = FMath::Lerp(PreviousArc, TargetLodArc, Alpha);
    const bool bSettled = FMath::IsNearlyEqual(Frame.RadiusCm, TargetRadius, ShellSettleDistanceCm) &&
        FMath::IsNearlyEqual(State->LodArcCm, TargetLodArc, ShellSettleDistanceCm);
    if (bSettled)
    {
        Frame.RadiusCm = TargetRadius;
        State->LodArcCm = TargetLodArc;
    }

    const double LoadedRadius = bDrawShell ? State->LoadedDistance(Focus) : MaxLodRadiusBlocks * BlockCm;
    const double VisibleArc = FMath::Min3(Frame.MaxPolarAngle * Frame.RadiusCm, State->LodArcCm, Frame.ArcDistance(LoadedRadius));
    if (!bDrawShell)
    {
        if (State->bVisible) State->PublishView(Frame, 0.0);
        State->View = Frame;
        State->VisibleArcCm = VisibleArc;
        State->bHasView = true;
        State->bVisible = false;
        return Frame;
    }

    const double FadeEnd = VisibleArc / Frame.RadiusCm;
    const double FadeRatio = ClampCVar(CVarEndShellFadeStartRatio.GetValueOnGameThread(), DefaultFadeStartRatio, 0.0, 0.999);
    const double LiveRadiusBlocks = ViewDistanceChunks * ChunkBlocks;
    const float RimDarkening = CVarEndRimDarkening.GetValueOnGameThread() != 0 ? 1.0f : 0.0f;
    State->Material->SetVectorParameterValue(TEXT("EndLodClip"),
        FLinearColor(LiveRadiusBlocks * BlockCm, FadeEnd, FadeRatio * FadeEnd, RimDarkening));
#if !UE_BUILD_SHIPPING
    State->Material->SetScalarParameterValue(TEXT("EndLodCoverageProbe"), CVarEndShellCoverage.GetValueOnGameThread() != 0 ? 1.0f : 0.0f);
#endif

    const bool bFirstVisible = !State->bVisible && VisibleArc > 0.0;
    const bool bSettledThisFrame = bSettled && (Frame.RadiusCm != Previous.RadiusCm || State->LodArcCm != PreviousArc);
    UE_CLOG(bFirstVisible || (bSettledThisFrame && VisibleArc > 0.0), LogBridgeEndShell, Display,
        TEXT("End shell cap: radiusCm=%.0f coverage=%.5f polarLimit=%.6f visibleLimit=%.6f fadeStart=%.6f loadedCm=%.0f viewChunks=%d maxLodCm=%.0f"),
        Frame.RadiusCm, (1.0 - FMath::Cos(Frame.MaxPolarAngle)) * 0.5, Frame.MaxPolarAngle, FadeEnd,
        FadeRatio * FadeEnd, LoadedRadius, ViewDistanceChunks, State->LodDistanceCm);
    UE_CLOG(bFirstVisible, LogBridgeEndShell, Display,
        TEXT("End shell active: focusMC=%s liveRadius=%.1f staticTiles=%d liveColumns=%d"),
        *FocusMC.ToString(), LiveRadiusBlocks, State->Draws.Num(), State->LiveColumns.Num());

    if (bFirstVisible || !State->bHasView || Frame.PlayerCm != Previous.PlayerCm || Frame.RadiusCm != Previous.RadiusCm ||
        Frame.BendStartCm != Previous.BendStartCm || Frame.FullBendCm != Previous.FullBendCm ||
        Frame.MaxPolarAngle != Previous.MaxPolarAngle || State->VisibleArcCm != VisibleArc)
    {
        State->PublishView(Frame, VisibleArc);
    }
    State->View = Frame;
    State->VisibleArcCm = VisibleArc;
    State->bHasView = true;
    State->bVisible = VisibleArc > 0.0;
    return Frame;
}

FBridgeEndShellLod::FKeyLighting FBridgeEndShellLod::ReadKeyLighting(const UDirectionalLightComponent& Light)
{
    const FVector TowardKey = -Light.GetForwardVector();
    return {FLinearColor(TowardKey.X, TowardKey.Y, TowardKey.Z, Light.Intensity), Light.GetLightColor()};
}

void FBridgeEndShellLod::UpdateLighting(const UDirectionalLightComponent& Light, const FVector& DiskNormalWorld,
    float EffectiveRsBlocks)
{
    if (!State->bVisible) return;
    State->Material->SetVectorParameterValue(TEXT("EndLodDiskNormal"),
        FLinearColor(DiskNormalWorld.X, DiskNormalWorld.Y, DiskNormalWorld.Z, EffectiveRsBlocks));
    const FKeyLighting Key = ReadKeyLighting(Light);
    State->Material->SetVectorParameterValue(TEXT("EndLodKey"), Key.DirectionAndIlluminance);
    State->Material->SetVectorParameterValue(TEXT("EndLodKeyColor"), Key.Color);
}

bool FBridgeEndShellLod::ReplaceExploredColumn(FIntPoint Chunk, TConstArrayView<FTriangle> Triangles)
{
    if (!ValidExploredInput(Chunk, Chunk, Triangles)) return false;
    State->Explored.FindOrAdd(TileOf(Chunk)).Columns.Add(Chunk, MakeShared<TArray<FTriangle>, ESPMode::ThreadSafe>(Triangles));
    ++State->ContentRevision;
    return true;
}

bool FBridgeEndShellLod::ReplaceExploredTile(FIntPoint Key, TConstArrayView<FTriangle> Triangles)
{
    constexpr int32 Limit = BridgeWire::MaxChunkCoordinate / ChunksPerEdge;
    if (Key.X < -Limit || Key.Y < -Limit || Key.X >= Limit || Key.Y >= Limit) return false;
    if (!ValidExploredInput(ChunkAt(Key, 0), ChunkAt(Key, ColumnsPerTile - 1), Triangles)) return false;
    FExploredTile& Source = State->Explored.FindOrAdd(Key);
    Source.WholeTile = MakeShared<TArray<FTriangle>, ESPMode::ThreadSafe>(Triangles);
    Source.Columns.Reset();
    ++State->ContentRevision;
    return true;
}

