#include "BridgeLightingLod.h"
#include "BridgeProxySpecular.h"
#include "BridgeGlassSun.h"

#include "BridgeQuality.h"
#include "BridgeRasterCommon.h"
#include "GameFramework/Actor.h"
#include "McTerrainRegionComponent.h"
#include "Components/PointLightComponent.h"
#include "Engine/VolumeTexture.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "TextureResource.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogBridgeLightingLod, Log, All);

namespace
{
    TAutoConsoleVariable<int32> CVarEnabled(TEXT("mcue.LightingLod.Enabled"), 1,
        TEXT("Enable fixed-block light LOD and the Minecraft light handoff."));
    TAutoConsoleVariable<int32> CVarFill(TEXT("mcue.LightingLod.Fill"), 1,
        TEXT("Add the primary-view Minecraft light term while light LOD is enabled."));
    TAutoConsoleVariable<int32> CVarClamping(TEXT("mcue.LightingLod.Clamp"), 1,
        TEXT("Limit visible emitter peaks with distance."));
    TAutoConsoleVariable<float> CVarEnergy(TEXT("mcue.LightingLod.Energy"), 22.5f,
        TEXT("Scene-linear gain for the calibrated Minecraft block light curve, before albedo."));
    TAutoConsoleVariable<float> CVarSmallPeak(TEXT("mcue.LightingLod.SmallPeak"), 3.0f,
        TEXT("Scene-linear RGB ceiling for small emitters at 64 blocks and beyond."));
    TAutoConsoleVariable<float> CVarFullPeak(TEXT("mcue.LightingLod.FullPeak"), 10.0f,
        TEXT("Scene-linear RGB ceiling for full-block emitters at 96 blocks and beyond."));
    TAutoConsoleVariable<float> CVarNearEnd(TEXT("mcue.LightingLod.NearEnd"), -1.0f,
        TEXT("Last block distance for individual lights. Negative uses quality settings."));
    TAutoConsoleVariable<float> CVarFadeStart(TEXT("mcue.LightingLod.FadeStart"), -1.0f,
        TEXT("Block distance where the middle light fade starts. Negative uses the active path."));
    TAutoConsoleVariable<float> CVarFadeEnd(TEXT("mcue.LightingLod.FadeEnd"), -1.0f,
        TEXT("Last block distance for clustered lights. Negative uses the active path."));
    TAutoConsoleVariable<int32> CVarClusterMegaLights(TEXT("mcue.LightingLod.ClusterMegaLights"), 1,
        TEXT("Route mid-range clustered point lights through MegaLights with ray-traced shadows when MegaLights is active."));
    TAutoConsoleVariable<float> CVarClusterMegaSourceRadius(TEXT("mcue.LightingLod.ClusterMegaSourceRadius"), 24.0f,
        TEXT("Source radius in cm for mid-range clustered point lights when routed through MegaLights."));

    constexpr int32 ProbeEdge = 4;
    constexpr int32 TintReach = 4;
    constexpr float MaxClusterRadius = 5.0f;
    constexpr float MinClusterRadius = 1.75f;
    constexpr uint8 CoveredEmitterFace = 0x80;
    const FColor EmptyTint(0, 0, 0, 0);

    FIntVector FloorPosition(const FVector& Point)
    {
        return FIntVector(FMath::FloorToInt32(Point.X), FMath::FloorToInt32(Point.Y), FMath::FloorToInt32(Point.Z));
    }

    FIntVector SourceCell(const FIntVector& Block)
    {
        return FIntVector(Block.X >> 2, Block.Y >> 2, Block.Z >> 2);
    }

    FIntVector ClusterCell(const FIntVector& Cell)
    {
        return FIntVector(Cell.X >> 1, Cell.Y >> 1, Cell.Z >> 1);
    }

    FIntVector CellOffset(int32 Index)
    {
        return FIntVector(Index & 3, (Index >> 2) & 3, Index >> 4);
    }

    bool Contains(const FIntVector& Min, const FIntVector& Position, int32 Edge)
    {
        const FIntVector At = Position - Min;
        return uint32(At.X) < uint32(Edge) && uint32(At.Y) < uint32(Edge) && uint32(At.Z) < uint32(Edge);
    }

    bool LexicalLess(const FIntVector& A, const FIntVector& B)
    {
        if (A.X != B.X) return A.X < B.X;
        if (A.Y != B.Y) return A.Y < B.Y;
        return A.Z < B.Z;
    }

    FVector EmitterCenter(const BridgeWire::FSectionLight& Light)
    {
        for (const auto& Patch : Light.Patches)
        {
            if (Patch.IsCenteredPoint()) return FVector(Light.Block) + FVector(Patch.Center);
        }
        const bool bSurface = (Light.Flags & (1 << 1)) != 0;
        return FVector(Light.Block) + FVector(0.5, bSurface ? 1.06 : 0.68, 0.5);
    }

    FVector3f NormalizedTint(const FVector3f& Linear)
    {
        return Linear / FMath::Max(0.0001f, Linear.GetMax());
    }

    FLinearColor ToParameter(const FVector& Value, float W = 0.0f)
    {
        return FLinearColor(float(Value.X), float(Value.Y), float(Value.Z), W);
    }
}

void McTerrain::FBlockLightingGeometry::Include(const FVector3f (&Positions)[4], bool bBarrier, bool bOpenSky)
{
    FBox3f Local(ForceInit);
    for (const FVector3f& Position : Positions)
    {
        Local += FVector3f(-Position.Y, Position.Z, Position.X) * 0.01f;
    }
    const FIntVector A = SourceCell(FloorPosition(FVector(Local.Min) - FVector(0.001)));
    const FIntVector B = SourceCell(FloorPosition(FVector(Local.Max) + FVector(0.001)));
    for (int32 Z = FMath::Max(0, A.Z); Z <= FMath::Min(3, B.Z); ++Z)
    for (int32 Y = FMath::Max(0, A.Y); Y <= FMath::Min(3, B.Y); ++Y)
    for (int32 X = FMath::Max(0, A.X); X <= FMath::Min(3, B.X); ++X)
    {
        const int32 Index = X + 4 * Y + 16 * Z;
        if (bOpenSky) OpenSky |= uint64(1) << Index;
        if (bBarrier)
        {
            const FVector3f Min(float(X * ProbeEdge), float(Y * ProbeEdge), float(Z * ProbeEdge));
            Cells[Index].Barrier += FBox3f(Local.Min.ComponentMax(Min), Local.Max.ComponentMin(Min + FVector3f(ProbeEdge)))
                .ExpandBy(0.025f);
        }
    }
}

FBridgeLightingLod::FBridgeLightingLod()
    : Collection(LoadObject<UMaterialParameterCollection>(nullptr,
        TEXT("/Game/Bridge/MPC_McLightingLod.MPC_McLightingLod"), nullptr, LOAD_NoWarn))
{
    for (FIntRect& Slice : DirtySlices) Slice = FIntRect(TextureEdge, TextureEdge, 0, 0);
}

FBridgeLightingLod::~FBridgeLightingLod() = default;

