#include "ClipmapExternalLodData.h"
#include "Algo/AllOf.h"
#include "Algo/BinarySearch.h"
#include "AnvilDynamicMaterials.h"
#include "Containers/ChunkedArray.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 WaterUnits = ExternalLodWaterUnits;
constexpr int32 VoxyUnits = ExternalLodVoxyModelUnits;
constexpr int32 WaterToVoxy = WaterUnits / VoxyUnits;
constexpr uint32 VoxyFullFace = 0xf0f0u;
constexpr uint32 NoVisual = 1023;
constexpr int32 UnknownFluidHeight = -2;
constexpr int32 SolidFluidHeight = -1;
constexpr int32 HeavyFluidHeight = (4 * WaterUnits + 4) / 5;

struct FSpanRange
{
    int32 Min, Max;
};

template <typename Ranges, typename Emit>
void VisitUncovered(FSpanRange Range, const Ranges& Covered, Emit&& OnRange)
{
    // Covered is sorted by its start. It may contain overlapping ranges.
    if (Range.Min >= Range.Max) return;
    int32 Cursor = Range.Min;
    for (const FSpanRange& Cut : Covered)
    {
        if (Cut.Max <= Cursor) continue;
        if (Cut.Min >= Range.Max) break;
        if (Cut.Min > Cursor) OnRange(FSpanRange{Cursor, Cut.Min});
        Cursor = Cut.Max;
        if (Cursor >= Range.Max) return;
    }
    if (Cursor < Range.Max) OnRange(FSpanRange{Cursor, Range.Max});
}

struct FRun
{
    const FExternalLodPage* Owner;
    FExternalLodAppearance Appearance;
    int32 Min, Max, WaterMax;
};

struct FResolvedColumn
{
    TArray<FRun, TInlineAllocator<24>> Runs;
    TArray<FSpanRange, TInlineAllocator<3>> FineCoverage;

    const FRun* At(int32 Height) const
    {
        const int32 Index = Algo::UpperBoundBy(Runs, Height, [](const FRun& Run) { return Run.Min; }) - 1;
        return Index >= 0 && Height < Runs[Index].Max ? &Runs[Index] : nullptr;
    }
};

struct FWaterHeights
{
    // Top faces use NW, NE, SW, SE. Side faces use bottom-start, bottom-end, top-start, top-end.
    int32 Corner[4];
};

struct FFaceRect
{
    FIntVector Min, Max; // Block units on X/Z and Q12 block units on Y.
    uint32 Color, Material;
    EFace Face;
    uint64 WaterHeights = 0;
};

struct FVoxyFaceRect
{
    FIntVector Min, Max; // Page-local Q6 on all three axes.
    uint32 Flags, Info, FaceData, Tint, BedMaterial;

    int32 Axis() const { return (Info & 7u) >> 1u; }
    auto MaterialKey() const { return MakeTuple(Info, Flags, FaceData, Tint, BedMaterial); }
};

FIntPoint ChunkAt(FIntPoint Block)
{
    return FIntPoint(Block.X >> 4, Block.Y >> 4);
}

FIntRect Footprint(const FExternalLodPage& Page)
{
    const FIntVector Max = Page.Max();
    return {Page.Key.Origin.X, Page.Key.Origin.Z, Max.X, Max.Z};
}

// A native Voxy section spans 32, 64, 128, 256 or 512 blocks. Every section
// edge and every cell therefore respects the same 32-block bucket boundaries.
// Bit 0 and the last bit are the vertical neighbor layers outside the page.
struct FVoxyColumnBucket
{
    TArray<const FExternalLodPage*, TInlineAllocator<6>> Pages;
    uint32 Claimed = 0;
    uint32 FinerCoverage = 0;
    uint32 PartialFiner = 0;
    uint32 Finer[4]{};
};

class FNativePageMesher
{
public:
    FNativePageMesher(const FExternalLodConfig& InConfig, const FExternalLodPage& InPage,
        TConstArrayView<const FExternalLodPage*> InNeighbors, const FExternalLodDictionary& InDictionary,
        MinecraftAnvil::FDynamicMaterialRegistry* InMaterials)
        : Config(InConfig), Page(InPage), Neighbors(InNeighbors), Dictionary(InDictionary), Materials(InMaterials)
    {
        Result.Key = Page.Key;
        bCollectSurface = Config.Source == EExternalLodSource::Voxy && Config.World.Dimension == TEXT("minecraft:overworld");
    }

    FExternalLodMesh Build(int64 MaxPackedBytes)
    {
        const int32 Step = Page.Step();
        if (Config.Source == EExternalLodSource::Voxy) IndexVoxyColumns();
        for (int32 Z = 0; Z < Page.Depth; ++Z)
        {
            for (int32 X = 0; X < Page.Width; ++X)
            {
                const auto Column = Page.ReadColumn(Z * Page.Width + X);
                if (!Column.HasSpans()) continue;
                const FIntPoint At(Page.Key.Origin.X + X * Step, Page.Key.Origin.Z + Z * Step);
                if (BucketStride) BuildVoxyColumn(At, Column);
                else BuildPiece(FIntRect(At, At + FIntPoint(Step, Step)));
            }
        }
        Result.UnresolvedBlocks = UnresolvedBlocks.Num();
        Result.UnresolvedBiomes = UnresolvedBiomes.Num();
        Result.UnresolvedVoxyModels = UnresolvedVoxyModels.Num();
        Merge(Solid, false);
        Merge(Solid, true, Config.Source == EExternalLodSource::DistantHorizons);
        Merge(Water, false);
        Merge(Water, true);
        for (auto& Faces : VoxyFaces)
        {
            MergeVoxy(Faces, false);
            MergeVoxy(Faces, true);
        }
        const FIntVector QOrigin(Page.Key.Origin.X, Page.Key.Origin.Y * WaterUnits, Page.Key.Origin.Z);
        const bool bCompactDhSolid = Config.Source == EExternalLodSource::DistantHorizons && Page.Key.Detail <= 4
            && Algo::AllOf(Solid, [this, &QOrigin](const FFaceRect& Face)
            {
                // Keep one contiguous solid brick per part, including its original face order.
                return !Face.WaterHeights && CanPackExternalLodDhSolid(Page.Key.Detail, Face.Min - QOrigin,
                    Face.Max - QOrigin, {Face.Color, Face.Material});
            });
        const int32 SolidFormat = bCompactDhSolid ? ClipmapNativeDhSolidBrick : ClipmapNativeWideBrick;
        const int64 WideFaces = int64(Water.Num()) + VoxyFaces[0].Num() + VoxyFaces[1].Num();
        const int64 QuadBytes = (int64(Solid.Num()) * ClipmapQuadWordsPerFace(SolidFormat)
            + WideFaces * ExternalLodQuadStride) * sizeof(FPackedClipmapQuad);
        if (QuadBytes > MaxPackedBytes)
        {
            Result.PackedBudgetExceededBytes = QuadBytes;
            return MoveTemp(Result);
        }
        Pack(Solid, EChannel::Solid, SolidFormat, QOrigin);
        Pack(Water, EChannel::Water, ClipmapNativeWideBrick, QOrigin);
        PackVoxy(VoxyFaces[0], EChannel::VoxyMasked);
        PackVoxy(VoxyFaces[1], EChannel::VoxyTranslucent);
        if (SurfaceTile.RowCount)
        {
            SurfaceTile.OriginChunk = ChunkAt(FIntPoint(Page.Key.Origin.X, Page.Key.Origin.Z));
            Result.VoxySurface = MakeShared<FClipmapVoxySurfaceTile, ESPMode::ThreadSafe>(SurfaceTile);
        }
        return MoveTemp(Result);
    }

private:
    static constexpr int32 BucketEdge = VoxyColumnPacking::Edge;

    static uint32 LayerMask(int32 Begin, int32 End)
    {
        checkSlow(Begin >= -BucketEdge && End <= 17 * BucketEdge && Begin < End);
        const int32 First = (Begin + BucketEdge) / BucketEdge;
        const int32 Past = (End + 2 * BucketEdge - 1) / BucketEdge;
        return (1u << Past) - (1u << First);
    }

