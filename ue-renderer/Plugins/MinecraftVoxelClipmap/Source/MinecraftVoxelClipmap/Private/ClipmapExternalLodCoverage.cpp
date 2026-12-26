#include "ClipmapExternalLodCoverage.h"
#include "Algo/AnyOf.h"
#include "MinecraftVoxelClipmap.h"

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 MaxNativeDetail = 8;
constexpr int32 MaxCoordinate = 64 * 1024 * 1024;
constexpr int32 MaxNodes = 1 << 20;
constexpr int32 RootAlignment = 32 << MaxNativeDetail;

enum class ESpanSource : uint8 { NativeCoarse, NativeAtDetail, Near };

struct FSpan
{
    int32 Min, Max;
    ESpanSource Source;
    bool operator==(const FSpan&) const = default;
};

struct FPageKey
{
    FIntVector Origin;
    uint8 Detail;
    bool operator==(const FPageKey&) const = default;
    friend uint32 GetTypeHash(const FPageKey& Key) { return HashCombine(GetTypeHash(Key.Origin), Key.Detail); }
};

struct FNode
{
    int32 Children[4] = {INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE};
    TArray<FSpan, TInlineAllocator<1>> Spans;
};

struct FColumnIntervals
{
    TArray<FIntPoint, TInlineAllocator<4>> Intervals;

    void Add(FIntPoint New)
    {
        int32 First = 0;
        while (First < Intervals.Num() && Intervals[First].Y < New.X) ++First;
        int32 Last = First;
        while (Last < Intervals.Num() && Intervals[Last].X <= New.Y)
        {
            New.X = FMath::Min(New.X, Intervals[Last].X);
            New.Y = FMath::Max(New.Y, Intervals[Last].Y);
            ++Last;
        }
        if (First == Last) Intervals.Insert(New, First);
        else
        {
            Intervals[First] = New;
            Intervals.RemoveAt(First + 1, Last - First - 1, EAllowShrinking::No);
        }
    }

    int32 Length() const
    {
        int32 Blocks = 0;
        for (const auto& Range : Intervals) Blocks += Range.Y - Range.X;
        return Blocks;
    }

    int32 FirstGap(FIntPoint Extent) const
    {
        int32 Next = Extent.X;
        for (const auto& Range : Intervals)
        {
            if (Range.X > Next) break;
            Next = FMath::Max(Next, Range.Y);
            if (Next >= Extent.Y) break;
        }
        return Next;
    }
};

struct FCoverageIntervals
{
    FColumnIntervals Native, Known, AtDetail;

    void Add(const FSpan& Span)
    {
        const FIntPoint Range(Span.Min, Span.Max);
        if (Span.Source != ESpanSource::Near) Native.Add(Range);
        Known.Add(Range);
        if (Span.Source != ESpanSource::NativeCoarse) AtDetail.Add(Range);
    }
};

bool IsValidQuery(const FExternalLodCoverageQuery& Query)
{
    return Query.InnerRadius >= 0 && Query.OuterRadius > Query.InnerRadius
        && Query.OuterRadius <= MaxRadiusChunks * ChunkEdge && Query.MaxDetail <= MaxNativeDetail
        && Query.Height > 0 && Query.Height <= 65535
        && int64(Query.MinY) > -MaxCoordinate && int64(Query.MinY) + Query.Height < MaxCoordinate
        && FMath::Abs(int64(Query.CenterBlock.X)) < MaxCoordinate
        && FMath::Abs(int64(Query.CenterBlock.Y)) < MaxCoordinate
        && Query.Footprint <= EExternalLodCoverageFootprint::Square;
}

bool IsValidPage(const FExternalLodCoveragePage& Page)
{
    if (Page.Detail > MaxNativeDetail || Page.EdgeInSamples == 0 || Page.EdgeInSamples > 32
        || !FMath::IsPowerOfTwo(Page.EdgeInSamples) || Page.Height <= 0 || Page.Height > 65535
        || FMath::Abs(int64(Page.Origin.X)) >= MaxCoordinate || FMath::Abs(int64(Page.Origin.Z)) >= MaxCoordinate
        || FMath::Abs(int64(Page.Origin.Y)) >= MaxCoordinate) return false;
    const int32 Edge = Page.EdgeInSamples << Page.Detail;
    if (Page.Origin.X % Edge || Page.Origin.Z % Edge) return false;
    const int32 Samples = FMath::Square(int32(Page.EdgeInSamples));
    return Page.KnownColumns.IsEmpty() || Page.KnownColumns.Num() == (Samples + 63) / 64;
}