void FBridgeLightingLod::CommitSection(const FIntVector& Section, const McTerrain::FBlockLightingGeometry* Geometry,
    TConstArrayView<BridgeWire::FSectionLight> Lights, bool bClipTintUpdates)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CommitLightingLodSection);
    if (!Collection) return;
    const FIntVector SectionCell = Section * 4;
    TStaticArray<FSourceBin, 64> Bins;
    for (const BridgeWire::FSectionLight& Light : Lights)
    {
        if (Light.bMaterial && Light.Patches.IsEmpty()) continue;
        const FIntVector Cell = SourceCell(Light.Block) - SectionCell;
        FSourceBin& Bin = Bins[Cell.X + 4 * Cell.Y + 16 * Cell.Z];
        const FLinearColor Linear = FLinearColor::FromSRGBColor(Light.Color);
        const FVector3f Color = NormalizedTint(FVector3f(Linear.R, Linear.G, Linear.B));
        const float Power = FMath::Pow(Light.Level / 15.0f, 1.25f);
        const FVector Center = EmitterCenter(Light);
        Bin.WeightedPosition += Center * Power;
        Bin.WeightedColor += Color * Power;
        Bin.Bounds += Center;
        Bin.Power += Power;
        Bin.Peak = FMath::Max(Bin.Peak, Power);
        Bin.Level = FMath::Max(Bin.Level, Light.Level);
        Bin.bCanCluster &= !(Light.Flags & CoveredEmitterFace) &&
            (Light.Flags == 0 || (Light.Flags & (1 << 1)) != 0);
    }

    bool bBarrierChanged = false;
    const uint64 Sky = Geometry ? Geometry->OpenSky : 0;
    bCheckSafety |= SectionSky.FindRef(Section) != Sky;
    if (Sky) SectionSky.Add(Section, Sky);
    else SectionSky.Remove(Section);

    TSet<FIntVector, DefaultKeyFuncs<FIntVector>, TInlineSetAllocator<8>> ChangedClusters;
    for (int32 Index = 0; Index < 64; ++Index)
    {
        const FIntVector Cell = SectionCell + CellOffset(Index);
        const FSourceBin* Previous = Sources.Find(Cell);
        const FSourceBin& Next = Bins[Index];
        if (Next.Power > 0.0f ? !Previous || !(*Previous == Next) : Previous != nullptr)
        {
            if (bClipTintUpdates && (Next.Power > 0.0f) != (Previous != nullptr))
                SetBucketCell(SourceBuckets, Cell, Next.Power > 0.0f);
            if (Next.Power > 0.0f) Sources.Add(Cell, Next);
            else Sources.Remove(Cell);
            ChangedClusters.Add(ClusterCell(Cell));
            QueueTint(Cell, nullptr, bClipTintUpdates);
        }

        const FBox* OldBarrier = Barriers.Find(Cell);
        if (Geometry && Geometry->Cells[Index].Barrier.IsValid)
        {
            const FBox Barrier = FBox(Geometry->Cells[Index].Barrier).ShiftBy(FVector(Section) * 16.0);
            if (!OldBarrier || *OldBarrier != Barrier)
            {
                Barriers.Add(Cell, Barrier);
                bBarrierChanged = true;
            }
        }
        else if (OldBarrier)
        {
            Barriers.Remove(Cell);
            bBarrierChanged = true;
        }
    }
    for (const FIntVector& Cell : ChangedClusters) RebuildCluster(Cell);
    bCheckSafety |= bBarrierChanged || !ChangedClusters.IsEmpty();

    if (bBarrierChanged && bHasWindow)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_QueueBarrierTint);
        // A wall edit can change the tint on both sides even if its emitters did not move.
        FIntVector Min = SectionCell - FIntVector(TintReach);
        FIntVector Max = SectionCell + FIntVector(4 + TintReach);
        if (bClipTintUpdates)
        {
            // QueueTint rejects sources outside this expanded window. Clip the
            // lookup itself so distant fly-outs do not probe 12^3 empty cells.
            const FIntVector SourceMin = WindowMin - FIntVector(TintReach);
            const FIntVector SourceMax = WindowMin + FIntVector(TextureEdge + TintReach);
            Min = FIntVector(FMath::Max(Min.X, SourceMin.X), FMath::Max(Min.Y, SourceMin.Y), FMath::Max(Min.Z, SourceMin.Z));
            Max = FIntVector(FMath::Min(Max.X, SourceMax.X), FMath::Min(Max.Y, SourceMax.Y), FMath::Min(Max.Z, SourceMax.Z));
            if (Min.X >= Max.X || Min.Y >= Max.Y || Min.Z >= Max.Z) return;
        }
        if (bClipTintUpdates)
        {
            VisitIndexedSources({Min, Max}, [this](const FIntVector& Source, const FSourceBin&)
            {
                QueueIndexedTint(Source, TintWriteWindow());
            });
            return;
        }
        for (int32 Z = Min.Z; Z < Max.Z; ++Z)
        for (int32 Y = Min.Y; Y < Max.Y; ++Y)
        for (int32 X = Min.X; X < Max.X; ++X)
        {
            const FIntVector Cell(X, Y, Z);
            if (Sources.Contains(Cell)) QueueTint(Cell, nullptr, bClipTintUpdates);
        }
    }
}

bool FBridgeLightingLod::InWindow(const FIntVector& Cell) const
{
    return bHasWindow && Contains(WindowMin, Cell, TextureEdge);
}

void FBridgeLightingLod::QueueTint(const FIntVector& Source, const FIntVector* PreviousWindow, bool bClipTintUpdates)
{
    if (!bHasWindow) return;
    if (bClipTintUpdates)
    {
        QueueIndexedTint(Source, TintWriteWindow());
        return;
    }
    if (!Contains(WindowMin - FIntVector(TintReach), Source, TextureEdge + 2 * TintReach)) return;
    for (int32 Z = -TintReach; Z <= TintReach; ++Z)
    for (int32 Y = -TintReach; Y <= TintReach; ++Y)
    for (int32 X = -TintReach; X <= TintReach; ++X)
    {
        const FIntVector Cell = Source + FIntVector(X, Y, Z);
        if (InWindow(Cell) && (!PreviousWindow || !Contains(*PreviousWindow, Cell, TextureEdge))) DirtyTint.Add(Cell);
    }
}

bool FBridgeLightingLod::FCellBox::IsEmpty() const
{
    return Min.X >= Max.X || Min.Y >= Max.Y || Min.Z >= Max.Z;
}

bool FBridgeLightingLod::FCellBox::Contains(const FIntVector& Cell) const
{
    return Cell.X >= Min.X && Cell.Y >= Min.Y && Cell.Z >= Min.Z &&
        Cell.X < Max.X && Cell.Y < Max.Y && Cell.Z < Max.Z;
}

FBridgeLightingLod::FCellBox FBridgeLightingLod::FCellBox::Intersect(const FCellBox& Other) const
{
    return {Min.ComponentMax(Other.Min), Max.ComponentMin(Other.Max)};
}

FIntVector FBridgeLightingLod::WindowBucket(const FIntVector& Cell)
{
    return FIntVector(Cell.X >> 2, Cell.Y >> 2, Cell.Z >> 2);
}

void FBridgeLightingLod::SetBucketCell(TMap<FIntVector, uint64>& Buckets, const FIntVector& Cell, bool bPresent)
{
    const FIntVector Bucket = WindowBucket(Cell);
    const uint64 Bit = uint64(1) << ((Cell.X & 3) + 4 * (Cell.Y & 3) + 16 * (Cell.Z & 3));
    if (bPresent)
    {
        Buckets.FindOrAdd(Bucket) |= Bit;
    }
    else if (uint64* Mask = Buckets.Find(Bucket))
    {
        *Mask &= ~Bit;
        if (*Mask == 0) Buckets.Remove(Bucket);
    }
}

void FBridgeLightingLod::FBoundaryCursor::Begin(FCellBox Area, const FCellBox& Exclude, int32 InPadding)
{
    Slabs.Reset();
    Slab = 0;
    Remaining = 0;
    bStarted = false;
    Padding = InPadding;
    const FCellBox Shared = Area.Intersect(Exclude);
    if (Shared.IsEmpty())
    {
        if (!Area.IsEmpty()) Slabs.Add(Area);
        return;
    }
    // Trim each dimension before moving on, so corners belong to exactly one slab.
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        if (Area.Min[Axis] < Shared.Min[Axis])
        {
            FCellBox& Low = Slabs.Add_GetRef(Area);
            Low.Max[Axis] = Shared.Min[Axis];
            Area.Min[Axis] = Shared.Min[Axis];
        }
        if (Area.Max[Axis] > Shared.Max[Axis])
        {
            FCellBox& High = Slabs.Add_GetRef(Area);
            High.Min[Axis] = Shared.Max[Axis];
            Area.Max[Axis] = Shared.Max[Axis];
        }
    }
}

bool FBridgeLightingLod::FBoundaryCursor::Next(const TMap<FIntVector, uint64>& Buckets, double Deadline, FIntVector& Cell)
{
    // Check the clock at every returned cell, but amortize it across empty buckets.
    constexpr int32 ClockMask = 7;
    int32 Probes = 0;
    while (!IsFinished() && ((Probes++ & ClockMask) != 0 || FPlatformTime::Seconds() < Deadline))
    {
        const FCellBox& Box = Slabs[Slab];
        const FCellBox Padded{Box.Min - FIntVector(Padding), Box.Max + FIntVector(Padding)};
        if (Remaining != 0)
        {
            const int32 Bit = FMath::CountTrailingZeros64(Remaining);
            Remaining &= Remaining - 1;
            Cell = Bucket * 4 + CellOffset(Bit);
            if (Padded.Contains(Cell)) return true;
            continue;
        }
        const FIntVector First = WindowBucket(Padded.Min);
        const FIntVector Last = WindowBucket(Padded.Max - FIntVector(1));
        if (!bStarted)
        {
            Bucket = First;
            bStarted = true;
        }
        else if (++Bucket.X > Last.X)
        {
            Bucket.X = First.X;
            if (++Bucket.Y > Last.Y)
            {
                Bucket.Y = First.Y;
                if (++Bucket.Z > Last.Z)
                {
                    ++Slab;
                    bStarted = false;
                    continue;
                }
            }
        }
        Remaining = Buckets.FindRef(Bucket);
    }
    return false;
}

