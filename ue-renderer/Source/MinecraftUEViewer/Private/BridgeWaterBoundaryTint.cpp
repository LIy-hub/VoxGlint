#include "BridgeWaterBoundaryTint.h"

#include "Async/Async.h"
#include "Engine/Texture2D.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RHI.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
constexpr int32 AtlasWidth = 256;
constexpr int32 MaxProbes = 16;
constexpr float CentimetersPerBlock = 100.0f;
const FIntPoint SideOffsets[] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};

uint32 EdgeHash(FIntPoint Corner, int32 Y, int32 Side)
{
    uint32 Hash = uint32(Corner.X) * 73856093u ^ uint32(Corner.Y) * 19349663u
        ^ uint32(Y) * 83492791u ^ uint32(Side) * 2654435761u;
    return Hash ^ (Hash >> 16);
}
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterBoundaryTintTest, "MinecraftUEViewer.Water.BoundaryTint",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterBoundaryTintTest::RunTest(const FString&)
{
    const FIntVector Section(12, 4, -3);
    const FVector3f Positions[] = {{200, -1600, 87.5f}, {200, -1500, 87.5f},
        {100, -1600, 87.5f}, {100, -1500, 87.5f}};
    const FColor Colors[] = {FColor::Blue, FColor::White, FColor::Red, FColor::Green};
    FBox3f Quad(ForceInit);
    for (const auto& Position : Positions) Quad += Position;
    TArray<FBridgeWaterTintEdge> Edges;
    FBridgeWaterBoundaryTint::Append(Edges, Section, Quad, Positions, Colors);
    if (!TestEqual(TEXT("Only the real positive-X edge is copied"), Edges.Num(), 1)) return false;
    TestEqual(TEXT("World edge starts at its minimum Z"), Edges[0].Corner, FIntPoint(208, -47));
    TestEqual(TEXT("Colors are in increasing Z order"), Edges[0].First, FColor::Red);
    TestEqual(TEXT("The other corner preserves its own tint"), Edges[0].Last, FColor::Blue);
    TestEqual(TEXT("The natural layer is retained"), Edges[0].BaseY, 64);
    TestEqual(TEXT("Surface height remains exactly 14/16"), Edges[0].Top, FVector2f(0.875f, 0.875f));

    const FIntPoint Chunk(Section.X, Section.Z);
    constexpr int32 MinY = -64;
    constexpr uint32 Mask = 1u << 8;
    TMap<FIntVector, FBridgeWaterBoundaryTint::FEdges> AllEdges;
    AllEdges.Add(Section, MakeShared<const TArray<FBridgeWaterTintEdge>, ESPMode::ThreadSafe>(MoveTemp(Edges)));
    TMap<FIntPoint, uint32> NearMasks;
    NearMasks.Add(Chunk, Mask);
    NearMasks.Add(Chunk + FIntPoint(1, 0), Mask >> 1);
    const FIntPoint Origin(192, -48);
    const auto Atlas = FBridgeWaterBoundaryTint::Build(AllEdges, NearMasks, Origin, MinY, 1);
    if (!TestTrue(TEXT("Near geometry on another layer leaves the water seam exposed"), Atlas.Info.A >= 127.0f)) return false;
    const uint32 At = (EdgeHash(FIntPoint(16, 1), 128, 1) & uint32(Atlas.Info.A)) * 2u;
    TestEqual(TEXT("GPU lookup keys match camera-relative XZ and layer"), Atlas.Pixels[At], FLinearColor(16, 1, 128, 2));
    TestEqual(TEXT("GPU lookup stores both exact linear RGB corners and heights"), Atlas.Pixels[At + 1],
        FLinearColor(255, 16711680, 0.875f, 0.875f));

    NearMasks[Chunk + FIntPoint(1, 0)] = Mask;
    const auto Hidden = FBridgeWaterBoundaryTint::Build(AllEdges, NearMasks, Origin, MinY, 1);
    TestTrue(TEXT("A near-near boundary is excluded"), Hidden.Pixels.IsEmpty());
    NearMasks.Remove(Chunk);
    const auto Unready = FBridgeWaterBoundaryTint::Build(AllEdges, NearMasks, Origin, MinY, 1);
    TestTrue(TEXT("Uncommitted near quads never provide seam tint"), Unready.Pixels.IsEmpty());
    return true;
}
#endif

CSV_DEFINE_CATEGORY(BridgeWaterBoundary, true);

namespace
{
float EncodeColor(FColor Color)
{
    return float(uint32(Color.R) | (uint32(Color.G) << 8) | (uint32(Color.B) << 16));
}
}