uint64 KnownWord(const FExternalLodCoveragePage& Page, int32 Index, int32 Samples)
{
    const int32 Count = FMath::Min(64, Samples - Index * 64);
    const uint64 Valid = MAX_uint64 >> (64 - Count);
    return Page.KnownColumns.IsEmpty() ? Valid : Page.KnownColumns[Index] & Valid;
}

bool SamePage(const FExternalLodCoveragePage& A, const FExternalLodCoveragePage& B)
{
    if (A.Height != B.Height || A.EdgeInSamples != B.EdgeInSamples) return false;
    const int32 Samples = FMath::Square(int32(A.EdgeInSamples));
    for (int32 Word = 0; Word < (Samples + 63) / 64; ++Word)
    {
        if (KnownWord(A, Word, Samples) != KnownWord(B, Word, Samples)) return false;
    }
    return true;
}

FIntRect Square(FIntPoint Center, int32 Radius)
{
    return {Center - FIntPoint(Radius), Center + FIntPoint(Radius + 1)};
}

FIntPoint ChildOrigin(FIntPoint Origin, int32 Half, int32 Child)
{
    return Origin + FIntPoint((Child & 1) ? Half : 0, (Child & 2) ? Half : 0);
}

// A query-relative root is aligned to the largest native page. Small cells on
// either side of world zero can be inserted without splitting their sample footprints.
FIntPoint AlignedRoot(FIntPoint Min)
{
    constexpr int32 Mask = ~(RootAlignment - 1);
    return {Min.X & Mask, Min.Y & Mask};
}

class FCoverageMeasure
{
public:
    explicit FCoverageMeasure(const FExternalLodCoverageQuery& InQuery)
        : Query(InQuery), QueryBounds(Square(Query.CenterBlock, Query.OuterRadius)), Root(AlignedRoot(QueryBounds.Min)),
          RootSize(FMath::Max(RootAlignment, int32(FMath::RoundUpToPowerOfTwo(
              uint32(FMath::Max(QueryBounds.Max.X - Root.X, QueryBounds.Max.Y - Root.Y)))))),
          Top(Query.MinY + Query.Height)
    {
        Nodes.AddDefaulted();
    }

    FExternalLodCoverageResult Run(TConstArrayView<FExternalLodCoveragePage> Pages, const TMap<FIntPoint, uint32>& NearSections)
    {
        TMap<FPageKey, int32> Observed;
        for (int32 Index = 0; Index < Pages.Num(); ++Index)
        {
            const auto& Page = Pages[Index];
            if (!IsValidPage(Page)) return Failure(EExternalLodCoverageError::InvalidPage);
            const FPageKey Key{Page.Origin, Page.Detail};
            if (const int32* Earlier = Observed.Find(Key))
            {
                if (!SamePage(Pages[*Earlier], Page)) return Failure(EExternalLodCoverageError::ConflictingPage);
                continue;
            }
            Observed.Add(Key, Index);
            if (!AddPage(Page)) return Failure(EExternalLodCoverageError::CapacityExceeded);
        }
        for (const auto& Pair : NearSections)
        {
            if (!AddNearColumn(Pair.Key, Pair.Value)) return Failure(EExternalLodCoverageError::CapacityExceeded);
        }
        Visit(0, Root, RootSize, {});
        Result.RequiredVolume = Result.RequiredColumns * Query.Height;
        return MoveTemp(Result);
    }

private:
    static FExternalLodCoverageResult Failure(EExternalLodCoverageError Error)
    {
        FExternalLodCoverageResult Failed;
        Failed.Error = Error;
        return Failed;
    }

    bool AddSquare(FIntPoint Origin, int32 Size, FSpan Span)
    {
        const FIntRect Bounds(Origin, Origin + FIntPoint(Size));
        if (!Bounds.Intersect(QueryBounds) || Span.Min >= Span.Max) return true;
        int32 Node = 0;
        FIntPoint Base = Root;
        for (int32 Half = RootSize / 2; Half >= Size; Half /= 2)
        {
            const int32 Child = int32(Origin.X - Base.X >= Half) | (int32(Origin.Y - Base.Y >= Half) << 1);
            int32 Next = Nodes[Node].Children[Child];
            if (Next == INDEX_NONE)
            {
                if (Nodes.Num() == MaxNodes) return false;
                Next = Nodes.AddDefaulted();
                Nodes[Node].Children[Child] = Next;
            }
            Node = Next;
            Base = ChildOrigin(Base, Half, Child);
        }
        Nodes[Node].Spans.AddUnique(Span);
        return true;
    }