FIntVector FBridgeLightingLod::SelectWindowMin(const FVector& Eye, const FIntVector& Current, bool bHasWindow)
{
    constexpr double HysteresisBlocks = 4.0;
    FIntVector NewMin = SourceCell(FloorPosition(Eye / ProbeEdge)) * 4 - FIntVector(TextureEdge / 2);
    for (int32 Axis = 0; bHasWindow && Axis < 3; ++Axis)
    {
        const double Anchor = double(Current[Axis] + TextureEdge / 2) * ProbeEdge;
        if (Eye[Axis] >= Anchor - HysteresisBlocks && Eye[Axis] < Anchor + 4 * ProbeEdge + HysteresisBlocks)
            NewMin[Axis] = Current[Axis];
    }
    return NewMin;
}

FBridgeLightingLod::FCellBox FBridgeLightingLod::TintWriteWindow() const
{
    const FCellBox Published{WindowMin, WindowMin + FIntVector(TextureEdge)};
    if (WindowPhase != EWindowPhase::Retiring) return Published;
    // Until the old ring slots are cleared, evaluate tint only in the overlap.
    return Published.Intersect({TargetWindowMin, TargetWindowMin + FIntVector(TextureEdge)});
}

void FBridgeLightingLod::QueueIndexedTint(const FIntVector& Source, const FCellBox& Slab)
{
    const FCellBox ReceiversInReach = Slab.Intersect({Source - FIntVector(TintReach), Source + FIntVector(TintReach + 1)});
    if (ReceiversInReach.IsEmpty()) return;
    // Bit x + 4*y + 16*z. Union overlapping emitter cubes a bucket at
    // a time; resident, already evaluated cells must still be dirtied.
    const FIntVector First = WindowBucket(ReceiversInReach.Min);
    const FIntVector Last = WindowBucket(ReceiversInReach.Max - FIntVector(1));
    const auto AxisMask = [](int32 Begin, int32 End, int32 Stride, uint64 Plane)
    {
        // Each span is nonempty inside an intersecting bucket, so the
        // largest shift is 3 * 16. Replicate along the other two axes.
        uint64 Mask = 0;
        for (int32 I = Begin; I < End; ++I) Mask |= Plane << (Stride * I);
        return Mask;
    };
    for (int32 Z = First.Z; Z <= Last.Z; ++Z)
    for (int32 Y = First.Y; Y <= Last.Y; ++Y)
    for (int32 X = First.X; X <= Last.X; ++X)
    {
        const FIntVector Bucket(X, Y, Z);
        const FIntVector Base = Bucket * 4;
        const FIntVector Lo = (ReceiversInReach.Min - Base).ComponentMax(FIntVector::ZeroValue);
        const FIntVector Hi = (ReceiversInReach.Max - Base).ComponentMin(FIntVector(4));
        const uint64 Mask = AxisMask(Lo.X, Hi.X, 1, 0x1111111111111111ull) &
            AxisMask(Lo.Y, Hi.Y, 4, 0x000f000f000f000full) &
            AxisMask(Lo.Z, Hi.Z, 16, 0x000000000000ffffull);
        uint64& Queued = DirtyTintBuckets.FindOrAdd(Bucket);
        uint64 Added = Mask & ~Queued;
        if (!Added) continue;
        Queued |= Added;
        TintBuckets.FindOrAdd(Bucket) |= Added;
        while (Added)
        {
            DirtyTint.Add(Base + CellOffset(FMath::CountTrailingZeros64(Added)));
            Added &= Added - 1;
        }
    }
}

void FBridgeLightingLod::EraseIndexedTint(const FIntVector& Cell)
{
    if (DirtyTint.Remove(Cell)) SetBucketCell(DirtyTintBuckets, Cell, false);
    FReceiver Old;
    if (Receivers.RemoveAndCopyValue(Cell, Old))
    {
        ReceiversBySource.RemoveSingle(Old.Source, Cell);
        WriteCell(Cell, EmptyTint);
    }
    SetBucketCell(TintBuckets, Cell, false);
}

void FBridgeLightingLod::VisitIndexedSources(const FCellBox& Area,
    TFunctionRef<void(const FIntVector&, const FSourceBin&)> Visit) const
{
    const FIntVector First = WindowBucket(Area.Min);
    const FIntVector Last = WindowBucket(Area.Max - FIntVector(1));
    for (int32 Z = First.Z; Z <= Last.Z; ++Z)
    for (int32 Y = First.Y; Y <= Last.Y; ++Y)
    for (int32 X = First.X; X <= Last.X; ++X)
    {
        const FIntVector Bucket(X, Y, Z);
        uint64 Occupied = SourceBuckets.FindRef(Bucket);
        while (Occupied)
        {
            const FIntVector Source = Bucket * 4 + CellOffset(FMath::CountTrailingZeros64(Occupied));
            Occupied &= Occupied - 1;
            if (Area.Contains(Source)) Visit(Source, Sources.FindChecked(Source));
        }
    }
}

void FBridgeLightingLod::MoveIndexedWindow(const FVector& Eye)
{
    const FIntVector Desired = SelectWindowMin(Eye, WindowMin, bHasWindow);
    if (WindowPhase == EWindowPhase::Idle && bHasWindow && Desired == WindowMin) return;
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ShiftLightingWindow);
    const double Deadline = FPlatformTime::Seconds() + 0.001;

    if (!bHasWindow)
    {
        WindowMin = Desired;
        bHasWindow = true;
        Boundary.Begin(TintWriteWindow(), {}, TintReach);
        WindowPhase = EWindowPhase::Entering;
    }
    else if (WindowPhase == EWindowPhase::Idle)
    {
        TargetWindowMin = Desired;
        Boundary.Begin(TintWriteWindow(), {Desired, Desired + FIntVector(TextureEdge)}, 0);
        WindowPhase = EWindowPhase::Retiring;
    }

    FIntVector Cell;
    if (WindowPhase == EWindowPhase::Retiring)
    {
        while (Boundary.Next(TintBuckets, Deadline, Cell)) EraseIndexedTint(Cell);
        if (!Boundary.IsFinished()) return;
        // UploadVolume queues clears before PublishParameters moves the GPU ring.
        const FCellBox Previous{WindowMin, WindowMin + FIntVector(TextureEdge)};
        WindowMin = TargetWindowMin;
        WindowPhase = EWindowPhase::Entering;
        Boundary.Begin(TintWriteWindow(), Previous, TintReach);
    }
    while (Boundary.Next(SourceBuckets, Deadline, Cell))
    {
        if (Sources.Contains(Cell)) QueueIndexedTint(Cell, Boundary.Slabs[Boundary.Slab]);
    }
    if (Boundary.IsFinished()) WindowPhase = EWindowPhase::Idle;
}

void FBridgeLightingLod::RefreshWindow(const FVector& Eye, bool bClipTintUpdates)
{
    if (bClipTintUpdates)
    {
        MoveIndexedWindow(Eye);
        return;
    }
    const FIntVector Center = SourceCell(FloorPosition(Eye / 4.0)) * 4;
    const FIntVector NewMin = Center - FIntVector(TextureEdge / 2);
    if (bHasWindow && NewMin == WindowMin) return;
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ShiftLightingWindow);
    const bool bPreviouslyValid = bHasWindow;
    const FIntVector Previous = WindowMin;
    WindowMin = NewMin;
    bHasWindow = true;
    for (auto It = Receivers.CreateIterator(); It; ++It)
    {
        if (InWindow(It.Key())) continue;
        ReceiversBySource.RemoveSingle(It.Value().Source, It.Key());
        WriteCell(It.Key(), EmptyTint);
        It.RemoveCurrent();
    }
    for (auto It = DirtyTint.CreateIterator(); It; ++It)
    {
        if (!InWindow(*It)) It.RemoveCurrent();
    }
    for (const auto& Pair : Sources)
    {
        if (bPreviouslyValid && Contains(Previous + FIntVector(TintReach), Pair.Key, TextureEdge - 2 * TintReach) &&
            Contains(WindowMin + FIntVector(TintReach), Pair.Key, TextureEdge - 2 * TintReach)) continue;
        QueueTint(Pair.Key, bPreviouslyValid ? &Previous : nullptr);
    }
}