    void IndexVoxyColumns()
    {
        // The wire validates aligned 32^3 sections before admission.
        check(Page.Width == BucketEdge && Page.Depth == BucketEdge && Page.Key.Detail <= 4);
        BucketStride = Page.Step() + 2;
        VoxyBuckets.SetNum(BucketStride * BucketStride);
        const FIntVector Origin = Page.Key.Origin;
        const auto BucketCoord = [this](int32 Offset)
        {
            return FMath::Clamp(Offset / BucketEdge + 1, 0, BucketStride);
        };
        for (const FExternalLodPage* Candidate : Neighbors)
        {
            if (!Candidate->Covered) continue;
            const FIntVector Min = Candidate->Key.Origin - Origin;
            const FIntVector Max = Candidate->Max() - Origin;
            const int32 Begin = FMath::Max(Min.Y, -1), End = FMath::Min(Max.Y, Page.Height + 1);
            if (Begin >= End) continue;
            const uint32 Layers = LayerMask(Begin, End);
            const int32 X0 = BucketCoord(Min.X), X1 = BucketCoord(Max.X);
            const int32 Z0 = BucketCoord(Min.Z), Z1 = BucketCoord(Max.Z);
            for (int32 Z = Z0; Z < Z1; ++Z)
                for (int32 X = X0; X < X1; ++X)
                {
                    auto& Bucket = VoxyBuckets[Z * BucketStride + X];
                    const uint32 Open = Layers & ~Bucket.Claimed;
                    if (!Open) continue;
                    Bucket.Pages.Add(Candidate);
                    // A partial page can refine individual samples. It is never
                    // proof that an entire layer (including known air) is owned.
                    const bool bComplete = Candidate->Covered == Candidate->NumColumns();
                    if (bComplete) Bucket.Claimed |= Open;
                    if (Candidate->Key.Detail < Page.Key.Detail)
                    {
                        Bucket.Finer[Candidate->Key.Detail] |= Open;
                        if (bComplete) Bucket.FinerCoverage |= Open;
                        else Bucket.PartialFiner |= Open;
                    }
                }
        }
    }

    const FVoxyColumnBucket& BucketAt(FIntPoint At) const
    {
        const int32 X = (At.X - Page.Key.Origin.X + BucketEdge) / BucketEdge;
        const int32 Z = (At.Y - Page.Key.Origin.Z + BucketEdge) / BucketEdge;
        checkSlow(X >= 0 && X < BucketStride && Z >= 0 && Z < BucketStride);
        return VoxyBuckets[Z * BucketStride + X];
    }

    TConstArrayView<const FExternalLodPage*> PagesAt(FIntPoint At) const
    {
        if (!BucketStride) return Neighbors;
        return BucketAt(At).Pages;
    }

    int32 SampleStep(const FVoxyColumnBucket& Bucket, uint32 Layers) const
    {
        int32 Detail = 0;
        while (Detail < Page.Key.Detail && !(Bucket.Finer[Detail] & Layers)) ++Detail;
        return 1 << Detail;
    }

    static bool IsWholeCube(const FExternalLodVoxyModel& Model)
    {
        return Algo::AllOf(Model.Faces, [](uint32 Data) { return (Data & 0x003fffffu) == VoxyFullFace; });
    }

    static bool CanRetile(const FExternalLodVoxyModel& Model)
    {
        // Bit 23 enables cutout only after a face grows beyond a single cell.
        // Keep the exact original partition for those models and for alpha blending.
        return !Model.IsTranslucent() && Algo::AllOf(Model.Faces, [](uint32 Data)
            { return (Data & (0x003fffffu | (1u << 23))) == VoxyFullFace; });
    }

    void BuildVoxyColumn(FIntPoint At, FExternalLodColumnReader Column)
    {
        const auto& Bucket = BucketAt(At);
        const int32 Floor = Config.World.MinY - Page.Key.Origin.Y;
        const int32 Ceiling = Floor + Config.World.Height;
        uint32 Samples = 0;
        while (Column.HasSpans())
        {
            const auto Span = Column.Next();
            if (!Span.IsSolid() && !Span.IsWater()) continue;
            const int32 Begin = FMath::Max<int32>(Span.Begin, Floor);
            const int32 End = FMath::Min<int32>(Span.End, Ceiling);
            if (Begin >= End) continue;
            const uint32 Visible = LayerMask(Begin, End) & ~Bucket.FinerCoverage;
            // Top/bottom lighting, water and occlusion can sample one block
            // across the boundary, including cuts in the middle of a span.
            Samples |= (Visible | (Visible << 1) | (Visible >> 1)) & LayerMask(Begin - 1, End + 1);
        }
        if (!Samples) return;
        const int32 Size = SampleStep(Bucket, Samples);
        if (Size < Page.Step() && Config.bVoxyModels && !(Bucket.PartialFiner & Samples))
        {
            // Complete finer sections own whole 32-block layers. The surviving
            // solid runs are identical across this cell. Only a horizontal face
            // touching the next layer needs the finer XZ samples. Side faces
            // already walk the opposite column at each actual edge.
            const auto& Own = Resolve(At);
            if (Algo::AllOf(Own.Runs, [this](const FRun& Run)
                {
                    if (Run.Owner != &Page) return true;
                    if (Run.Appearance.IsWater()) return false;
                    if (!Run.Appearance.IsSolid()) return true;
                    const auto* Model = VoxyModel(&Run);
                    return Model && CanRetile(*Model);
                }))
            {
                EmitPiece(FIntRect(At, At + FIntPoint(Page.Step(), Page.Step())), &Bucket);
                return;
            }
        }
        for (int32 Dz = 0; Dz < Page.Step(); Dz += Size)
            for (int32 Dx = 0; Dx < Page.Step(); Dx += Size)
            {
                const FIntPoint Min = At + FIntPoint(Dx, Dz);
                EmitPiece(FIntRect(Min, Min + FIntPoint(Size, Size)));
            }
    }

    const FResolvedColumn& Resolve(FIntPoint At)
    {
        if (const int32* Existing = ResolvedIndices.Find(At)) return Resolved[*Existing];
        const int32 Slot = Resolved.Add();
        ResolvedIndices.Add(At, Slot);
        FResolvedColumn& ColumnGeometry = Resolved[Slot];
        auto& Runs = ColumnGeometry.Runs;
        TArray<FSpanRange, TInlineAllocator<16>> Claimed;
        const int32 FloorY = Config.World.MinY;
        const int32 CeilingY = FloorY + Config.World.Height;
        // Neighbors are ordered finest first. A known-empty column still owns its interval.
        for (const FExternalLodPage* Candidate : PagesAt(At))
        {
            auto Column = Candidate->At(At.X, At.Y);
            if (!Column.IsKnown()) continue;
            const int32 Base = Candidate->Key.Origin.Y;
            const FSpanRange Volume{FMath::Max(Base, FloorY) * WaterUnits,
                FMath::Min(Base + Candidate->Height, CeilingY) * WaterUnits};
            if (Volume.Min >= Volume.Max) continue;
            if (Config.bFluidCorners && Page.Key.Detail == 0 && Candidate->Key.Detail == 0)
                ColumnGeometry.FineCoverage.Add(Volume);
            while (Column.HasSpans())
            {
                const auto Span = Column.Next();
                const int32 Top = (Base + Span.End) * WaterUnits;
                const int32 WaterTop = Span.IsWater() ? Top - WaterUnits + Span.WaterTop : 0;
                const FSpanRange Extent{FMath::Max((Base + Span.Begin) * WaterUnits, Volume.Min), FMath::Min(Top, Volume.Max)};
                VisitUncovered(Extent, Claimed, [&](FSpanRange Open)
                {
                    Runs.Add({Candidate, Span.Appearance(), Open.Min, Open.Max, FMath::Min(Open.Max, WaterTop)});
                });
            }
            // A known DH column owns the whole vertical interval, including
            // explicit gaps and empty columns. No coarse span can follow it.
            if (Config.Source == EExternalLodSource::DistantHorizons
                && Volume.Min == FloorY * WaterUnits && Volume.Max == CeilingY * WaterUnits) break;
            Claimed.Add(Volume);
            Claimed.Sort([](FSpanRange A, FSpanRange B) { return A.Min < B.Min; });
        }
        Runs.Sort([](const FRun& A, const FRun& B) { return A.Min < B.Min; });
        for (int32 Index = 1; Index < Runs.Num(); ++Index)
        {
            FRun& Below = Runs[Index - 1];
            const FRun& Above = Runs[Index];
            if (Below.Appearance.IsWater() && Above.Appearance.IsWater() && Below.Max == Above.Min) Below.WaterMax = Below.Max;
        }
        return ColumnGeometry;
    }