    bool AddPage(const FExternalLodCoveragePage& Page)
    {
        const int32 Step = 1 << Page.Detail;
        const FIntPoint Origin(Page.Origin.X, Page.Origin.Z);
        const FSpan Span{FMath::Max(Page.Origin.Y, Query.MinY), FMath::Min(Page.Origin.Y + Page.Height, Top),
            Page.Detail <= Query.MaxDetail ? ESpanSource::NativeAtDetail : ESpanSource::NativeCoarse};
        const int32 Edge = Page.EdgeInSamples;
        if (Span.Min >= Span.Max || !FIntRect(Origin, Origin + FIntPoint(Edge * Step)).Intersect(QueryBounds)) return true;
        if (Page.KnownColumns.IsEmpty()) return AddSquare(Origin, Edge * Step, Span);

        const int32 Samples = Edge * Edge;
        bool bAllKnown = true;
        for (int32 I = 0; I < Page.KnownColumns.Num(); ++I)
        {
            const int32 Count = FMath::Min(64, Samples - I * 64);
            bAllKnown &= KnownWord(Page, I, Samples) == (MAX_uint64 >> (64 - Count));
        }
        if (bAllKnown) return AddSquare(Origin, Edge * Step, Span);
        for (int32 I = 0; I < Page.KnownColumns.Num(); ++I)
        {
            for (uint64 Set = KnownWord(Page, I, Samples); Set; Set &= Set - 1)
            {
                const int32 Cell = I * 64 + FMath::CountTrailingZeros64(Set);
                if (!AddSquare(Origin + FIntPoint(Cell % Edge, Cell / Edge) * Step, Step, Span)) return false;
            }
        }
        return true;
    }

    bool AddNearColumn(FIntPoint Chunk, uint32 Mask)
    {
        if (!Mask || FMath::Abs(int64(Chunk.X)) >= MaxCoordinate / ChunkEdge
            || FMath::Abs(int64(Chunk.Y)) >= MaxCoordinate / ChunkEdge) return true;
        const FIntPoint Origin = Chunk * ChunkEdge;
        if (!FIntRect(Origin, Origin + FIntPoint(ChunkEdge)).Intersect(QueryBounds)) return true;
        while (Mask)
        {
            const int32 Min = FMath::CountTrailingZeros(Mask);
            int32 Max = Min;
            do
            {
                Mask &= Mask - 1;
                ++Max;
            } while (Max < 32 && (Mask & (1u << Max)));
            if (!AddSquare(Origin, ChunkEdge, {Query.MinY + 16 * Min, FMath::Min(Query.MinY + 16 * Max, Top), ESpanSource::Near}))
                return false;
        }
        return true;
    }

    // Row intervals are half open, while the outer radius includes the integer
    // boundary. For a circle only its rim requires a row walk.
    FIntPoint Row(FIntRect Bounds, int32 Z, int32 Radius) const
    {
        int32 Reach = Radius;
        if (Query.Footprint == EExternalLodCoverageFootprint::Circle)
        {
            const int64 SquareReach = FMath::Square(int64(Radius)) - FMath::Square(int64(Z) - Query.CenterBlock.Y);
            if (SquareReach < 0) return {};
            Reach = FMath::FloorToInt32(FMath::Sqrt(double(SquareReach)));
        }
        else if (FMath::Abs(Z - Query.CenterBlock.Y) > Radius) return {};
        return {FMath::Max(Bounds.Min.X, Query.CenterBlock.X - Reach),
            FMath::Min(Bounds.Max.X, Query.CenterBlock.X + Reach + 1)};
    }

    int64 Area(FIntRect Rect) const
    {
        if (Query.Footprint == EExternalLodCoverageFootprint::Square)
        {
            FIntRect Inner = Square(Query.CenterBlock, Query.InnerRadius);
            Inner.Clip(Rect);
            return int64(Rect.Width()) * Rect.Height() - (Query.InnerRadius > 0 ? int64(Inner.Area()) : 0);
        }

        const FIntPoint Last = Rect.Max - FIntPoint(1);
        const FIntPoint Near(FMath::Clamp(Query.CenterBlock.X, Rect.Min.X, Last.X),
            FMath::Clamp(Query.CenterBlock.Y, Rect.Min.Y, Last.Y));
        const int64 Nearest = FMath::Square(int64(Near.X) - Query.CenterBlock.X) + FMath::Square(int64(Near.Y) - Query.CenterBlock.Y);
        const FIntPoint Min = Rect.Min - Query.CenterBlock, Max = Last - Query.CenterBlock;
        const int64 Farthest = FMath::Max(FMath::Square(int64(Min.X)), FMath::Square(int64(Max.X)))
            + FMath::Max(FMath::Square(int64(Min.Y)), FMath::Square(int64(Max.Y)));
        const int64 Outer = FMath::Square(int64(Query.OuterRadius));
        const int64 Inner = Query.InnerRadius > 0 ? FMath::Square(int64(Query.InnerRadius)) : -1;
        if (Nearest > Outer || Farthest <= Inner) return 0;
        if (Farthest <= Outer && Nearest > Inner) return int64(Rect.Width()) * Rect.Height();

        int64 Total = 0;
        for (int32 Z = Rect.Min.Y; Z < Rect.Max.Y; ++Z)
        {
            const FIntPoint Out = Row(Rect, Z, Query.OuterRadius);
            const FIntPoint In = Query.InnerRadius > 0 ? Row(Rect, Z, Query.InnerRadius) : FIntPoint::ZeroValue;
            Total += FMath::Max(0, Out.Y - Out.X) - FMath::Max(0, In.Y - In.X);
        }
        return Total;
    }