bool FBridgeLightingLod::IntersectsBarrier(const FBox& Bounds) const
{
    const FIntVector Min = SourceCell(FloorPosition(Bounds.Min));
    const FIntVector Max = SourceCell(FloorPosition(Bounds.Max));
    for (int32 Z = Min.Z; Z <= Max.Z; ++Z)
    for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
    for (int32 X = Min.X; X <= Max.X; ++X)
    {
        if (const FBox* Barrier = Barriers.Find(FIntVector(X, Y, Z)); Barrier && Barrier->Intersect(Bounds))
        {
            return true;
        }
    }
    return false;
}

bool FBridgeLightingLod::IsTintOccluded(const FVector& Start, const FVector& End) const
{
    const FVector Direction = End - Start;
    const int32 Steps = FMath::Max(1, FMath::CeilToInt32(Direction.GetAbsMax()));
    FIntVector Last(MAX_int32);
    for (int32 Step = 0; Step <= Steps; ++Step)
    {
        const FIntVector Cell = SourceCell(FloorPosition(Start + Direction * (double(Step) / Steps)));
        if (Cell == Last) continue;
        Last = Cell;
        if (const FBox* Barrier = Barriers.Find(Cell); Barrier && !Barrier->IsInside(Start) &&
            FMath::LineBoxIntersection(*Barrier, Start, End, Direction)) return true;
    }
    return false;
}

void FBridgeLightingLod::UpdateTint(bool bIndexedWindow)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(VoxGlintLightingLodTint);
    const double EndAt = FPlatformTime::Seconds() + 0.0008;
    for (int32 Iteration = 0; Iteration < 512 && !DirtyTint.IsEmpty(); ++Iteration)
    {
        if ((Iteration & 7) == 0 && FPlatformTime::Seconds() > EndAt) break;
        auto It = DirtyTint.CreateIterator();
        const FIntVector Cell = *It;
        It.RemoveCurrent();
        if (bIndexedWindow) SetBucketCell(DirtyTintBuckets, Cell, false);
        if (bIndexedWindow && !TintWriteWindow().Contains(Cell))
        {
            if (!Receivers.Contains(Cell)) SetBucketCell(TintBuckets, Cell, false);
            continue;
        }
        const FVector At = FVector(Cell * ProbeEdge) + FVector(2.0);
        struct FCandidate { FIntVector Key; const FSourceBin* Source; float Score; };
        TArray<FCandidate, TInlineAllocator<4>> Best;
        const auto Consider = [&](const FIntVector& Key, const FSourceBin& Source)
        {
            const float Reach = float(Source.Level) + 2.0f;
            const float Score = Reach - float(FVector::Dist(At, Source.Center()));
            if (Score <= 0.0f) return;
            int32 Rank = 0;
            while (Rank < Best.Num() && (Best[Rank].Score > Score ||
                (Best[Rank].Score == Score && LexicalLess(Best[Rank].Key, Key)))) ++Rank;
            if (Rank >= 4) return;
            if (Best.Num() == 4) Best.Pop(EAllowShrinking::No);
            Best.Insert({Key, &Source, Score}, Rank);
        };
        if (bIndexedWindow)
        {
            // The same receiver cube, with one lookup per four-by-four-by-four
            // bucket. Score and lexical tie-breaks keep the top four invariant.
            VisitIndexedSources({Cell - FIntVector(TintReach), Cell + FIntVector(TintReach + 1)}, Consider);
        }
        else
        {
            for (int32 Z = -TintReach; Z <= TintReach; ++Z)
            for (int32 Y = -TintReach; Y <= TintReach; ++Y)
            for (int32 X = -TintReach; X <= TintReach; ++X)
            {
                const FIntVector Key = Cell + FIntVector(X, Y, Z);
                if (const FSourceBin* Source = Sources.Find(Key)) Consider(Key, *Source);
            }
        }

        const FCandidate* Selected = Best.FindByPredicate([&](const FCandidate& Candidate)
        {
            return !IsTintOccluded(Candidate.Source->Center(), At);
        });
        FReceiver* Previous = Receivers.Find(Cell);
        if (!Selected)
        {
            if (bIndexedWindow) SetBucketCell(TintBuckets, Cell, false);
            if (Previous)
            {
                ReceiversBySource.RemoveSingle(Previous->Source, Cell);
                Receivers.Remove(Cell);
                WriteCell(Cell, EmptyTint);
            }
            continue;
        }

        const FVector3f Color = NormalizedTint(Selected->Source->WeightedColor);
        const FColor Tint = FLinearColor(Color.X, Color.Y, Color.Z, 0.0f).ToFColor(false);
        const float Weight = Previous ? Previous->Weight : 0.0f;
        if (!Previous || Previous->Source != Selected->Key)
        {
            if (Previous) ReceiversBySource.RemoveSingle(Previous->Source, Cell);
            ReceiversBySource.Add(Selected->Key, Cell);
        }
        Receivers.Add(Cell, {Selected->Key, Tint, Weight});
        CoverageSources.Add(Selected->Key);
        FColor Pixel = Tint;
        Pixel.A = uint8(FMath::RoundToInt32(255.0f * Weight));
        WriteCell(Cell, Pixel);
    }
}

void FBridgeLightingLod::RebuildCluster(const FIntVector& ClusterKey)
{
    FCluster Cluster;
    FVector Position = FVector::ZeroVector;
    FVector3f Color = FVector3f::ZeroVector;
    float Power = 0.0f;
    float Peak = 0.0f;
    for (int32 Index = 0; Index < 8; ++Index)
    {
        const FIntVector Cell = ClusterKey * 2 + FIntVector(Index & 1, (Index >> 1) & 1, Index >> 2);
        const FSourceBin* Source = Sources.Find(Cell);
        if (!Source) continue;
        if (!Source->bCanCluster)
        {
            Clusters.Remove(ClusterKey);
            return;
        }
        Position += Source->WeightedPosition;
        Color += Source->WeightedColor;
        Power += Source->Power;
        Peak = FMath::Max(Peak, Source->Peak);
        Cluster.SourceBounds += Source->Bounds;
    }
    if (Power <= 0.0f)
    {
        Clusters.Remove(ClusterKey);
        return;
    }

    Cluster.Center = Position / Power;
    Cluster.Color = NormalizedTint(Color);
    constexpr float ExtraPerSource = 1.5f;
    Cluster.Power = Peak * (1.0f + ExtraPerSource * (1.0f - FMath::Exp(-(Power / Peak - 1.0f) / ExtraPerSource)));
    Clusters.Add(ClusterKey, Cluster);
}

float FBridgeLightingLod::SafeRadius(const FFrameInput& Frame, const FCluster& Cluster) const
{
    if (!Frame.Dimension) return 0.0f;
    const BridgeWire::EDimension Dim = *Frame.Dimension;
    if (Dim != BridgeWire::EDimension::Overworld && Dim != BridgeWire::EDimension::Nether) return 0.0f;
    const FVector& At = Cluster.Center;
    double Radius = FMath::Clamp(3.75 + 0.5 * Cluster.SourceBounds.GetExtent().Size(),
        double(MinClusterRadius), double(MaxClusterRadius));
    const FIntVector Lo = FloorPosition(At - FVector(Radius));
    const FIntVector Hi = FloorPosition(At + FVector(Radius));
    if (Dim == BridgeWire::EDimension::Overworld)
    {
        const FIntVector Base = FloorPosition(Cluster.SourceBounds.Min);
        const FIntVector Top = FloorPosition(Cluster.SourceBounds.Max);
        for (int32 Z = Base.Z; Z <= Top.Z; ++Z)
        for (int32 X = Base.X; X <= Top.X; ++X)
        {
            int32 Roof;
            if (!Frame.SampleRoof(X, Z, Roof) || double(Roof) > Cluster.SourceBounds.Min.Y + 0.02) return 0.0f;
        }
        const FIntVector SkyCell = SourceCell(FloorPosition(At - FVector(0, 0.1, 0)));
        const FIntVector Section(SkyCell.X >> 2, SkyCell.Y >> 2, SkyCell.Z >> 2);
        const int32 SkyIndex = (SkyCell.X & 3) + 4 * (SkyCell.Y & 3) + 16 * (SkyCell.Z & 3);
        if ((SectionSky.FindRef(Section) & (uint64(1) << SkyIndex)) == 0) return 0.0f;

        for (int32 Z = Lo.Z; Z <= Hi.Z; ++Z)
        for (int32 X = Lo.X; X <= Hi.X; ++X)
        {
            int32 Roof;
            if (Frame.SampleRoof(X, Z, Roof) && double(Roof) <= At.Y + 0.02) continue;
            const double DX = FMath::Max3(0.0, X - At.X, At.X - X - 1.0);
            const double DZ = FMath::Max3(0.0, Z - At.Z, At.Z - Z - 1.0);
            Radius = FMath::Min(Radius, FMath::Sqrt(DX * DX + DZ * DZ) - 0.05);
        }
    }

    const FIntVector L = SourceCell(Lo) - FIntVector(1);
    const FIntVector H = SourceCell(Hi) + FIntVector(1);
    for (int32 Z = L.Z; Z <= H.Z; ++Z)
    for (int32 Y = L.Y; Y <= H.Y; ++Y)
    for (int32 X = L.X; X <= H.X; ++X)
    {
        const FBox* Barrier = Barriers.Find(FIntVector(X, Y, Z));
        if (Barrier) Radius = FMath::Min(Radius, FMath::Sqrt(Barrier->ComputeSquaredDistanceToPoint(At)) - 0.05);
    }
    return Radius >= MinClusterRadius ? float(Radius) : 0.0f;
}