    int32 FluidHeightAt(FIntPoint At, int32 Y)
    {
        const auto& Column = Resolve(At);
        const auto Covered = [&Column](int32 Height)
        {
            return Column.FineCoverage.ContainsByPredicate([Height](FSpanRange Range)
                { return Range.Min <= Height && Height < Range.Max; });
        };
        if (!Covered(Y)) return UnknownFluidHeight;
        const FRun* Run = Column.At(Y);
        if (!Run) return 0;
        if (!Run->Appearance.IsWater()) return Run->Appearance.IsCornerSolid() ? SolidFluidHeight : 0;

        const int32 Above = Y + WaterUnits;
        if (Above < Run->Max) return WaterUnits;
        if (Above < (Config.World.MinY + Config.World.Height) * WaterUnits && !Covered(Above)) return UnknownFluidHeight;
        const FRun* Upper = Column.At(Above);
        return Upper && Upper->Appearance.IsWater() ? WaterUnits : Run->Appearance.WaterTop;
    }

    int32 FluidCorner(FIntPoint At, int32 Y, int32 Center, int32 X, int32 Z)
    {
        const int32 A = FluidHeightAt(At + FIntPoint(X, 0), Y);
        const int32 B = FluidHeightAt(At + FIntPoint(0, Z), Y);
        if (A == WaterUnits || B == WaterUnits) return WaterUnits;
        if (A == UnknownFluidHeight || B == UnknownFluidHeight) return UnknownFluidHeight;
        const int32 C = A > 0 || B > 0 ? FluidHeightAt(At + FIntPoint(X, Z), Y) : SolidFluidHeight;
        if (C == WaterUnits || C == UnknownFluidHeight) return C;

        int32 Sum = 0, Weight = 0;
        for (const int32 Height : {Center, A, B, C})
        {
            if (Height < 0) continue;
            const int32 W = Height >= HeavyFluidHeight ? 10 : 1;
            Sum += Height * W;
            Weight += W;
        }
        return (Sum + Weight / 2) / Weight;
    }

    TOptional<FWaterHeights> WaterTop(FIntPoint At, int32 Y)
    {
        if (!Config.bFluidCorners || Page.Key.Detail != 0) return {};
        const FIntVector Key(At.X, Y / WaterUnits, At.Y);
        if (const auto* Existing = WaterTops.Find(Key)) return *Existing;

        TOptional<FWaterHeights> Heights;
        const int32 Center = FluidHeightAt(At, Y);
        if (Center == WaterUnits) Heights = FWaterHeights{WaterUnits, WaterUnits, WaterUnits, WaterUnits};
        else if (Center > 0)
        {
            const FWaterHeights Samples{FluidCorner(At, Y, Center, -1, -1), FluidCorner(At, Y, Center, 1, -1),
                FluidCorner(At, Y, Center, -1, 1), FluidCorner(At, Y, Center, 1, 1)};
            if (Samples.Corner[0] >= 0 && Samples.Corner[1] >= 0 && Samples.Corner[2] >= 0 && Samples.Corner[3] >= 0)
                Heights = Samples;
        }
        WaterTops.Add(Key, Heights);
        return Heights;
    }

    void BuildPiece(FIntRect Bounds)
    {
        const int32 Size = Bounds.Width();
        for (const FExternalLodPage* Candidate : Neighbors)
        {
            if (Candidate->Key.Detail >= Page.Key.Detail) break;
            if (!Candidate->Covered) continue;
            const FIntRect Child = Footprint(*Candidate);
            const int32 VerticalMargin = Config.bVoxyModels ? 1 : 0;
            if (!Bounds.Intersect(Child) || Candidate->Max().Y <= Page.Key.Origin.Y - VerticalMargin
                || Candidate->Key.Origin.Y >= Page.Max().Y + VerticalMargin) continue;
            if (Candidate->Covered == Candidate->NumColumns() && Child.Min.X <= Bounds.Min.X && Child.Min.Y <= Bounds.Min.Y
                && Child.Max.X >= Bounds.Max.X && Child.Max.Y >= Bounds.Max.Y
                && Candidate->Key.Origin.Y <= Page.Key.Origin.Y && Candidate->Max().Y >= Page.Max().Y) return;
            if (Candidate->Step() >= Size) continue;
            const int32 Half = Size / 2;
            for (int32 Dz : {0, Half})
            {
                for (int32 Dx : {0, Half})
                {
                    const FIntPoint Min = Bounds.Min + FIntPoint(Dx, Dz);
                    BuildPiece(FIntRect(Min, Min + FIntPoint(Half, Half)));
                }
            }
            return;
        }

        EmitPiece(Bounds);
    }

    void EmitPiece(FIntRect Bounds, const FVoxyColumnBucket* CapSamples = nullptr)
    {
        const FResolvedColumn& Own = Resolve(Bounds.Min);
        for (const FRun& Run : Own.Runs)
        {
            if (Run.Owner != &Page) continue;
            if (Run.Appearance.IsSolid())
            {
                if (Config.bVoxyModels) EmitVoxyRun(Bounds, Own, Run, CapSamples);
                else EmitHorizontal(Bounds, Own, Run, false);
            }
            if (Run.Appearance.IsWater() && Run.WaterMax > Run.Min) EmitHorizontal(Bounds, Own, Run, true);
        }
        if (!Own.Runs.ContainsByPredicate([this](const FRun& Run)
            { return Run.Owner == &Page && ((!Config.bVoxyModels && Run.Appearance.IsSolid()) || Run.Appearance.IsWater()); })) return;
        EmitEdge(Bounds, Own, 0, false, Bounds.Min.Y, Bounds.Max.Y);
        EmitEdge(Bounds, Own, 0, true, Bounds.Min.Y, Bounds.Max.Y);
        EmitEdge(Bounds, Own, 2, false, Bounds.Min.X, Bounds.Max.X);
        EmitEdge(Bounds, Own, 2, true, Bounds.Min.X, Bounds.Max.X);
    }

    const FExternalLodVoxyModel* VoxyModel(const FRun* Run)
    {
        if (!Run || !Run->Appearance.IsSolid()) return nullptr;
        if (const auto* Model = Dictionary.Voxy.FindBlock(Run->Appearance.Block)) return Model->Get();
        UnresolvedVoxyModels.Add(Run->Appearance.Block);
        return nullptr;
    }

    uint32 VoxyWetBedMaterial(uint32 BlockId, FIntPoint At)
    {
        if (const auto* Existing = VoxyWetBedMaterials.Find(BlockId)) return *Existing;
        uint32& Index = VoxyWetBedMaterials.Add(BlockId, MAX_uint32);
        const FString* Key = Dictionary.Blocks.Find(BlockId);
        if (!Key) return Index;
        const FTCHARToUTF8 Utf8(**Key);
        const int32 Canonical = MinecraftAnvil::FindCanonicalBlockVisualIndex(FAnsiStringView(Utf8.Get(), Utf8.Length()));
        if (Canonical != INDEX_NONE) Index = uint32(Canonical);
        else if (Materials)
        {
            MinecraftAnvil::FBlockMaterial Material;
            if (Materials->FindBlock(*Key, ChunkAt(At), Material, MinecraftAnvil::EMaterialDependencySource::ExternalLod)
                && Material.VisualIndex < MinecraftAnvil::MaxCanonicalBlockVisuals) Index = Material.VisualIndex;
        }
        return Index;
    }

    bool IsVoxyLeaf(uint32 Block)
    {
        if (const bool* Found = VoxyLeaves.Find(Block)) return *Found;
        const FString* Key = Dictionary.Blocks.Find(Block);
        int32 At;
        const bool bLeaf = Key && (Key->FindChar('[', At) ? FStringView(*Key).Left(At) : FStringView(*Key)).EndsWith(TEXT("_leaves"));
        VoxyLeaves.Add(Block, bLeaf);
        return bLeaf;
    }