    FIntPoint FirstBlock(FIntRect Rect) const
    {
        for (int32 Z = Rect.Min.Y; Z < Rect.Max.Y; ++Z)
        {
            const FIntPoint Outside = Row(Rect, Z, Query.OuterRadius);
            if (Outside.X >= Outside.Y) continue;
            const FIntPoint Inside = Query.InnerRadius > 0 ? Row(Rect, Z, Query.InnerRadius) : FIntPoint::ZeroValue;
            const int32 X = Inside.X <= Outside.X && Inside.Y > Outside.X ? Inside.Y : Outside.X;
            if (X < Outside.Y) return {X, Z};
        }
        checkNoEntry(); // Only called for a rectangle with positive area.
        return FIntPoint::ZeroValue;
    }

    void Visit(int32 Index, FIntPoint Origin, int32 Size, const FCoverageIntervals& Inherited)
    {
        FIntRect Rect(Origin, Origin + FIntPoint(Size));
        Rect.Clip(QueryBounds);
        if (Rect.Width() == 0 || Rect.Height() == 0) return;
        FCoverageIntervals Covered = Inherited;
        const FNode* Node = Index == INDEX_NONE ? nullptr : &Nodes[Index];
        if (Node)
        {
            for (const FSpan& Span : Node->Spans) Covered.Add(Span);
            if (Algo::AnyOf(Node->Children, [](int32 Child) { return Child != INDEX_NONE; }))
            {
                for (int32 Child = 0; Child < 4; ++Child)
                    Visit(Node->Children[Child], ChildOrigin(Origin, Size / 2, Child), Size / 2, Covered);
                return;
            }
        }

        const int64 Columns = Area(Rect);
        if (Columns == 0) return;
        const int32 Native = Covered.Native.Length(), Known = Covered.Known.Length(), Detailed = Covered.AtDetail.Length();
        Result.RequiredColumns += Columns;
        Result.NativeVolume += Columns * Native;
        Result.KnownVolume += Columns * Known;
        Result.KnownVolumeAtDetail += Columns * Detailed;
        if (Native == Query.Height) Result.NativeFullHeightColumns += Columns;
        if (Known == Query.Height) Result.FullHeightColumns += Columns;
        if (Detailed == Query.Height) Result.FullHeightColumnsAtDetail += Columns;
        if (!Result.FirstMissing && Known < Query.Height)
        {
            const FIntPoint Block = FirstBlock(Rect);
            Result.FirstMissing = FIntVector(Block.X, Covered.Known.FirstGap({Query.MinY, Top}), Block.Y);
        }
        if (!Result.FirstTooCoarse && Known > Detailed)
        {
            for (const FIntPoint& Extent : Covered.Known.Intervals)
            {
                const int32 Gap = Covered.AtDetail.FirstGap(Extent);
                if (Gap >= Extent.Y) continue;
                const FIntPoint Block = FirstBlock(Rect);
                Result.FirstTooCoarse = FIntVector(Block.X, Gap, Block.Y);
                break;
            }
        }
    }

    const FExternalLodCoverageQuery& Query;
    FIntRect QueryBounds;
    FIntPoint Root;
    int32 RootSize, Top;
    TArray<FNode> Nodes;
    FExternalLodCoverageResult Result;
};
}

FExternalLodCoverageResult MeasureExternalLodCoverage(const FExternalLodCoverageQuery& Query,
    TConstArrayView<FExternalLodCoveragePage> Pages, const TMap<FIntPoint, uint32>& NearSections)
{
    if (!IsValidQuery(Query))
    {
        FExternalLodCoverageResult Invalid;
        Invalid.Error = EExternalLodCoverageError::InvalidQuery;
        return Invalid;
    }
    return FCoverageMeasure(Query).Run(Pages, NearSections);
}
}