void FBridgeLightingLod::ConfigureClusterLight(UPointLightComponent& Light, bool bClusterMega) const
{
    const float SourceRadius = bClusterMega ? FMath::Clamp(CVarClusterMegaSourceRadius.GetValueOnGameThread(), 0.0f, 96.0f) : 0.0f;
    Light.MegaLightsShadowMethod = EMegaLightsShadowMethod::RayTracing;
    Light.SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
    Light.SetCastShadows(bClusterMega);
    const bool bRouteMega = bClusterMega && !BridgeUseGlassDeferredLights();
    if (Light.bAllowMegaLights != bRouteMega)
    {
        Light.bAllowMegaLights = bRouteMega;
        Light.MarkRenderStateDirty();
    }
    Light.SetSourceRadius(SourceRadius);
    Light.SetSpecularScale(FBridgeProxySpecular::Read().Cluster(bClusterMega));
    Light.SetIndirectLightingIntensity(bClusterMega ? 0.50f : 0.0f);
    Light.SetVolumetricScatteringIntensity(bClusterMega ? 0.28f : 0.0f);
    Light.SetAffectTranslucentLighting(bClusterMega);
}

void FBridgeLightingLod::VisitClusterShadowMaps(TFunctionRef<void(const UPointLightComponent&)> Visit) const
{
    for (const auto& Pair : ActiveClusters)
    {
        const UPointLightComponent& Light = *ClusterPool[Pair.Value.Slot];
        if (Light.IsRegistered() && Light.IsVisible() && Light.Intensity > 0.f &&
            Light.CastShadows && !Light.bAllowMegaLights)
            Visit(Light);
    }
}

void FBridgeLightingLod::RecycleCluster(FActiveCluster& Cluster)
{
    UPointLightComponent& Light = *ClusterPool[Cluster.Slot];
    Light.SetVisibility(false);
    Light.SetIntensity(0.0f);
    FreeClusters.Add(Cluster.Slot);
}

void FBridgeLightingLod::UpdateClusters(const FFrameInput& Frame, float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(VoxGlintLightingLodClusters);
    if (!bAllowClusterLights)
    {
        // The volume remains active. Drop real lights immediately and let
        // coverage recover instead of leaving a lit component or a dark hole.
        if (!ActiveClusters.IsEmpty())
        {
            for (auto& Pair : ActiveClusters) RecycleCluster(Pair.Value);
            ActiveClusters.Reset();
            CoverageSeconds = FMath::Max(CoverageSeconds, 1.f / 30.f);
        }
        bLastClusterMegaLights = false;
        return;
    }
    const FVector& Eye = Frame.EyeMC;
    const double Now = FPlatformTime::Seconds();
    const int32 NearSlots = Frame.NearCount + Frame.NearShadowBlends;
    const int32 Cap = FMath::Min3(128, TotalBudget / 4, FMath::Max(0, TotalBudget - FMath::Max(NearSlots, NearDemand)));
    if (bCheckSafety) ++SafetyRevision;
    const float UnitIntensity = Level15Lumens * BridgeQuality::BlockLightScale();
    const bool bClusterMega = BridgeQuality::MegaLights() && CVarClusterMegaLights.GetValueOnGameThread() != 0;
    const float ClusterMegaRadius = bClusterMega ? FMath::Clamp(CVarClusterMegaSourceRadius.GetValueOnGameThread(), 0.0f, 96.0f) : 0.0f;
    const bool bPolicyChanged = !ClusterPool.IsEmpty() && ClusterPool[0] &&
        (ClusterPool[0]->bAllowMegaLights != (bClusterMega && !BridgeUseGlassDeferredLights()) ||
         ClusterPool[0]->SpecularScale != FBridgeProxySpecular::Read().Cluster(bClusterMega));
    if (bPolicyChanged || bClusterMega != bLastClusterMegaLights || !FMath::IsNearlyEqual(ClusterMegaRadius, LastClusterMegaSourceRadius, 0.05f))
    {
        bLastClusterMegaLights = bClusterMega;
        LastClusterMegaSourceRadius = ClusterMegaRadius;
        for (const TStrongObjectPtr<UPointLightComponent>& Pooled : ClusterPool)
        {
            if (Pooled) ConfigureClusterLight(*Pooled, bClusterMega);
        }
    }
    for (auto It = ActiveClusters.CreateIterator(); It; ++It)
    {
        FActiveCluster& Live = It.Value();
        if (!bEnabled || FVector::DistSquared(Live.Source.Center, Eye) >= FMath::Square(double(Distances.Z)))
        {
            RecycleCluster(Live);
            It.RemoveCurrent();
        }
        else if (bCheckSafety)
        {
            const float Radius = SafeRadius(Frame, Live.Source);
            if (Radius <= 0.0f)
            {
                RecycleCluster(Live);
                It.RemoveCurrent();
            }
            else if (Radius < Live.Radius)
            {
                Live.Radius = Radius;
                ClusterPool[Live.Slot]->SetAttenuationRadius(Radius * BridgeWire::BlockSize);
            }
        }
    }

    if (bEnabled && Now >= NextSelection)
    {
        NextSelection = Now + 0.14;
        struct FCandidate { FIntVector Key; FCluster* Source; double Score; };
        TArray<FCandidate> Candidates;
        if (Mode != 0 && Cap > 0)
        {
            const double Inner = FMath::Square(FMath::Max(0.0, double(Distances.X) - 10.0));
            const double Outer = FMath::Square(double(Distances.Z));
            for (auto& Pair : Clusters)
            {
                const double DistanceSq = FVector::DistSquared(Pair.Value.Center, Eye);
                if (DistanceSq < Inner || DistanceSq >= Outer) continue;
                if (Pair.Value.SafetyRevision == SafetyRevision && Pair.Value.SafeRadius == 0.0f) continue;
                const FActiveCluster* Old = ActiveClusters.Find(Pair.Key);
                const double Retention = Old && Old->bSelected ? 0.85 : 1.0;
                Candidates.Add({Pair.Key, &Pair.Value, (1.0 + DistanceSq) * Retention / Pair.Value.Power});
            }
            Candidates.Sort([](const FCandidate& A, const FCandidate& B)
            {
                return A.Score == B.Score ? LexicalLess(A.Key, B.Key) : A.Score < B.Score;
            });
        }
        for (auto& Pair : ActiveClusters) Pair.Value.bSelected = false;

        int32 Selected = 0;
        int32 Admissions = 8;
        int32 SafetyChecks = 512;
        for (const FCandidate& Candidate : Candidates)
        {
            if (Selected >= Cap) break;
            if (Candidate.Source->SafetyRevision != SafetyRevision)
            {
                if (SafetyChecks == 0) continue;
                --SafetyChecks;
                Candidate.Source->SafeRadius = SafeRadius(Frame, *Candidate.Source);
                Candidate.Source->SafetyRevision = SafetyRevision;
            }
            const float Radius = Candidate.Source->SafeRadius;
            if (Radius <= 0.0f) continue;
            FActiveCluster* Live = ActiveClusters.Find(Candidate.Key);
            if (!Live)
            {
                if (Admissions == 0 || ActiveClusters.Num() >= Cap || NearSlots + ActiveClusters.Num() >= TotalBudget) continue;
                --Admissions;
                Live = &ActiveClusters.Add(Candidate.Key);
                if (!FreeClusters.IsEmpty())
                {
                    Live->Slot = FreeClusters.Pop(EAllowShrinking::No);
                }
                else
                {
                    UPointLightComponent* Light = NewObject<UPointLightComponent>(&Frame.ResourceOwner);
                    Light->SetupAttachment(Frame.ResourceOwner.GetRootComponent());
                    Light->SetMobility(EComponentMobility::Movable);
                    Light->SetIntensityUnits(ELightUnits::Lumens);
                    ConfigureClusterLight(*Light, bClusterMega);
                    Light->SetIntensity(0.0f);
                    Light->SetVisibility(false);
                    Light->RegisterComponent();
                    Live->Slot = ClusterPool.Emplace(Light);
                }
            }
            ++Selected;
            UPointLightComponent& Light = *ClusterPool[Live->Slot];
            const FCluster& Source = *Candidate.Source;
            if (!Live->bSelected && !Live->Source.Center.Equals(Source.Center, 1.e-4))
            {
                Light.SetRelativeLocation(BridgeWire::ToUnreal(Source.Center.X, Source.Center.Y, Source.Center.Z) * BridgeWire::BlockSize);
            }
            if (!FMath::IsNearlyEqual(Live->Radius, Radius, 0.0025f))
            {
                Light.SetAttenuationRadius(FMath::RoundToFloat(Radius * BridgeWire::BlockSize * 4.0f) * 0.25f);
            }
            if (Live->Source.Color != Source.Color || Live->Admission == 0.0f)
                Light.SetLightColor(FLinearColor(Source.Color.X, Source.Color.Y, Source.Color.Z));
            Live->Radius = Radius;
            Live->Source = Source;
            Live->bSelected = true;
        }
    }
    bCheckSafety = false;

    for (auto It = ActiveClusters.CreateIterator(); It; ++It)
    {
        FActiveCluster& Live = It.Value();
        Live.Admission = FMath::FInterpConstantTo(Live.Admission, Live.bSelected ? 1.0f : 0.0f,
            DeltaSeconds, 1.0f / FadeSeconds);
        if (Live.Admission <= 0.0f && !Live.bSelected)
        {
            RecycleCluster(Live);
            It.RemoveCurrent();
            continue;
        }
        const float Distance = float(FVector::Dist(Live.Source.Center, Eye));
        const float AfterNear = FMath::SmoothStep(FMath::Max(0.0f, Distances.X - 8.0f), Distances.X, Distance);
        const float BeforeFar = 1.0f - FMath::SmoothStep(Distances.Y, Distances.Z, Distance);
        Live.Coverage = AfterNear * BeforeFar * MiddleWeight * FMath::SmoothStep(0.0f, 1.0f, Live.Admission);
        UPointLightComponent& Light = *ClusterPool[Live.Slot];
        const float FullIntensity = Live.Source.Power * UnitIntensity;
        const float Wanted = FullIntensity * Live.Coverage;
        const float Intensity = Wanted > 0.005f ? Wanted : 0.0f;
        if (Light.Intensity != Intensity && (Light.Intensity == 0.0f || Intensity == 0.0f ||
            FMath::Abs(Light.Intensity - Intensity) > FMath::Max(0.005f, 0.006f * Light.Intensity)))
        {
            Light.SetIntensity(Intensity);
        }
        if (Light.IsVisible() != (Intensity > 0.0f)) Light.SetVisibility(Intensity > 0.0f);
        Live.Coverage = FullIntensity > 0.0f ? Light.Intensity / FullIntensity : 0.0f;
    }
}