    void AddVoxyFace(const FExternalLodVoxyModel& Model, EFace Face, const FRun& Run, const FRun* Neighbor,
        FIntPoint At, FIntVector Min, FIntVector Max, int32 WaterContactSample)
    {
        const uint8 SourceFace = ExternalLodVoxyFace(Face);
        const uint8 FaceMeta = Model.FaceMetadata(SourceFace);
        const auto* Opposite = VoxyModel(Neighbor);
        if (Opposite && ((Model.CullsSame() && Model.Id == Opposite->Id)
            || ((Model.IsFullyOpaque() || (FaceMeta & 4)) && Opposite->FaceOccludes(SourceFace ^ 1u)))) return;

        uint32 Tint = Model.StaticTint;
        if (Model.UsesBiomeLut())
        {
            const auto* Color = Dictionary.Voxy.FindTint(Model.Id, Run.Appearance.Biome);
            if (!Color)
            {
                UnresolvedVoxyModels.Add(Run.Appearance.Block);
                return;
            }
            Tint = *Color;
        }
        const uint8 Light = (FaceMeta & 8) && !Model.IsFullyOpaque() ? Run.Appearance.Light : Neighbor ? Neighbor->Appearance.Light : 0;
        const uint8 FaceLight = (Light & 15u) | (FMath::Max<uint8>(Light >> 4, Model.LightEmission()) << 4);
        const uint32 Data = Model.Faces[SourceFace];
        const bool bWet = ((Data >> 16u) & 63u) == 0u && WaterReaches(Neighbor, WaterContactSample);
        const bool bReceiver = bWet && Page.Key.Detail == 0 && Neighbor->Owner->Key.Detail == 0;
        const uint32 Flags = ExternalLodQuadVoxyModel | (Model.IsShaded() ? ExternalLodQuadVoxyShaded : 0u)
            | (bWet && !bReceiver ? ExternalLodModelWaterContact : 0u)
            | (IsVoxyLeaf(Run.Appearance.Block) ? ExternalLodQuadVoxyLeaf : 0u)
            | (Model.IsDoubleSided() ? ExternalLodQuadVoxyDoubleSided : 0u)
            | (Model.IsTranslucent() ? ExternalLodQuadVoxyTranslucent : 0u) | (bReceiver ? ExternalLodQuadWaterReceiver : 0u);
        const uint32 Info = uint32(Face) | (uint32(FaceLight) << 3) | (uint32(Model.GpuSlot) << 11) | (uint32(Page.Key.Detail) << 28);
        VoxyFaces[Model.IsTranslucent()].Add({Min, Max, Flags, Info, Data, Tint,
            bReceiver ? VoxyWetBedMaterial(Run.Appearance.Block, At) : MAX_uint32});
    }

    int32 NextEdgeSample(int32 Axis, int32 Outside, int32 From, int32 To) const
    {
        if (To - From <= 1) return To;
        const int32 Axis2 = Axis ? 1 : 0;
        int32 Next = To;
        const FIntPoint Sample = Axis ? FIntPoint(From, Outside) : FIntPoint(Outside, From);
        for (const FExternalLodPage* Candidate : PagesAt(Sample))
        {
            if (!Candidate->Covered) continue;
            const FIntRect Bounds = Footprint(*Candidate);
            if (Outside < Bounds.Min[Axis2] || Outside >= Bounds.Max[Axis2]) continue;
            const int32 Min = Bounds.Min[1 - Axis2], Max = Bounds.Max[1 - Axis2];
            if (Min > From) Next = FMath::Min(Next, Min);
            else if (From < Max)
            {
                const int32 Step = Candidate->Step();
                const int32 Boundary = Min + ((From - Min) / Step + 1) * Step;
                Next = FMath::Min(Next, Boundary);
            }
        }
        return Next;
    }

    void EmitFineCap(const FVoxyColumnBucket& Bucket, const FExternalLodVoxyModel& Model, EFace Face, const FRun& Run,
        int32 Row, int32 NeighborY, FIntVector Min, FIntVector Max)
    {
        // Fine sections are complete here. At this Y, the first one in the
        // finest-first list owns the entire footprint, including known air.
        // A dry cube only needs the facing sample's appearance and water
        // contact, not all the runs across the page's vertical extent.
        const FIntVector Origin = Page.Key.Origin;
        const int32 Y = Origin.Y + Row;
        for (const FExternalLodPage* Candidate : Bucket.Pages)
        {
            const int32 Base = Candidate->Key.Origin.Y, Local = Y - Base;
            if (Local < 0 || Local >= Candidate->Height) continue;
            checkSlow(Candidate->Covered == Candidate->NumColumns() && Candidate->Key.Detail < Page.Key.Detail);
            const int32 Pitch = Candidate->Step() * VoxyUnits;
            for (int32 Z = Min.Z; Z < Max.Z; Z += Pitch)
                for (int32 X = Min.X; X < Max.X; X += Pitch)
                {
                    const FIntPoint At(Origin.X + X / VoxyUnits, Origin.Z + Z / VoxyUnits);
                    auto Column = Candidate->At(At.X, At.Y);
                    TOptional<FRun> Neighbor;
                    while (Column.HasSpans())
                    {
                        const auto Span = Column.Next();
                        if (Span.Begin > Local) break;
                        if (Span.End <= Local) continue;
                        const int32 Top = (Base + Span.End) * WaterUnits;
                        Neighbor = FRun{Candidate, Span.Appearance(), (Base + Span.Begin) * WaterUnits, Top,
                            Span.IsWater() ? Top - WaterUnits + Span.WaterTop : 0};
                        break;
                    }
                    AddVoxyFace(Model, Face, Run, Neighbor ? &*Neighbor : nullptr, At,
                        {X, Min.Y, Z}, {X + Pitch, Max.Y, Z + Pitch}, NeighborY + 1);
                }
            return;
        }
        checkNoEntry();
    }

    void EmitVoxySide(const FExternalLodVoxyModel& Model, EFace Face, const FRun& Run, FIntPoint At, int32 Outside,
        FIntVector Min, FIntVector Max, bool bCut, bool bRetile)
    {
        const int32 Axis = int32(Face) >> 1, Tangent = 2 - Axis;
        const FIntVector Origin = Page.Key.Origin;
        const int32 YBase = Origin.Y * WaterUnits, HorizontalBase = Origin[Tangent];
        const int32 To = HorizontalBase + FMath::DivideAndRoundUp(Max[Tangent], VoxyUnits);
        // A covered layer below a wall cannot affect it. Include the sample
        // above the wall because connected water can fill its top cell.
        const uint32 Layers = bRetile ? LayerMask(Min.Y / VoxyUnits, Max.Y / VoxyUnits + 1) : 0;
        for (int32 From = HorizontalBase + Min[Tangent] / VoxyUnits; From < To;)
        {
            const FIntPoint Sample = Axis ? FIntPoint(From, Outside) : FIntPoint(Outside, From);
            const int32 Next = bRetile ? From + SampleStep(BucketAt(Sample), Layers) : NextEdgeSample(Axis, Outside, From, To);
            checkSlow(Next <= To);
            const FResolvedColumn& Opposite = Resolve(Sample);
            FIntVector SliceMin = Min, SliceMax = Max;
            SliceMin[Tangent] = FMath::Max(Min[Tangent], (From - HorizontalBase) * VoxyUnits);
            SliceMax[Tangent] = FMath::Min(Max[Tangent], (Next - HorizontalBase) * VoxyUnits);
            const auto Emit = [&](int32 Start, int32 End, const FRun* Neighbor)
            {
                if (Start >= End || (bCut && Neighbor && Neighbor->Owner == &Page)) return;
                SliceMin.Y = (Start - YBase) / WaterToVoxy;
                SliceMax.Y = (End - YBase) / WaterToVoxy;
                AddVoxyFace(Model, Face, Run, Neighbor, At, SliceMin, SliceMax, End);
            };
            int32 Start = YBase + Min.Y * WaterToVoxy;
            const int32 End = YBase + Max.Y * WaterToVoxy;
            for (const FRun& Neighbor : Opposite.Runs)
            {
                if (Neighbor.Min >= End) break;
                if (Neighbor.Max <= Start) continue;
                Emit(Start, Neighbor.Min, nullptr);
                int32 LitFrom = FMath::Max(Start, Neighbor.Min);
                const int32 LitEnd = FMath::Min(End, Neighbor.Max);
                if (Neighbor.Appearance.IsWater() && !Neighbor.Appearance.IsSolid())
                {
                    // Whole submerged faces and the partially submerged top cell have different receiver state.
                    const int32 WetCeiling = Neighbor.WaterMax & ~(WaterUnits - 1);
                    if (LitFrom < WetCeiling && WetCeiling < LitEnd)
                    {
                        Emit(LitFrom, WetCeiling, &Neighbor);
                        LitFrom = WetCeiling;
                    }
                }
                Emit(LitFrom, LitEnd, &Neighbor);
                Start = LitEnd;
            }
            Emit(Start, End, nullptr);
            From = Next;
        }
    }