void FBridgeWaterBoundaryTint::Append(TArray<FBridgeWaterTintEdge>& Edges, const FIntVector& Section,
    const FBox3f& QuadBounds, const FVector3f* Vertices, const FColor* Colors)
{
    constexpr float EdgeToleranceCm = 1.0f;
    constexpr float ChunkCm = 16.0f * CentimetersPerBlock;
    const bool TouchesSide[] = {QuadBounds.Max.Y >= -EdgeToleranceCm, QuadBounds.Min.Y <= -ChunkCm + EdgeToleranceCm,
        QuadBounds.Min.X <= EdgeToleranceCm, QuadBounds.Max.X >= ChunkCm - EdgeToleranceCm};
    for (int32 Side = 0; Side < UE_ARRAY_COUNT(SideOffsets); ++Side)
    {
        if (!TouchesSide[Side]) continue;
        const bool bX = Side < 2;
        const int32 Plane = (Side & 1) * 16;
        int32 Ends[2] = {INDEX_NONE, INDEX_NONE};
        float Along[2] = {};
        int32 Count = 0;
        for (int32 Corner = 0; Corner < 4; ++Corner)
        {
            const FVector3f& Vertex = Vertices[Corner];
            const float Fixed = bX ? -Vertex.Y : Vertex.X;
            if (FMath::Abs(Fixed - Plane * CentimetersPerBlock) > EdgeToleranceCm) continue;
            if (Count == 2) break;
            Along[Count] = (bX ? Vertex.X : -Vertex.Y) / CentimetersPerBlock;
            Ends[Count++] = Corner;
        }
        if (Count != 2) continue;
        if (Along[0] > Along[1])
        {
            Swap(Along[0], Along[1]);
            Swap(Ends[0], Ends[1]);
        }
        const int32 Start = FMath::RoundToInt(Along[0]);
        if (!FMath::IsNearlyEqual(Along[0], float(Start), 0.01f)
            || !FMath::IsNearlyEqual(Along[1], float(Start + 1), 0.01f)) continue;
        const FVector2f Top = FVector2f(Vertices[Ends[0]].Z, Vertices[Ends[1]].Z) / CentimetersPerBlock;
        const int32 Base = FMath::FloorToInt32(FMath::Min(Top.X, Top.Y));
        const FIntPoint Corner = FIntPoint(Section.X, Section.Z) * 16
            + (bX ? FIntPoint(Plane, Start) : FIntPoint(Start, Plane));
        Edges.Add({Corner, Section.Y * 16 + Base, Side, Top - FVector2f(float(Base)), Colors[Ends[0]], Colors[Ends[1]]});
    }
}

void FBridgeWaterBoundaryTint::CommitSection(const FIntVector& Section, TArray<FBridgeWaterTintEdge>&& Edges)
{
    if (Edges.IsEmpty())
    {
        RemoveSection(Section);
        return;
    }
    const FEdges* Previous = Sections.Find(Section);
    if (Previous && **Previous == Edges) return;
    Sections.Add(Section, MakeShared<const TArray<FBridgeWaterTintEdge>, ESPMode::ThreadSafe>(MoveTemp(Edges)));
    ++Revision;
}

void FBridgeWaterBoundaryTint::RemoveSection(const FIntVector& Section)
{
    Revision += Sections.Remove(Section) > 0;
}

void FBridgeWaterBoundaryTint::Reset()
{
    Sections.Reset();
    Texture.Reset();
    Info = Bounds = FLinearColor(0, 0, 0, 0);
    ActiveEdges = 0;
    BuildTicket.Invalidate();
    ++Revision;
    NextBuild = 0.0;
}