void FBridgeLightingLod::AccumulateNearPower(TMap<FIntVector, float>& NearPower,
    const FNearLightSample& Near, float FullPower)
{
    const float Intensity = Near.Intensity;
    if (Intensity > 0.0f)
    {
        if (Near.MergedWidthX > 0 && Near.MergedWidthZ > 0)
        {
            const FIntVector MinCell = SourceCell(Near.Block);
            const FIntVector MaxCell = SourceCell(Near.Block + FIntVector(Near.MergedWidthX - 1, 0, Near.MergedWidthZ - 1));
            const float AreaPower = float(Near.MergedWidthX * Near.MergedWidthZ) * FMath::Min(1.0f, Intensity / FullPower);
            const float CellCount = float((MaxCell.X - MinCell.X + 1) * (MaxCell.Z - MinCell.Z + 1));
            const float Share = AreaPower / FMath::Max(1.0f, CellCount);
            for (int32 CZ = MinCell.Z; CZ <= MaxCell.Z; ++CZ)
            for (int32 CX = MinCell.X; CX <= MaxCell.X; ++CX)
            {
                NearPower.FindOrAdd(FIntVector(CX, MinCell.Y, CZ)) += Share;
            }
        }
        else
        {
            NearPower.FindOrAdd(SourceCell(Near.Block)) += Intensity / FullPower;
        }
    }
}

void FBridgeLightingLod::UpdateCoverage(FVisitNear VisitNear, float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(VoxGlintLightingLodCoverage);
    TMap<FIntVector, float> NearPower;
    const float FullPower = Level15Lumens * BridgeQuality::BlockLightScale();
    if (FullPower > 0.0f)
    {
        VisitNear([&](const FNearLightSample& Near)
        {
            AccumulateNearPower(NearPower, Near, FullPower);
        });
    }
    for (const auto& Pair : NearPower) CoverageSources.Add(Pair.Key);
    for (const auto& Pair : ActiveClusters)
    {
        if (Pair.Value.Coverage <= 0.0f) continue;
        for (int32 Index = 0; Index < 8; ++Index)
        {
            const FIntVector Cell = Pair.Key * 2 + FIntVector(Index & 1, (Index >> 1) & 1, Index >> 2);
            if (Sources.Contains(Cell)) CoverageSources.Add(Cell);
        }
    }

    for (auto SourceIt = CoverageSources.CreateIterator(); SourceIt; ++SourceIt)
    {
        const FIntVector Source = *SourceIt;
        const FSourceBin* Bin = Sources.Find(Source);
        const FActiveCluster* Mid = ActiveClusters.Find(ClusterCell(Source));
        const float Near = Bin ? FMath::Clamp(NearPower.FindRef(Source) / Bin->Power, 0.0f, 1.0f) : 0.0f;
        bool bHasCoverage = false;
        for (auto It = ReceiversBySource.CreateConstKeyIterator(Source); It; ++It)
        {
            const FIntVector Cell = It.Value();
            FReceiver& Receiver = Receivers.FindChecked(Cell);
            const FVector Position = FVector(Cell * ProbeEdge) + FVector(2.0);
            const float Middle = Mid ? Mid->Coverage * (1.0f - FMath::SmoothStep(0.60f * Mid->Radius,
                Mid->Radius + 1.0f, float(FVector::Dist(Position, Mid->Source.Center)))) : 0.0f;
            const float Goal = FMath::Min(1.0f, Near + Middle);
            Receiver.Weight = FMath::FInterpConstantTo(Receiver.Weight, Goal, DeltaSeconds, 1.0f / FadeSeconds);
            bHasCoverage |= Receiver.Weight > 0.0f || Goal > 0.0f;
            FColor Pixel = Receiver.Tint;
            Pixel.A = uint8(FMath::RoundToInt32(255.0f * Receiver.Weight));
            WriteCell(Cell, Pixel);
        }
        if (!bHasCoverage) SourceIt.RemoveCurrent();
    }
}

void FBridgeLightingLod::WriteCell(const FIntVector& Cell, FColor Value)
{
    const FIntVector At = Cell & (TextureEdge - 1);
    FColor& Pixel = Pixels[At.X + TextureEdge * (At.Y + TextureEdge * At.Z)];
    if (Pixel == Value) return;
    Pixel = Value;
    FIntRect& Dirty = DirtySlices[At.Z];
    Dirty.Min = Dirty.Min.ComponentMin(FIntPoint(At.X, At.Y));
    Dirty.Max = Dirty.Max.ComponentMax(FIntPoint(At.X + 1, At.Y + 1));
}

void FBridgeLightingLod::UploadVolume()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(VoxGlintLightingLodUpload);
    FTextureResource* Resource = Volume->GetResource();
    if (!Resource) return;
    struct FSliceUpload { FIntRect Rect; int32 Z; TArray<FColor> Data; };
    TArray<FSliceUpload> Updates;
    for (int32 Z = 0; Z < TextureEdge; ++Z)
    {
        FIntRect& Rect = DirtySlices[Z];
        if (Rect.Min.X >= Rect.Max.X) continue;
        FSliceUpload& Update = Updates.AddDefaulted_GetRef();
        Update.Rect = Rect;
        Update.Z = Z;
        Update.Data.SetNumUninitialized(Rect.Area());
        for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
        {
            const FColor* Row = &Pixels[Rect.Min.X + TextureEdge * (Y + TextureEdge * Z)];
            FMemory::Memcpy(&Update.Data[(Y - Rect.Min.Y) * Rect.Width()], Row, Rect.Width() * sizeof(FColor));
        }
        Rect = FIntRect(TextureEdge, TextureEdge, 0, 0);
    }
    if (Updates.IsEmpty()) return;
    ENQUEUE_RENDER_COMMAND(VoxGlintLightingLodVolume)([Resource, Updates = MoveTemp(Updates)](FRHICommandListImmediate& Cmd)
    {
        if (!Resource->TextureRHI) return;
        for (const FSliceUpload& Update : Updates)
        {
            const FIntRect& Rect = Update.Rect;
            const FUpdateTextureRegion3D Region(Rect.Min.X, Rect.Min.Y, Update.Z, 0, 0, 0, Rect.Width(), Rect.Height(), 1);
            Cmd.UpdateTexture3D(Resource->TextureRHI, 0, Region, Rect.Width() * sizeof(FColor), Rect.Area() * sizeof(FColor),
                reinterpret_cast<const uint8*>(Update.Data.GetData()));
        }
    });
}