    void EmitVoxyRun(FIntRect Piece, const FResolvedColumn& Own, const FRun& Run, const FVoxyColumnBucket* CapSamples)
    {
        const auto* Model = VoxyModel(&Run);
        if (!Model) return;
        const FIntVector Origin = Page.Key.Origin;
        const int32 Step = Page.Step(), CellUnits = Step * VoxyUnits, YBase = Origin.Y * WaterUnits;
        const FIntVector ClipMin((Piece.Min.X - Origin.X) * VoxyUnits, (Run.Min - YBase) / WaterToVoxy,
            (Piece.Min.Y - Origin.Z) * VoxyUnits);
        const FIntVector ClipMax((Piece.Max.X - Origin.X) * VoxyUnits, (Run.Max - YBase) / WaterToVoxy,
            (Piece.Max.Y - Origin.Z) * VoxyUnits);
        FIntVector Cell((ClipMin.X / CellUnits) * CellUnits, (ClipMin.Y / CellUnits) * CellUnits,
            (ClipMin.Z / CellUnits) * CellUnits);
        const bool bPartial = Piece.Width() < Step && BucketAt(Piece.Min).PartialFiner && IsWholeCube(*Model);
        const auto EmitSpan = [&](const FIntVector& SpanMin, const FIntVector& SpanMax)
        {
            for (uint8 Index = 0; Index < 6; ++Index)
            {
                const EFace Face = EFace(Index);
                const uint8 SourceFace = ExternalLodVoxyFace(Face);
                if (!Model->FaceExists(SourceFace)) continue;
                const uint32 Data = Model->Faces[SourceFace];
                const int32 Axis = Index >> 1, U = Axis ? 0 : 1, V = Axis == 2 ? 1 : 2;
                const bool bPositive = (Index & 1u) == 0;
                const uint32 EncodedDepth = (Data >> 16) & 63u;
                const int32 Depth = (EncodedDepth == 63u ? 64u : EncodedDepth) * Step;
                FIntVector Min = SpanMin, Max = SpanMin;
                Min[Axis] = bPositive ? SpanMax[Axis] - Depth : SpanMin[Axis] + Depth;
                Max[Axis] = Min[Axis];
                const int32 Owner = FMath::Clamp(Min[Axis] - int32(bPositive), SpanMin[Axis], SpanMax[Axis] - 1);
                const bool bCut = Owner < ClipMin[Axis] || Owner >= ClipMax[Axis];
                if (bCut)
                {
                    // A sparse finer page may remove only part of a full cell.
                    // Close that cut against the actual neighbor. Never insert
                    // walls between two pieces owned by this same coarse cell.
                    if (!bPartial || Axis == 1) continue;
                    Min[Axis] = Max[Axis] = bPositive ? ClipMax[Axis] : ClipMin[Axis];
                }
                const int32 UnitU = (SpanMax[U] - SpanMin[U]) / 16, UnitV = (SpanMax[V] - SpanMin[V]) / 16;
                Min[U] = FMath::Max(ClipMin[U], SpanMin[U] + int32(Data & 15u) * UnitU);
                Max[U] = FMath::Min(ClipMax[U], SpanMin[U] + int32(((Data >> 4) & 15u) + 1u) * UnitU);
                Min[V] = FMath::Max(ClipMin[V], SpanMin[V] + int32((Data >> 8) & 15u) * UnitV);
                Max[V] = FMath::Min(ClipMax[V], SpanMin[V] + int32(((Data >> 12) & 15u) + 1u) * UnitV);
                if (Min[U] >= Max[U] || Min[V] >= Max[V]) continue;
                if (Axis == 1)
                {
                    const int32 NeighborY = YBase + (bPositive ? SpanMax.Y : SpanMin.Y) * WaterToVoxy - int32(!bPositive);
                    if (CapSamples)
                    {
                        const int32 Row = (bPositive ? SpanMax.Y : SpanMin.Y) / VoxyUnits - int32(!bPositive);
                        if ((CapSamples->FinerCoverage & LayerMask(Row, Row + 1))
                            && Origin.Y + Row >= Config.World.MinY && Origin.Y + Row < Config.World.MinY + Config.World.Height)
                        {
                            EmitFineCap(*CapSamples, *Model, Face, Run, Row, NeighborY, Min, Max);
                            continue;
                        }
                    }
                    AddVoxyFace(*Model, Face, Run, Own.At(NeighborY), Piece.Min, Min, Max, NeighborY + 1);
                }
                else
                {
                    const int32 Boundary = bCut ? Min[Axis] : (bPositive ? SpanMax[Axis] : SpanMin[Axis]);
                    const int32 Outside = Origin[Axis] + Boundary / VoxyUnits - int32(!bPositive);
                    EmitVoxySide(*Model, Face, Run, Piece.Min, Outside, Min, Max, bCut, CapSamples != nullptr);
                }
            }
        };
        // Internal faces disappear only when the source guarantees self-culling.
        if ((Model->IsFullyOpaque() && IsWholeCube(*Model))
            || (Model->CullsSame() && !Run.Appearance.IsWater() && CanRetile(*Model)))
        {
            FIntVector End = Cell + FIntVector(CellUnits);
            End.Y = FMath::DivideAndRoundUp(ClipMax.Y, CellUnits) * CellUnits;
            EmitSpan(Cell, End);
            return;
        }
        // All inset or partial shapes keep their original pitch and face ownership.
        for (; Cell.Y < ClipMax.Y; Cell.Y += CellUnits) EmitSpan(Cell, Cell + FIntVector(CellUnits));
    }

    const MinecraftAnvil::FBlockMaterial& Block(const FRun& Run, FIntPoint At)
    {
        const uint32 Id = Run.Appearance.Block;
        if (const auto* Visual = Blocks.Find(Id)) return *Visual;
        auto& Material = Blocks.Add(Id);
        const FString* Key = Dictionary.Blocks.Find(Id);
        if (Key)
        {
            const FTCHARToUTF8 Utf8(**Key);
            const FAnsiStringView Exact(Utf8.Get(), Utf8.Length());
            if (Config.Source == EExternalLodSource::DistantHorizons)
            {
                int32 PropertiesAt;
                const FAnsiStringView Name = Exact.FindChar('[', PropertiesAt) ? Exact.Left(PropertiesAt) : Exact;
                if (Name.StartsWith("minecraft:") && Name.EndsWith("_leaves")) DhLeafStates.Add(Id);
            }
            const int32 Index = MinecraftAnvil::FindCanonicalBlockVisualIndex(Exact);
            if (Materials && Materials->FindBlock(*Key, ChunkAt(At), Material, MinecraftAnvil::EMaterialDependencySource::ExternalLod))
            {
                if (Index != INDEX_NONE && Material.VisualIndex == MinecraftAnvil::FColumnVisualInfo::InvalidIndex)
                    Material.VisualIndex = uint16(Index);
                return Material;
            }
            if (Index != INDEX_NONE)
            {
                const auto Props = MinecraftAnvil::GetCanonicalBlockVisualProps(Index);
                Material.LinearRGBA = FLinearColor(float(Props.LinearAlbedoRGB8 & 255) / 255,
                    float((Props.LinearAlbedoRGB8 >> 8) & 255) / 255, float((Props.LinearAlbedoRGB8 >> 16) & 255) / 255);
                Material.Roughness = float(Props.Roughness) / 255;
                Material.Emissive = Props.bEmissive ? 1.0f : 0.0f;
                Material.bVegetation = Props.bVegetation;
                Material.VisualIndex = uint16(Index);
                return Material;
            }
            UnresolvedBlocks.Add(Id);
        }
        Material.LinearRGBA = FLinearColor(1.0f, 0.0f, 1.0f);
        return Material;
    }

    const MinecraftAnvil::FBiomeColors& Biome(uint32 Id, FIntPoint At)
    {
        if (const auto* Visual = Biomes.Find(Id)) return *Visual;
        auto& Colors = Biomes.Add(Id);
        const FString* Key = Dictionary.Biomes.Find(Id);
        if (Key && Materials && Materials->FindBiome(*Key, ChunkAt(At), Colors, nullptr,
            MinecraftAnvil::EMaterialDependencySource::ExternalLod)) return Colors;
        if (Id) UnresolvedBiomes.Add(Id);
        Colors = {FLinearColor::FromSRGBColor(FColor(145, 189, 89)), FLinearColor::FromSRGBColor(FColor(119, 171, 47)),
            FLinearColor::FromSRGBColor(FColor(63, 118, 228))};
        return Colors;
    }