FBridgeWaterBoundaryTint::FAtlas FBridgeWaterBoundaryTint::Build(TMap<FIntVector, FEdges> AllEdges,
    TMap<FIntPoint, uint32> NearMasks, FIntPoint Origin, int32 MinY, uint64 BuildReceipt)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_BuildWaterTintBoundary);
    FAtlas Atlas;
    Atlas.BuildReceipt = BuildReceipt;
    TArray<const FBridgeWaterTintEdge*> Visible;
    FIntPoint Min(MAX_int32), Max(MIN_int32);
    for (const auto& Section : AllEdges)
    {
        const int32 Y = Section.Key.Y - MinY / 16;
        if (Y < 0 || Y >= 32) continue;
        const FIntPoint Chunk(Section.Key.X, Section.Key.Z);
        const uint32 Bit = 1u << Y;
        if (!(NearMasks.FindRef(Chunk) & Bit)) continue;
        for (const FBridgeWaterTintEdge& Edge : *Section.Value)
        {
            if (NearMasks.FindRef(Chunk + SideOffsets[Edge.Side]) & Bit) continue;
            Visible.Add(&Edge);
            Min.X = FMath::Min(Min.X, Edge.Corner.X);
            Min.Y = FMath::Min(Min.Y, Edge.Corner.Y);
            Max.X = FMath::Max(Max.X, Edge.Corner.X + 1);
            Max.Y = FMath::Max(Max.Y, Edge.Corner.Y + 1);
        }
    }
    if (Visible.IsEmpty()) return Atlas;
    // Power-of-two open addressing. The fragment shader uses the same probe limit.
    const uint32 MaxSlots = 1u << 20;
    for (uint32 Slots = FMath::RoundUpToPowerOfTwo(FMath::Max(128, Visible.Num() * 3)); Slots <= MaxSlots; Slots <<= 1)
    {
        Atlas.Pixels.Init(FLinearColor(0, 0, 0, 0), Slots * 2);
        bool bFits = true;
        for (const auto* Edge : Visible)
        {
            const FIntPoint Corner = Edge->Corner - Origin;
            const int32 Y = Edge->BaseY - MinY;
            const FLinearColor Header(float(Corner.X), float(Corner.Y), float(Y), float(Edge->Side + 1));
            uint32 Slot = EdgeHash(Corner, Y, Edge->Side);
            bool bStored = false;
            for (int32 Probe = 0; Probe < MaxProbes; ++Probe, ++Slot)
            {
                const uint32 At = (Slot & (Slots - 1)) * 2;
                if (Atlas.Pixels[At].A != 0.0f && Atlas.Pixels[At] != Header) continue;
                Atlas.Pixels[At] = Header;
                Atlas.Pixels[At + 1] = FLinearColor(EncodeColor(Edge->First), EncodeColor(Edge->Last), Edge->Top.X, Edge->Top.Y);
                bStored = true;
                break;
            }
            if (!bStored)
            {
                bFits = false;
                break;
            }
        }
        if (bFits)
        {
            Atlas.Edges = Visible.Num();
            Atlas.Info = FLinearColor(float(Origin.X), float(Origin.Y), float(MinY), float(Slots - 1));
            Atlas.Bounds = FLinearColor(float(Min.X - Origin.X), float(Min.Y - Origin.Y),
                float(Max.X - Origin.X), float(Max.Y - Origin.Y));
            return Atlas;
        }
    }
    UE_LOG(LogTemp, Warning, TEXT("Water tint boundary atlas could not store %d exposed water edges"), Visible.Num());
    Atlas.Pixels.Reset();
    return Atlas;
}

void FBridgeWaterBoundaryTint::Update(const TMap<FIntPoint, uint32>& NearMasks, uint64 MaskRevision,
    FIntPoint Origin, int32 MinY)
{
    check(IsInGameThread());
    CSV_CUSTOM_STAT(BridgeWaterBoundary, ActiveEdges, ActiveEdges, ECsvCustomStatOp::Set);
    if (Building.IsValid())
    {
        if (!Building.IsReady()) return;
        FAtlas Atlas = Building.Get();
        Building = {};
        if (BuildTicket.Complete(Atlas.BuildReceipt))
        {
            Info = Atlas.Info;
            Bounds = Atlas.Bounds;
            ActiveEdges = Atlas.Edges;
            if (!Atlas.Pixels.IsEmpty())
            {
                const int32 Height = Atlas.Pixels.Num() / AtlasWidth;
                if (!Texture || Texture->GetSizeY() != Height)
                {
                    Texture.Reset(UTexture2D::CreateTransient(AtlasWidth, Height, PF_A32B32G32R32F));
                    Texture->SRGB = false;
                    Texture->NeverStream = true;
                    Texture->Filter = TF_Nearest;
                    Texture->UpdateResource();
                }
                auto* Pixels = new TArray<FLinearColor>(MoveTemp(Atlas.Pixels));
                auto* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, AtlasWidth, Height);
                Texture->UpdateTextureRegions(0, 1, Region, AtlasWidth * sizeof(FLinearColor), sizeof(FLinearColor),
                    reinterpret_cast<uint8*>(Pixels->GetData()),
                    [Pixels](uint8*, const FUpdateTextureRegion2D* Updated)
                    {
                        delete Pixels;
                        delete Updated;
                    });
            }
        }
    }
    const double Now = FPlatformTime::Seconds();
    if (Now < NextBuild || (QueuedRevision == Revision && QueuedMaskRevision == MaskRevision)) return;
    QueuedRevision = Revision;
    QueuedMaskRevision = MaskRevision;
    if (Sections.IsEmpty() || NearMasks.IsEmpty())
    {
        Info = Bounds = FLinearColor(0, 0, 0, 0);
        ActiveEdges = 0;
        return;
    }
    const uint64 BuildReceipt = BuildTicket.Begin();
    if (BuildReceipt == 0) return; // no reusable receipt; never publish unowned data
    NextBuild = Now + 0.1;
    Building = Async(EAsyncExecution::ThreadPool, [SectionsCopy = Sections, MasksCopy = NearMasks,
        Origin, MinY, BuildReceipt]() mutable
    {
        return Build(MoveTemp(SectionsCopy), MoveTemp(MasksCopy), Origin, MinY, BuildReceipt);
    });
}