bool FBridgeLightingLod::BeginFrame(bool bHasEnvironment, bool bHasCamera, float DeltaSeconds)
{
    const bool bWasEnabled = bEnabled;
    bEnabled = Collection && CVarEnabled.GetValueOnGameThread() != 0 && bHasEnvironment && bHasCamera;
    const int32 NextMode = BridgeQuality::HardwareLighting() ? 1 : BridgeQuality::SoftwareTracing() ? 2 : 0;
    const bool bNextClusters = BridgeQuality::AutomaticLightsEnabled();
    const bool bNextClusterMega = bNextClusters && BridgeQuality::MegaLights() && CVarClusterMegaLights.GetValueOnGameThread() != 0;
    const bool bRequestNearReselection = Mode != NextMode || bWasEnabled != bEnabled ||
        bNextClusters != bAllowClusterLights || bNextClusterMega != bLastClusterMegaLights;
    bAllowClusterLights = bNextClusters;
    if (bRequestNearReselection)
    {
        NextSelection = 0.0;
    }
    Mode = NextMode;
    FVector3f Target = Mode == 1 ? FVector3f(24, 64, 96) : Mode == 2 ? FVector3f(24, 32, 64) : FVector3f(16, 24, 56);
    const int32 ExplicitShadow = BridgeQuality::LightingLodShadowOverride();
    if (ExplicitShadow > 0) Target.X = float(ExplicitShadow);
    if (CVarNearEnd.GetValueOnGameThread() >= 0.0f) Target.X = FMath::Clamp(CVarNearEnd.GetValueOnGameThread(), 8.0f, 80.0f);
    if (CVarFadeStart.GetValueOnGameThread() >= 0.0f) Target.Y = FMath::Clamp(CVarFadeStart.GetValueOnGameThread(), 8.0f, 144.0f);
    if (CVarFadeEnd.GetValueOnGameThread() >= 0.0f) Target.Z = FMath::Clamp(CVarFadeEnd.GetValueOnGameThread(), 40.0f, 176.0f);
    Target.Y = FMath::Max(Target.X, Target.Y);
    Target.Z = FMath::Max(Target.Y + 32.0f, Target.Z);
    Distances = bWasEnabled && bEnabled ? FMath::Lerp(Distances, Target, FMath::Min(1.0f, 12.0f * DeltaSeconds)) : Target;
    MiddleWeight = bEnabled && bAllowClusterLights ? FMath::FInterpConstantTo(MiddleWeight, Mode == 0 ? 0.0f : 1.0f,
        DeltaSeconds, 1.0f / FadeSeconds) : 0.0f;
    return bRequestNearReselection;
}

void FBridgeLightingLod::FinishFrame(const FFrameInput& Frame, float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_FinishLightingFrame);
    DeltaSeconds = FMath::Min(DeltaSeconds, 0.05f);
    UpdateClusters(Frame, DeltaSeconds);
    if (bEnabled)
    {
        if (!Volume && !Sources.IsEmpty())
        {
            Volume.Reset(UVolumeTexture::CreateTransient(TextureEdge, TextureEdge, TextureEdge, PF_B8G8R8A8));
            if (Volume)
            {
                Pixels.Init(EmptyTint, TextureEdge * TextureEdge * TextureEdge);
                FByteBulkData& Data = Volume->GetPlatformData()->Mips[0].BulkData;
                FMemory::Memcpy(Data.Lock(LOCK_READ_WRITE), Pixels.GetData(), Pixels.Num() * sizeof(FColor));
                Data.Unlock();
                Volume->SRGB = false;
                Volume->AddressMode = TA_Wrap;
                Volume->Filter = TF_Bilinear;
                Volume->UpdateResource();
                BindTerrainMaterials(Frame.BindVolume);
            }
        }
        if (Volume)
        {
            RefreshWindow(Frame.EyeMC, Frame.bOptimizeNearBridge);
            UpdateTint(Frame.bOptimizeNearBridge);
            CoverageSeconds += DeltaSeconds;
            if (CoverageSeconds >= 1.0f / 30.0f)
            {
                UpdateCoverage(Frame.VisitNear, CoverageSeconds);
                CoverageSeconds = 0.0f;
            }
            UploadVolume();
        }
    }
    PublishParameters(Frame.ResourceOwner.GetWorld(), Frame.EyeMC);

    static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("BridgeLightingLodTrace"));
    const double Now = FPlatformTime::Seconds();
    if (bTrace && Frame.bHasCamera && Now >= NextTrace)
    {
        NextTrace = Now + 0.5;
        float Radius = 0.0f;
        int32 Visible = 0;
        for (const auto& Pair : ActiveClusters)
        {
            Radius = FMath::Max(Radius, Pair.Value.Radius);
            Visible += ClusterPool[Pair.Value.Slot]->IsVisible();
        }
        UE_LOG(LogBridgeLightingLod, Display, TEXT("LightingLod enabled=%d mode=%d near=%.2f start=%.2f end=%.2f individual=%d clusters=%d visible=%d radius=%.2f tintCells=%d tintPending=%d"),
            bEnabled, Mode, Distances.X, Distances.Y, Distances.Z, Frame.NearCount,
            ActiveClusters.Num(), Visible, Radius, Receivers.Num(), DirtyTint.Num());
    }
}

void FBridgeLightingLod::BindTerrainMaterials(FBindVolume Bind) const
{
    if (!Volume) return;
    Bind(*Volume);
}

void FBridgeLightingLod::PublishParameters(UWorld* World, const FVector& Eye) const
{
    if (!Collection || !World) return;
    UMaterialParameterCollectionInstance* Parameters = World->GetParameterCollectionInstance(Collection.Get());
    if (!Parameters) return;
    static const FName Settings(TEXT("LightingLodSettings")), Peaks(TEXT("LightingLodPeaks"));
    static const FName EyeHigh(TEXT("LightingLodEyeHigh")), EyeLow(TEXT("LightingLodEyeLow"));
    static const FName CacheMin(TEXT("LightingLodCacheMin")), CacheWrap(TEXT("LightingLodCacheWrap"));
    const float Energy = CVarFill.GetValueOnGameThread() != 0 ? FMath::Max(0.0f, CVarEnergy.GetValueOnGameThread()) * BridgeQuality::BlockLightScale() : 0.0f;
    const bool bRasterFloodfillHandoff = bEnabled && (Mode == 0) &&
        BridgeRaster::IsPureRasterActive() && BridgeRaster::IsFloodfillEnabled();
    const int32 FloodfillWindow = BridgeRaster::FloodfillSize();
    const float HandoffCode = bRasterFloodfillHandoff ? (FloodfillWindow <= 64 ? 3.0f : 2.0f) : (bEnabled ? 1.0f : 0.0f);
    const float HandoffCenter = bRasterFloodfillHandoff ? (FloodfillWindow <= 64 ? 26.0f : 52.0f) : 0.0f;
    Parameters->SetVectorParameterValue(Settings, FLinearColor(HandoffCode, Distances.Y, Distances.Z, Energy));
    Parameters->SetVectorParameterValue(Peaks, FLinearColor(FMath::Max(0.0f, CVarSmallPeak.GetValueOnGameThread()),
        FMath::Max(0.0f, CVarFullPeak.GetValueOnGameThread()), bEnabled && CVarClamping.GetValueOnGameThread() != 0 ? 1.0f : 0.0f, HandoffCenter));
    if (!bEnabled) return;

    const FVector Location = BridgeWire::ToUnreal(Eye.X, Eye.Y, Eye.Z) * BridgeWire::BlockSize;
    const FVector High = FVector(FVector3f(Location));
    Parameters->SetVectorParameterValue(EyeHigh, ToParameter(High));
    Parameters->SetVectorParameterValue(EyeLow, ToParameter(Location - High));
    Parameters->SetVectorParameterValue(CacheMin, ToParameter(FVector(WindowMin * ProbeEdge) - Eye, bHasWindow && Volume ? 1.0f : 0.0f));
    Parameters->SetVectorParameterValue(CacheWrap, ToParameter(FVector(WindowMin & (TextureEdge - 1)), TextureEdge));
}