    void AddFace(FIntVector Min, FIntVector Max, EFace Face, const FRun& Run, bool bWater, FIntPoint At, uint8 Light,
        uint64 WaterHeights = 0, uint32 WaterFlags = 0)
    {
        using MinecraftAnvil::ETint;
        FLinearColor Color;
        uint32 Visual = NoVisual;
        uint32 Roughness = 8;
        bool bVegetation = false, bEmissive = false;
        if (bWater) Color = Biome(Run.Appearance.Biome, At).Water;
        else
        {
            const auto& Material = Block(Run, At);
            FLinearColor Tint = Material.TextureTint;
            switch (Material.Tint)
            {
            case ETint::Grass: Tint = Biome(Run.Appearance.Biome, At).Grass; break;
            case ETint::Foliage: Tint = Biome(Run.Appearance.Biome, At).Foliage; break;
            case ETint::Water: Tint = Biome(Run.Appearance.Biome, At).Water; break;
            default: break; // Fixed spruce/birch/lily texture tints are resolved by the sender.
            }
            const bool bBiomeTint = Material.Tint == ETint::Grass || Material.Tint == ETint::Foliage || Material.Tint == ETint::Water;
            Color = bBiomeTint ? Material.LinearRGBA * Tint : Material.LinearRGBA;
            if (Material.VisualIndex < MinecraftAnvil::MaxCanonicalBlockVisuals)
            {
                Visual = Material.VisualIndex;
                if (bBiomeTint || Tint != FLinearColor::White) Color = Tint;
            }
            Roughness = FMath::RoundToInt(FMath::Clamp(Material.Roughness, 0.0f, 1.0f) * 255.0f);
            bVegetation = Material.bVegetation;
            bEmissive = Material.Emissive > 0.0f;
        }
        const FColor Linear = Color.ToFColor(false);
        const uint32 Rgb = uint32(Linear.R) | (uint32(Linear.G) << 8) | (uint32(Linear.B) << 16)
            | (WaterHeights ? ExternalLodQuadWaterHeights : 0u)
            | WaterFlags;
        const uint32 Info = uint32(Face) | (uint32(Light) << 3) | (Visual << 11) | (Roughness << 21)
            | (uint32(bVegetation) << 29) | (uint32(bEmissive) << 30) | (uint32(bWater) << 31);
        (bWater ? Water : Solid).Add({Min, Max, Rgb, Info, Face, WaterHeights});
    }

    void AddWaterSurface(FIntRect Bounds, int32 Base, EFace Face, const FRun& Run, FIntPoint At, uint8 Light,
        const FWaterHeights& Surface)
    {
        const auto& H = Surface.Corner;
        const int32 Min = FMath::Min(FMath::Min(H[0], H[1]), FMath::Min(H[2], H[3]));
        const int32 Max = FMath::Max(FMath::Max(H[0], H[1]), FMath::Max(H[2], H[3]));
        uint64 Packed = 0;
        const bool bRectangular = Face == EFace::PositiveY ? Min == Max : H[0] == H[1] && H[2] == H[3];
        if (!bRectangular)
        {
            const int32 LocalY = Base / WaterUnits - Page.Key.Origin.Y;
            check(LocalY >= 0 && LocalY < 4096 && Min >= 0 && Max <= WaterUnits);
            // Two Q12 corners and six bits of tile-relative block Y in each word.
            const uint32 Lo = uint32(H[0]) | (uint32(H[1]) << 13) | ((uint32(LocalY) & 63u) << 26);
            const uint32 Hi = uint32(H[2]) | (uint32(H[3]) << 13) | ((uint32(LocalY) >> 6) << 26);
            Packed = uint64(Lo) | (uint64(Hi) << 32);
            ++Result.SlopedWaterFaces;
        }
        AddFace({Bounds.Min.X, Base + Min, Bounds.Min.Y}, {Bounds.Max.X, Base + Max, Bounds.Max.Y}, Face, Run, true, At, Light, Packed);
    }

    TOptional<FSpanRange> Occlusion(const FRun& Opposite, const FRun& Own, bool bWater, FIntPoint At, EFace Face)
    {
        if (Opposite.Appearance.IsSolid())
        {
            if (Config.bVoxyModels)
            {
                const auto* Model = VoxyModel(&Opposite);
                if (Model && Model->FaceOccludes(ExternalLodVoxyFace(Face) ^ 1u)) return FSpanRange{Opposite.Min, Opposite.Max};
            }
            else
            {
                const auto& Material = Block(Opposite, At);
                // DH treats visible texels of full-cube leaves as opaque in its LOD
                // boxes. Minecraft's cutout otherwise leaves internal faces between states.
                const bool bDhOpaqueLeafBox = !bWater && !Opposite.Appearance.IsWater() && !Own.Appearance.IsWater()
                    && Opposite.Owner->Key.Detail == Own.Owner->Key.Detail
                    && Material.bVegetation && !Material.bIsFineDetail && DhLeafStates.Contains(Opposite.Appearance.Block);
                if (Material.bIsOpaque || bDhOpaqueLeafBox || (!bWater && Opposite.Appearance.Block == Own.Appearance.Block))
                    return FSpanRange{Opposite.Min, Opposite.Max};
            }
        }
        if (bWater && Opposite.Appearance.IsWater() && Opposite.WaterMax > Opposite.Min)
            return FSpanRange{Opposite.Min, Opposite.WaterMax};
        return {};
    }

    static uint8 ReceiverLight(const FRun& Own, const FResolvedColumn& Opposite, int32 Height)
    {
        uint8 Sky = Own.Appearance.Light & 15, BlockLight = Own.Appearance.Light >> 4;
        for (const FRun& Run : Opposite.Runs)
        {
            if (Run.Min > Height) break;
            if (Run.Max <= Height || Run.Appearance.IsSolid()) continue;
            Sky = FMath::Max<uint8>(Sky, Run.Appearance.Light & 15);
            BlockLight = FMath::Max<uint8>(BlockLight, Run.Appearance.Light >> 4);
            break;
        }
        return Sky | (BlockLight << 4);
    }

    static bool WaterReaches(const FRun* Neighbor, int32 End)
    {
        return Neighbor && Neighbor->Appearance.IsWater()
            && !Neighbor->Appearance.IsSolid() && Neighbor->WaterMax >= End;
    }

    uint32 SolidWaterFlags(const FRun* Neighbor, int32 End) const
    {
        if (!WaterReaches(Neighbor, End)) return 0;
        if (Page.Key.Detail == 0 && Neighbor->Owner->Key.Detail == 0) return ExternalLodQuadWaterReceiver;
        return Config.Source == EExternalLodSource::Voxy ? ExternalLodSolidWaterContact : 0u;
    }

    void EmitHorizontal(FIntRect Piece, const FResolvedColumn& Own, const FRun& Run, bool bWater)
    {
        const int32 Top = bWater ? Run.WaterMax : Run.Max;
        for (const bool bPositive : {true, false})
        {
            const int32 Plane = bPositive ? Top : Run.Min;
            const int32 Sample = Plane - (bPositive ? 0 : 1);
            const EFace Face = bPositive ? EFace::PositiveY : EFace::NegativeY;
            const bool bHidden = Own.Runs.ContainsByPredicate([&](const FRun& Opposite)
            {
                if (&Opposite == &Run || Opposite.Min > Sample || Opposite.Max <= Sample) return false;
                const auto Covered = Occlusion(Opposite, Run, bWater, Piece.Min, Face);
                return Covered && Covered->Min <= Sample && Sample < Covered->Max;
            });
            if (!bHidden)
            {
                const int32 LightSample = bPositive && bWater ? Run.Max : Sample;
                const uint8 Light = ReceiverLight(Run, Own, LightSample);
                if (bPositive && bWater)
                {
                    const int32 Base = Run.Max - WaterUnits;
                    if (const auto TopSurface = WaterTop(Piece.Min, Base))
                    {
                        AddWaterSurface(Piece, Base, EFace::PositiveY, Run, Piece.Min, Light, *TopSurface);
                        continue;
                    }
                }
                const uint32 WaterFlags = bWater ? 0u : SolidWaterFlags(Own.At(Sample), Sample + 1);
                AddFace(FIntVector(Piece.Min.X, Plane, Piece.Min.Y), FIntVector(Piece.Max.X, Plane, Piece.Max.Y),
                    Face, Run, bWater, Piece.Min, Light, 0, WaterFlags);
            }
        }
    }