void FBridgeLightingLod::Reset(UWorld* World)
{
    for (auto& Pair : ActiveClusters) RecycleCluster(Pair.Value);
    ActiveClusters.Reset();
    Sources.Reset();
    Barriers.Reset();
    SectionSky.Reset();
    Clusters.Reset();
    Receivers.Reset();
    ReceiversBySource.Reset();
    CoverageSources.Reset();
    DirtyTint.Reset();
    SourceBuckets.Reset();
    TintBuckets.Reset();
    DirtyTintBuckets.Reset();
    Boundary = {};
    WindowPhase = EWindowPhase::Idle;
    Pixels.Reset();
    for (FIntRect& Slice : DirtySlices) Slice = FIntRect(TextureEdge, TextureEdge, 0, 0);
    Volume.Reset();
    bHasWindow = false;
    bEnabled = false;
    bCheckSafety = false;
    bLastClusterMegaLights = false;
    bAllowClusterLights = false;
    LastClusterMegaSourceRadius = -1.0f;
    MiddleWeight = 0.0f;
    CoverageSeconds = 0.0f;
    NextSelection = 0.0;
    NearDemand = 0;
    TotalBudget = 0;
    PublishParameters(World, FVector::ZeroVector);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeLightingWindowTest, "MinecraftUEViewer.NearBridge.IndexedLightingWindow",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeLightingWindowTest::RunTest(const FString& Parameters)
{
    using FLighting = FBridgeLightingLod;
    FLighting Lighting;
    FLighting Packed;
    TMap<FIntVector, float> NearPower;
    FLighting::AccumulateNearPower(NearPower, {FIntVector(-1, 0, -1), 0, 0, 0.f}, 100.f);
    TestTrue(TEXT("Zero emitted power adds no coverage"), NearPower.IsEmpty());
    FLighting::AccumulateNearPower(NearPower, {FIntVector(-1, 0, -1), 0, 0, 150.f}, 100.f);
    TestEqual(TEXT("Unmerged light preserves uncapped near ratio"), NearPower.FindRef(FIntVector(-1, 0, -1)), 1.5f);
    // A 2x2 merged light crosses both negative coordinate cell boundaries.
    FLighting::AccumulateNearPower(NearPower, {FIntVector(-1, 0, -1), 2, 2, 200.f}, 100.f);
    TestEqual(TEXT("Merged cap and cell split preserves previous single-light power"),
        NearPower.FindRef(FIntVector(-1, 0, -1)), 2.5f);
    TestEqual(TEXT("Merged coverage across four cells"), NearPower.Num(), 4);
    TestEqual(TEXT("Merged capped share to adjacent cell"), NearPower.FindRef(FIntVector(0, 0, 0)), 1.f);
    TSet<FIntVector> ExpectedDirty;
    const FLighting::FCellBox Clip{FIntVector(-7, -6, -5), FIntVector(9, 8, 7)};
    for (FIntVector Source : {FIntVector(-4, -3, -2), FIntVector(-2, -1, 0), FIntVector(7, 6, 5), FIntVector(2, 2, 2)})
    {
        Packed.QueueIndexedTint(Source, Clip);
        Packed.QueueIndexedTint(Source, Clip);
        for (int32 Z = -TintReach; Z <= TintReach; ++Z)
        for (int32 Y = -TintReach; Y <= TintReach; ++Y)
        for (int32 X = -TintReach; X <= TintReach; ++X)
        {
            const FIntVector Cell = Source + FIntVector(X, Y, Z);
            if (Clip.Contains(Cell)) ExpectedDirty.Add(Cell);
        }
    }
    TestEqual(TEXT("Overlapping emitter cubes have no extra receivers"), Packed.DirtyTint.Num(), ExpectedDirty.Num());
    for (const FIntVector& At : ExpectedDirty)
    {
        if (!Packed.DirtyTint.Contains(At)) AddError(TEXT("Missing clipped receiver"));
        Packed.EraseIndexedTint(At);
    }
    TestTrue(TEXT("Retirement releases all bucket bits"), Packed.DirtyTintBuckets.IsEmpty() && Packed.TintBuckets.IsEmpty());
    Packed.QueueIndexedTint(FIntVector::ZeroValue, Clip);
    TestTrue(TEXT("Previously retired cells can be dirtied again"), Packed.DirtyTint.Contains(FIntVector::ZeroValue));

    const FIntVector Origin(-64);
    TestEqual(TEXT("Crossing one probe past the chunk boundary leaves the window stable"),
        FLighting::SelectWindowMin(FVector(17, 0, 0), Origin, true), Origin);
    TestEqual(TEXT("After hysteresis the window advances along only the moved axis"),
        FLighting::SelectWindowMin(FVector(21, -1, 0), Origin, true), Origin + FIntVector(4, 0, 0));
    TestEqual(TEXT("Movement back over the boundary does not immediately reverse the migration"),
        FLighting::SelectWindowMin(FVector(15, 0, 0), Origin + FIntVector(4, 0, 0), true),
        Origin + FIntVector(4, 0, 0));

    FLighting::FBoundaryCursor Cursor;
    const FLighting::FCellBox Whole{{-5, -4, -3}, {5, 4, 3}};
    const FLighting::FCellBox Overlap{{-3, -6, -1}, {6, 2, 4}};
    TMap<FIntVector, uint64> Occupied;
    TSet<FIntVector> Expected;
    for (int32 Z = Whole.Min.Z; Z < Whole.Max.Z; ++Z)
    for (int32 Y = Whole.Min.Y; Y < Whole.Max.Y; ++Y)
    for (int32 X = Whole.Min.X; X < Whole.Max.X; ++X)
    {
        const FIntVector Cell(X, Y, Z);
        FLighting::SetBucketCell(Occupied, Cell, true);
        if (!Overlap.Contains(Cell)) Expected.Add(Cell);
    }
    Cursor.Begin(Whole, Overlap, 0);
    FIntVector Cell;
    TestFalse(TEXT("When the time slice expires the cursor pauses"), Cursor.Next(Occupied, 0.0, Cell));
    while (Cursor.Next(Occupied, TNumericLimits<double>::Max(), Cell))
    {
        TestEqual(TEXT("Each exiting cell appears exactly once"), Expected.Remove(Cell), 1);
    }
    TestTrue(TEXT("All exiting cells were visited"), Expected.IsEmpty());

    const FIntVector Leaving(-64, 0, 0), Retained(-60, 0, 0), Incoming(64, 0, 0);
    Lighting.Pixels.Init(EmptyTint, FMath::Cube(FLighting::TextureEdge));
    Lighting.bHasWindow = true;
    Lighting.WindowMin = Origin;
    for (FIntVector At : {Leaving, Retained})
    {
        Lighting.Receivers.Add(At, {At, FColor::White, 1.0f});
        Lighting.ReceiversBySource.Add(At, At);
        FLighting::SetBucketCell(Lighting.TintBuckets, At, true);
        Lighting.WriteCell(At, FColor::White);
    }
    Lighting.Sources.Add(Incoming);
    FLighting::SetBucketCell(Lighting.SourceBuckets, Incoming, true);
    Lighting.Sources.Add(Incoming + FIntVector(1, 0, 0));
    FLighting::SetBucketCell(Lighting.SourceBuckets, Incoming + FIntVector(1, 0, 0), true);
    TArray<FIntVector> QueriedSources;
    Lighting.VisitIndexedSources({Incoming, Incoming + FIntVector(1)},
        [&QueriedSources](const FIntVector& Source, const FLighting::FSourceBin&) { QueriedSources.Add(Source); });
    TestTrue(TEXT("An occupied bucket returns exactly the requested emitter cells"),
        QueriedSources.Num() == 1 && QueriedSources[0] == Incoming);
    for (int32 Step = 0; Step < 128; ++Step)
    {
        Lighting.MoveIndexedWindow(FVector(21, 0, 0));
        if (Lighting.WindowPhase == FLighting::EWindowPhase::Idle) break;
    }
    TestTrue(TEXT("Sliding the ring removes the outgoing receiver"), !Lighting.Receivers.Contains(Leaving));
    TestTrue(TEXT("Overlapping receivers retain their coverage"), Lighting.Receivers.Contains(Retained));
    TestTrue(TEXT("The entering boundary is scheduled from the source index"), Lighting.DirtyTint.Contains(Incoming));
    TestEqual(TEXT("The aliased entering texel is clear before tint evaluation"), Lighting.Pixels[64], EmptyTint);
    return !HasAnyErrors();
}
#endif