    void EmitEdge(FIntRect Piece, const FResolvedColumn& Own, int32 Axis, bool bPositive, int32 From, int32 To)
    {
        const int32 Axis2 = Axis ? 1 : 0;
        const int32 Plane = bPositive ? Piece.Max[Axis2] : Piece.Min[Axis2];
        const int32 Outside = Plane - (bPositive ? 0 : 1);
        while (From < To)
        {
            const int32 Next = NextEdgeSample(Axis, Outside, From, To);
            const FIntPoint Sample = Axis ? FIntPoint(From, Outside) : FIntPoint(Outside, From);
            const FResolvedColumn& Opposite = Resolve(Sample);
            for (const FRun& Run : Own.Runs)
            {
                if (Run.Owner != &Page) continue;
                if (!Config.bVoxyModels && Run.Appearance.IsSolid()) EmitEdgeChannel(Piece, Run, Opposite, Axis, bPositive, From, Next, Plane, Sample, false);
                if (Run.Appearance.IsWater() && Run.WaterMax > Run.Min)
                    EmitEdgeChannel(Piece, Run, Opposite, Axis, bPositive, From, Next, Plane, Sample, true);
            }
            From = Next;
        }
    }

    void EmitEdgeChannel(FIntRect Piece, const FRun& Run, const FResolvedColumn& Opposite, int32 Axis, bool bPositive,
        int32 From, int32 To, int32 Plane, FIntPoint Sample, bool bWater)
    {
        TArray<FSpanRange, TInlineAllocator<24>> Covered;
        const int32 TopBase = Run.Max - WaterUnits;
        const auto Surface = bWater ? WaterTop(Piece.Min, TopBase) : TOptional<FWaterHeights>{};
        const int32 Top = bWater ? (Surface ? TopBase : Run.WaterMax) : Run.Max;
        const EFace Face = EFace(Axis * 2 + (bPositive ? 0 : 1));
        for (const FRun& Other : Opposite.Runs)
        {
            if (Other.Min >= Top) break;
            if (Other.Max <= Run.Min) continue;
            if (auto Range = Occlusion(Other, Run, bWater, Sample, Face))
            {
                if (Surface && Other.Appearance.IsWater() && Other.Max <= Top && Other.Max - WaterUnits >= Run.Min
                    && WaterTop(Sample, Other.Max - WaterUnits))
                {
                    // Our water occupies the next block up, giving the other surface a full-height shared edge.
                    Range->Max = Other.Max;
                }
                Covered.Add(*Range);
            }
        }
        const auto EmitRange = [&](int32 MinY, int32 MaxY, uint8 Light, uint32 WaterFlags = 0)
        {
            if (MinY >= MaxY) return;
            const FIntVector Min = Axis ? FIntVector(From, MinY, Plane) : FIntVector(Plane, MinY, From);
            const FIntVector Max = Axis ? FIntVector(To, MaxY, Plane) : FIntVector(Plane, MaxY, To);
            AddFace(Min, Max, Face, Run, bWater, Piece.Min, Light, 0, WaterFlags);
        };
        VisitUncovered(FSpanRange{Run.Min, Top}, Covered, [&](FSpanRange Open)
        {
            int32 At = Open.Min;
            for (const FRun& Other : Opposite.Runs)
            {
                if (Other.Min >= Open.Max) break;
                if (Other.Max <= At || Other.Appearance.IsSolid()) continue;
                int32 LitFrom = FMath::Max(Other.Min, At);
                const int32 LitTo = FMath::Min(Other.Max, Open.Max);
                const uint8 SourceLight = Run.Appearance.Light, NeighborLight = Other.Appearance.Light;
                const uint8 Light = FMath::Max(SourceLight & 15, NeighborLight & 15) | FMath::Max(SourceLight & 240, NeighborLight & 240);
                EmitRange(At, LitFrom, SourceLight);
                if (!bWater && Config.Source == EExternalLodSource::Voxy && Other.Appearance.IsWater())
                {
                    const int32 WetCeiling = Other.WaterMax & ~(WaterUnits - 1);
                    if (LitFrom < WetCeiling && WetCeiling < LitTo)
                    {
                        EmitRange(LitFrom, WetCeiling, Light, SolidWaterFlags(&Other, WetCeiling));
                        LitFrom = WetCeiling;
                    }
                }
                EmitRange(LitFrom, LitTo, Light, bWater ? 0u : SolidWaterFlags(&Other, LitTo));
                At = LitTo;
            }
            EmitRange(At, Open.Max, Run.Appearance.Light);
        });
        if (!Surface) return;

        int32 Occluded = 0;
        if (const FRun* Other = Opposite.At(TopBase))
        {
            if (const auto Range = Occlusion(*Other, Run, true, Sample, Face))
                Occluded = FMath::Clamp(Range->Max - TopBase, 0, WaterUnits);
            if (Occluded == WaterUnits || (Other->Appearance.IsWater() && WaterTop(Sample, TopBase))) return;
        }
        const int32 First = Axis ? (bPositive ? 2 : 0) : (bPositive ? 1 : 0);
        const int32 Last = First + (Axis ? 1 : 2);
        const int32 UpperStart = Surface->Corner[First], UpperEnd = Surface->Corner[Last];
        if (UpperStart <= Occluded && UpperEnd <= Occluded) return;
        const FIntRect Edge = Axis ? FIntRect(From, Plane, To, Plane) : FIntRect(Plane, From, Plane, To);
        AddWaterSurface(Edge, TopBase, Face, Run, Piece.Min, ReceiverLight(Run, Opposite, TopBase),
            {FMath::Min(Occluded, UpperStart), FMath::Min(Occluded, UpperEnd), UpperStart, UpperEnd});
    }

    static void Merge(TArray<FFaceRect>& Faces, bool bSecondAxis, bool bGroupNormals = false)
    {
        Faces.Sort([bSecondAxis, bGroupNormals](const FFaceRect& A, const FFaceRect& B)
        {
            // Face is already part of Material. Grouping by normal does not change merge eligibility.
            if (bGroupNormals && A.Face != B.Face) return A.Face < B.Face;
            if (A.Material != B.Material) return A.Material < B.Material;
            if (A.Color != B.Color) return A.Color < B.Color;
            const int32 N = uint8(A.Face) >> 1;
            const int32 Fixed = (N + (bSecondAxis ? 1 : 2)) % 3, Moving = (N + (bSecondAxis ? 2 : 1)) % 3;
            if (A.Min[N] != B.Min[N]) return A.Min[N] < B.Min[N];
            if (A.Min[Fixed] != B.Min[Fixed]) return A.Min[Fixed] < B.Min[Fixed];
            if (A.Max[Fixed] != B.Max[Fixed]) return A.Max[Fixed] < B.Max[Fixed];
            return A.Min[Moving] < B.Min[Moving];
        });
        int32 Out = 0;
        for (const FFaceRect& Face : Faces)
        {
            const int32 N = uint8(Face.Face) >> 1;
            const int32 Fixed = (N + (bSecondAxis ? 1 : 2)) % 3, Moving = (N + (bSecondAxis ? 2 : 1)) % 3;
            if (Out)
            {
                auto& Last = Faces[Out - 1];
                if (!Last.WaterHeights && !Face.WaterHeights && Last.Material == Face.Material && Last.Color == Face.Color && Last.Min[N] == Face.Min[N]
                    && Last.Min[Fixed] == Face.Min[Fixed] && Last.Max[Fixed] == Face.Max[Fixed] && Last.Max[Moving] == Face.Min[Moving])
                {
                    Last.Max[Moving] = Face.Max[Moving];
                    continue;
                }
            }
            Faces[Out++] = Face;
        }
        Faces.SetNum(Out, EAllowShrinking::No);
    }

    static void MergeVoxy(TArray<FVoxyFaceRect>& Faces, bool bSecondAxis)
    {
        const auto Axes = [bSecondAxis](int32 Normal)
        {
            return FIntPoint((Normal + (bSecondAxis ? 1 : 2)) % 3, (Normal + (bSecondAxis ? 2 : 1)) % 3);
        };
        Faces.Sort([&Axes](const FVoxyFaceRect& A, const FVoxyFaceRect& B)
        {
            // Preserve the exact material order, including the translucent pass.
            // Most comparisons end with the packed face, light, slot and detail.
            if (A.Info != B.Info) return A.Info < B.Info;
            if (A.Flags != B.Flags) return A.Flags < B.Flags;
            if (A.FaceData != B.FaceData) return A.FaceData < B.FaceData;
            if (A.Tint != B.Tint) return A.Tint < B.Tint;
            if (A.BedMaterial != B.BedMaterial) return A.BedMaterial < B.BedMaterial;
            const int32 N = A.Axis();
            const FIntPoint Directions = Axes(N);
            const int32 Fixed = Directions.X, Moving = Directions.Y;
            if (A.Min[N] != B.Min[N]) return A.Min[N] < B.Min[N];
            if (A.Min[Fixed] != B.Min[Fixed]) return A.Min[Fixed] < B.Min[Fixed];
            if (A.Max[Fixed] != B.Max[Fixed]) return A.Max[Fixed] < B.Max[Fixed];
            return A.Min[Moving] < B.Min[Moving];
        });
        int32 Out = 0;
        for (const FVoxyFaceRect& Face : Faces)
        {
            const int32 Normal = Face.Axis();
            const FIntPoint Directions = Axes(Normal);
            const int32 Fixed = Directions.X, Moving = Directions.Y;
            if (Out && (Face.FaceData & 65535u) == VoxyFullFace)
            {
                auto& Last = Faces[Out - 1];
                if (Last.MaterialKey() == Face.MaterialKey() && Last.Min[Normal] == Face.Min[Normal]
                    && Last.Min[Fixed] == Face.Min[Fixed] && Last.Max[Fixed] == Face.Max[Fixed] && Last.Max[Moving] == Face.Min[Moving])
                {
                    Last.Max[Moving] = Face.Max[Moving];
                    continue;
                }
            }
            Faces[Out++] = Face;
        }
        Faces.SetNum(Out, EAllowShrinking::No);
    }

    template <typename FaceType, typename Encode>
    void PackFaces(const TArray<FaceType>& Faces, EChannel Channel, int32 Format, Encode&& EncodeFace)
    {
        if (Faces.IsEmpty()) return;
        if (Channel == EChannel::Water) Result.WaterFaces += Faces.Num();
        else Result.SolidFaces += Faces.Num();
        const FIntVector Origin = Page.Key.Origin;
        constexpr int32 MaxPieceWords = 16'384 * ClipmapNativeWideQuadWords;
        const int32 Stride = ClipmapQuadWordsPerFace(Format);
        for (int32 At = 0; At < Faces.Num();)
        {
            if (Result.Pieces.IsEmpty() || Result.Pieces.Last().Quads.Num() + Stride > MaxPieceWords)
                Result.Pieces.AddDefaulted();
            auto& Packed = Result.Pieces.Last();
            const int32 First = Packed.Quads.Num();
            const int32 Count = FMath::Min(Faces.Num() - At, (MaxPieceWords - First) / Stride);
            Packed.Quads.Reserve(First + Count * Stride);
            FBox3f LocalBounds(ForceInit);
            for (const FaceType& Face : MakeArrayView(Faces.GetData() + At, Count)) EncodeFace(Face, Packed.Quads, LocalBounds);
            Packed.Bricks.Add({{Origin, Format}, LocalBounds, First, Count, Channel});
            const FVector Translation(Origin.Z, -double(Origin.X), Origin.Y);
            Result.WorldBounds += FBox((Translation + FVector(LocalBounds.Min)) * 100, (Translation + FVector(LocalBounds.Max)) * 100);
            At += Count;
        }
    }

    void Pack(const TArray<FFaceRect>& Faces, EChannel Channel, int32 Format, const FIntVector& QOrigin)
    {
        PackFaces(Faces, Channel, Format, [this, &QOrigin, Format](const FFaceRect& Face, auto& Quads, FBox3f& Bounds)
        {
            const FIntVector Min = Face.Min - QOrigin, Max = Face.Max - QOrigin;
            if (bCollectSurface && Face.Face == EFace::PositiveY) SurfaceTile.AddTop<1>(Min, Max);
            if (Format == ClipmapNativeDhSolidBrick)
            {
                Quads.Add(PackExternalLodDhSolidBounds(Min, Max));
            }
            else
            {
                Quads.Add({uint32(Min.X), uint32(Min.Z)});
                Quads.Add({uint32(Max.X), uint32(Max.Z)});
                if (Face.WaterHeights) Quads.Add({uint32(Face.WaterHeights), uint32(Face.WaterHeights >> 32)});
                else Quads.Add({uint32(Min.Y), uint32(Max.Y)});
            }
            Quads.Add({Face.Color, Face.Material});
            Bounds += FVector3f(Min.Z, -Min.X, float(Min.Y) / WaterUnits);
            Bounds += FVector3f(Max.Z, -Max.X, float(Max.Y) / WaterUnits);
        });
    }

    void PackVoxy(const TArray<FVoxyFaceRect>& Faces, EChannel Channel)
    {
        const int32 CellUnits = Page.Step() * VoxyUnits;
        PackFaces(Faces, Channel, ClipmapNativeWideBrick, [this, CellUnits](const FVoxyFaceRect& Face, auto& Quads, FBox3f& Bounds)
        {
            const FIntVector Min = Face.Min, Max = Face.Max;
            if (bCollectSurface && (Face.Info & 7u) == uint32(EFace::PositiveY)) SurfaceTile.AddTop<VoxyUnits>(Min, Max);
            check(Min.GetMin() >= 0 && Max.GetMax() <= MAX_uint16);
            const auto Pair = [](int32 A, int32 B) { return uint32(A) | (uint32(B) << 16u); };
            const bool bOverride = (Face.FaceData & (1u << 23)) && (Max - Min).GetMax() > CellUnits;
            Quads.Add({Pair(Min.X, Min.Z), Pair(Max.X, Max.Z)});
            Quads.Add({Pair(Min.Y, Max.Y), Face.Tint});
            Quads.Add({Face.FaceData, Face.BedMaterial});
            Quads.Add({Face.Flags | (bOverride ? ExternalLodQuadVoxyMergedCutout : 0u), Face.Info});
            Bounds += FVector3f(Min.Z, -Min.X, Min.Y) / VoxyUnits;
            Bounds += FVector3f(Max.Z, -Max.X, Max.Y) / VoxyUnits;
        });
    }

    const FExternalLodConfig& Config;
    const FExternalLodPage& Page;
    TConstArrayView<const FExternalLodPage*> Neighbors;
    const FExternalLodDictionary& Dictionary;
    MinecraftAnvil::FDynamicMaterialRegistry* Materials;
    FExternalLodMesh Result;
    FClipmapVoxySurfaceTile SurfaceTile;
    bool bCollectSurface;
    TArray<FVoxyColumnBucket> VoxyBuckets;
    int32 BucketStride = 0;
    TChunkedArray<FResolvedColumn> Resolved;
    TMap<FIntVector, TOptional<FWaterHeights>> WaterTops;
    TMap<FIntPoint, int32> ResolvedIndices;
    TMap<uint32, MinecraftAnvil::FBlockMaterial> Blocks;
    TSet<uint32> DhLeafStates;
    TMap<uint32, MinecraftAnvil::FBiomeColors> Biomes;
    TMap<uint32, uint32> VoxyWetBedMaterials;
    TMap<uint32, bool> VoxyLeaves;
    TSet<uint32> UnresolvedBlocks, UnresolvedBiomes;
    TSet<uint32> UnresolvedVoxyModels;
    TArray<FFaceRect> Solid, Water;
    TArray<FVoxyFaceRect> VoxyFaces[2];
};
}

FExternalLodMesh BuildExternalLodPage(const FExternalLodConfig& Config, const FExternalLodPage& Page,
    TConstArrayView<const FExternalLodPage*> Neighbors, const FExternalLodDictionary& Dictionary,
    MinecraftAnvil::FDynamicMaterialRegistry* Materials, int64 MaxPackedBytes)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_MeshNativeLodPage);
    auto Mesh = FNativePageMesher(Config, Page, Neighbors, Dictionary, Materials).Build(MaxPackedBytes);
    if (!Mesh.PackedBudgetExceededBytes && Config.World.Dimension == TEXT("minecraft:overworld"))
    {
        for (const auto& Piece : Mesh.Pieces)
            FClipmapSunTile::AppendNative(Mesh.SunTile, Piece, Page.Width * Page.Step());
    }
    return Mesh;
}
}
