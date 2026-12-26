#include "BridgeWaterGrid.h"

#include "BridgeViewer.h"
#include "Engine/Texture2D.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
    constexpr int32 WaterGridSize = 256;
    constexpr int32 ShoreLimit = 15;
    constexpr int32 FetchLimit = 32;
    constexpr uint32 Known = 1u << 26;
    constexpr uint32 Present = 1u << 27;
    constexpr uint32 Sky = 1u << 28;
    constexpr uint32 Ice = 1u << 29;
    constexpr uint32 Obstacle = 1u << 30;
    constexpr uint32 HeightMask = (1u << 17) - 1;
    const FIntPoint Neighbors[] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};

    bool HasWater(uint32 Cell)
    {
        return (Cell & (Known | Present)) == (Known | Present);
    }

    int32 FixedHeight(uint32 Cell)
    {
        return (Cell & 2047) * 64 + ((Cell & HeightMask) >> 11);
    }

    bool SameLayer(uint32 A, uint32 B)
    {
        return HasWater(B) && FMath::Abs(FixedHeight(A) - FixedHeight(B)) <= 35;
    }

    void Upload(UTexture2D& Texture, const FIntRect& Rect, TArray<FColor>&& Colors)
    {
        auto* Pixels = new TArray<FColor>(MoveTemp(Colors));
        auto* Region = new FUpdateTextureRegion2D(Rect.Min.X, Rect.Min.Y, 0, 0, Rect.Width(), Rect.Height());
        Texture.UpdateTextureRegions(0, 1, Region, Rect.Width() * sizeof(FColor), sizeof(FColor),
            reinterpret_cast<uint8*>(Pixels->GetData()),
            [Pixels](uint8*, const FUpdateTextureRegion2D* Updated)
            {
                delete Pixels;
                delete Updated;
            });
    }

    FIntRect Intersection(const FIntRect& A, const FIntRect& B)
    {
        return FIntRect(FIntPoint(FMath::Max(A.Min.X, B.Min.X), FMath::Max(A.Min.Y, B.Min.Y)),
            FIntPoint(FMath::Min(A.Max.X, B.Max.X), FMath::Min(A.Max.Y, B.Max.Y)));
    }

    FIntRect Expanded(const FIntRect& Rect, int32 Radius)
    {
        const FIntPoint Pad(Radius, Radius);
        return FIntRect(Rect.Min - Pad, Rect.Max + Pad);
    }

    // The Chebyshev metric is a conservative lower bound to the Euclidean clearance.
    // The caller also subtracts the half-cell extent and the interpolation error.
    void PropagateClearance(TArray<uint8>& Distance, int32 Width, int32 Height)
    {
        for (int32 Pass = 0; Pass < 2; ++Pass)
        {
            const int32 Step = Pass == 0 ? 1 : -1;
            const int32 FirstColumn = Pass == 0 ? 0 : Width - 1;
            const int32 EndColumn = Pass == 0 ? Width : -1;
            const int32 FirstRow = Pass == 0 ? 0 : Height - 1;
            const int32 EndRow = Pass == 0 ? Height : -1;
            for (int32 Y = FirstRow; Y != EndRow; Y += Step)
            {
                uint8* Row = Distance.GetData() + Y * Width;
                const uint8* Previous = Y == FirstRow ? nullptr : Row - Step * Width;
                for (int32 X = FirstColumn; X != EndColumn; X += Step)
                {
                    uint8& Here = Row[X];
                    if (Here == 0) continue;
                    const bool bBefore = X != FirstColumn;
                    if (bBefore) Here = FMath::Min(Here, uint8(Row[X - Step] + 1));
                    if (!Previous) continue;
                    Here = FMath::Min(Here, uint8(Previous[X] + 1));
                    if (bBefore) Here = FMath::Min(Here, uint8(Previous[X - Step] + 1));
                    if (X + Step != EndColumn) Here = FMath::Min(Here, uint8(Previous[X + Step] + 1));
                }
            }
        }
    }

    // A shifted window writes straight into the next complete CPU image. An
    // ordinary dirty update writes tightly packed, independent upload arrays.
    constexpr int32 FetchX(int32 Step) { return (Step * 42 + 50) / 100; }

    void BuildWaterFields(const TMap<FIntPoint, TArray<uint32>>& Chunks,
        const FIntRect& RawUpload, const FIntRect& Field, BridgeWaterGrid::FWorkspace& Scratch,
        BridgeWaterGrid::FPixels& Result, const FIntRect* Window = nullptr,
        bool bDirectedFetch = true)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_BuildWaterFields);
        const FIntRect& RawLayout = Window ? *Window : RawUpload;
        const FIntRect& FieldLayout = Window ? *Window : Field;
        if (!Window)
        {
            Result.Raw.SetNumUninitialized(FMath::Max(0, RawUpload.Width()) * FMath::Max(0, RawUpload.Height()));
            Result.Field.SetNumUninitialized(Field.Area());
            Result.Surface.SetNumUninitialized(Field.Area());
        }
        // Only the upwind ray needs the full fetch distance. Shore seeds
        // propagate at most 14 cells and read one neighbour. Clearance (8)
        // and ice (3) stop sooner. Keep a guard cell around the seed area.
        constexpr int32 LocalPad = ShoreLimit + 1;
        static_assert(FetchX(FetchLimit) <= LocalPad && LocalPad >= 10);
        const FIntRect Work = bDirectedFetch
            ? FIntRect(Field.Min - FIntPoint(LocalPad, FetchLimit + 1), Field.Max + FIntPoint(LocalPad, LocalPad))
            : Expanded(Field, FetchLimit + 1);
        const int32 WorkWidth = Work.Width();
        const auto WorkIndex = [&](FIntPoint P)
        {
            return (P.Y - Work.Min.Y) * WorkWidth + (P.X - Work.Min.X);
        };
        auto& Cells = Scratch.Cells;
        auto& Shore = Scratch.Shore;
        auto& Clearance = Scratch.Clearance;
        auto& IceDistance = Scratch.IceDistance;
        auto& Queue = Scratch.Queue;
        auto& IceQueue = Scratch.IceQueue;
        Queue.Reset();
        IceQueue.Reset();
        Cells.Reset();
        Cells.SetNumZeroed(Work.Area());
        // TArray::Init calls Empty(Number), which resizes the allocation each
        // time a narrow edge patch follows a full-window rebuild.
        const auto Fill = [Count = Work.Area()](TArray<uint8>& Bytes, uint8 Value)
        {
            Bytes.SetNumUninitialized(Count, EAllowShrinking::No);
            FMemory::Memset(Bytes.GetData(), Value, Count);
        };
        Fill(Shore, ShoreLimit * 2);
        Fill(Clearance, 0);
        Fill(IceDistance, 4);
        // Snapshot overlapping chunk spans once. Both the raw upload and the derived
        // fields then reuse the same values without a hash lookup per cell.
        for (int32 ChunkZ = Work.Min.Y >> 4; ChunkZ <= ((Work.Max.Y - 1) >> 4); ++ChunkZ)
        {
            for (int32 ChunkX = Work.Min.X >> 4; ChunkX <= ((Work.Max.X - 1) >> 4); ++ChunkX)
            {
                const TArray<uint32>* Chunk = Chunks.Find(FIntPoint(ChunkX, ChunkZ));
                if (!Chunk) continue;
                const FIntPoint ChunkMin(ChunkX * 16, ChunkZ * 16);
                const FIntRect Span = Intersection(Work, FIntRect(ChunkMin, ChunkMin + FIntPoint(16, 16)));
                for (int32 Z = Span.Min.Y; Z < Span.Max.Y; ++Z)
                {
                    const int32 Source = (Z - ChunkMin.Y) * 16 + (Span.Min.X - ChunkMin.X);
                    FMemory::Memcpy(Cells.GetData() + WorkIndex(FIntPoint(Span.Min.X, Z)),
                        Chunk->GetData() + Source, Span.Width() * sizeof(uint32));
                }
            }
        }
        if (RawUpload.Width() > 0 && RawUpload.Height() > 0)
        {
            for (int32 Z = RawUpload.Min.Y; Z < RawUpload.Max.Y; ++Z)
            {
                FColor* Raw = Result.Raw.GetData() + (Z - RawLayout.Min.Y) * RawLayout.Width() + (RawUpload.Min.X - RawLayout.Min.X);
                for (int32 X = RawUpload.Min.X; X < RawUpload.Max.X; ++X)
                {
                    const uint32 Cell = Cells[WorkIndex(FIntPoint(X, Z))];
                    *Raw++ = FColor(uint8(Cell), uint8(Cell >> 8), uint8(Cell >> 16), uint8(Cell >> 24));
                }
            }
        }
        for (int32 Z = Work.Min.Y + 1; Z < Work.Max.Y - 1; ++Z)
        {
            for (int32 X = Work.Min.X + 1; X < Work.Max.X - 1; ++X)
            {
                const FIntPoint P(X, Z);
                const int32 Index = WorkIndex(P);
                const uint32 Cell = Cells[Index];
                if (!HasWater(Cell)) continue;
                bool bOpenSurface = (Cell & (Sky | Ice | Obstacle)) == Sky && ((Cell >> 17) & 31u) >= 2;
                if (Cell & Ice)
                {
                    IceDistance[Index] = 0;
                    IceQueue.Add(P);
                }
                for (const FIntPoint Step : Neighbors)
                {
                    const uint32 N = Cells[WorkIndex(P + Step)];
                    bOpenSurface &= HasWater(N) && FMath::Abs(FixedHeight(Cell) - FixedHeight(N)) <= 1;
                    if (Shore[Index] != 1 && (N & Known) && !SameLayer(Cell, N))
                    {
                        Shore[Index] = 1; // Cell centre is half a block from this shore.
                        Queue.Add(P);
                    }
                }
                Clearance[Index] = bOpenSurface ? 8 : 0;
            }
        }
        PropagateClearance(Clearance, WorkWidth, Work.Height());
        for (int32 I = 0; I < Queue.Num(); ++I)
        {
            const FIntPoint P = Queue[I];
            const int32 From = WorkIndex(P);
            const uint8 NextDistance = Shore[From] + 2;
            if (NextDistance >= ShoreLimit * 2) continue;
            for (const FIntPoint Step : Neighbors)
            {
                const FIntPoint N = P + Step;
                if (!Work.Contains(N)) continue;
                const int32 To = WorkIndex(N);
                if (NextDistance < Shore[To] && SameLayer(Cells[From], Cells[To]))
                {
                    Shore[To] = NextDistance;
                    Queue.Add(N);
                }
            }
        }

        for (int32 I = 0; I < IceQueue.Num(); ++I)
        {
            const FIntPoint P = IceQueue[I];
            const int32 From = WorkIndex(P);
            const uint8 NextDistance = IceDistance[From] + 1;
            if (NextDistance >= 4) continue;
            for (const FIntPoint Step : Neighbors)
            {
                const FIntPoint N = P + Step;
                if (!Work.Contains(N)) continue;
                const int32 To = WorkIndex(N);
                if (NextDistance < IceDistance[To] && SameLayer(Cells[From], Cells[To]))
                {
                    IceDistance[To] = NextDistance;
                    IceQueue.Add(N);
                }
            }
        }

        // Wind heading is shared with PushEnvironmentMaterialParameters, in UE axes (1, 0.42).
        // Fetch marches in the opposite direction, in Minecraft axes (+0.42, -1).
        int32 FetchOffsets[FetchLimit];
        for (int32 I = 1; I <= FetchLimit; ++I)
        {
            FetchOffsets[I - 1] = FetchX(I) - I * WorkWidth;
        }
        for (int32 Z = Field.Min.Y; Z < Field.Max.Y; ++Z)
        {
            int32 Out = (Z - FieldLayout.Min.Y) * FieldLayout.Width() + Field.Min.X - FieldLayout.Min.X;
            for (int32 X = Field.Min.X; X < Field.Max.X; ++X)
            {
                const FIntPoint P(X, Z);
                const int32 From = WorkIndex(P);
                const uint32 Cell = Cells[From];
                if (!HasWater(Cell))
                {
                    Result.Field[Out] = FColor(0, 0, 0, 0);
                    Result.Surface[Out++] = FColor(0, 0, 0, 0);
                    continue;
                }
                int32 Fetch = 0;
                const int32 CellHeight = FixedHeight(Cell);
                for (const int32 Offset : FetchOffsets)
                {
                    const uint32 N = Cells[From + Offset];
                    if (!HasWater(N) || (N & Obstacle) || FMath::Abs(CellHeight - FixedHeight(N)) > 35)
                    {
                        break;
                    }
                    ++Fetch;
                }
                bool bRaisedLip = false;
                if (Shore[From] <= 4 && ((Cell >> 17) & 31u) > 1)
                {
                    // Includes the source between four spreading arms even if its cardinal neighbours
                    // are at nearly the same height. Compare only known water surfaces in this fallback.
                    for (int32 DZ = -1; DZ <= 1 && !bRaisedLip; ++DZ)
                        for (int32 DX = -1; DX <= 1; ++DX)
                        {
                            const uint32 N = Cells[WorkIndex(P + FIntPoint(DX, DZ))];
                            if (HasWater(N) && FixedHeight(Cell) - FixedHeight(N) >= 64)
                            {
                                bRaisedLip = true;
                                break;
                            }
                        }
                }
                const uint8 IceWeight = uint8((4 - IceDistance[From]) * 127 / 4);
                const int32 ShoreU8 = Shore[From] * 8;
                const int32 FetchU8 = FMath::Min(255, Fetch * 8);
                Result.Field[Out] = FColor(ShoreU8, FetchU8, Clearance[From] * 16, (bRaisedLip ? 128 : 0) | IceWeight);
                // This texture stores independent filterable values. The raw column and ice/lip flags stay exact.
                const uint8 DepthU8 = uint8(FMath::Min(8u, (Cell >> 17) & 31u) * 31u);
                Result.Surface[Out++] = FColor(ShoreU8, FetchU8, DepthU8, (Cell & Sky) ? 255 : 0);
            }
        }
    }

    bool IsNonEmpty(const FIntRect& Rect)
    {
        return Rect.Width() > 0 && Rect.Height() > 0;
    }

    void CopyGridRect(const TArray<FColor>& Source, const FIntRect& SourceRect,
        TArray<FColor>& Destination, const FIntRect& DestinationRect, const FIntRect& Rect)
    {
        check(IsNonEmpty(Rect));
        for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
        {
            const int32 From = (Y - SourceRect.Min.Y) * SourceRect.Width() + Rect.Min.X - SourceRect.Min.X;
            const int32 To = (Y - DestinationRect.Min.Y) * DestinationRect.Width() + Rect.Min.X - DestinationRect.Min.X;
            FMemory::Memcpy(Destination.GetData() + To, Source.GetData() + From, Rect.Width() * sizeof(FColor));
        }
    }

    void AddNonEmpty(TArray<FIntRect, TInlineAllocator<5>>& Regions, const FIntRect& Rect)
    {
        if (IsNonEmpty(Rect)) Regions.Add(Rect);
    }

    TOptional<FIntRect> DirtyWaterBounds(const TSet<FIntPoint>& Chunks, const FIntRect* Domain)
    {
        TOptional<FIntRect> Bounds;
        for (FIntPoint Chunk : Chunks)
        {
            const FIntPoint Min = Chunk * 16;
            const FIntPoint Max = Min + FIntPoint(16, 16);
            const FIntRect Raw(Min, Max);
            if (Domain && !IsNonEmpty(Intersection(*Domain, Raw))) continue;
            if (!Bounds) Bounds = Raw;
            else
            {
                Bounds->Min = Bounds->Min.ComponentMin(Min);
                Bounds->Max = Bounds->Max.ComponentMax(Max);
            }
        }
        return Bounds;
    }

    int32 UploadChanged(UTexture2D& Texture, const TArray<FColor>& Previous,
        const TArray<FColor>& Current, FIntPoint Size)
    {
        const FIntRect Rect = BridgeWaterGrid::ChangedBounds(Previous, Current, Size);
        if (!IsNonEmpty(Rect)) return 0;
        TArray<FColor> Snapshot;
        Snapshot.SetNumUninitialized(Rect.Area());
        CopyGridRect(Current, FIntRect(FIntPoint::ZeroValue, Size), Snapshot, Rect, Rect);
        Upload(Texture, Rect, MoveTemp(Snapshot));
        return Rect.Area();
    }
}

FIntRect BridgeWaterGrid::ChangedBounds(const TArray<FColor>& Previous, const TArray<FColor>& Current, FIntPoint Size)
{
    check(Current.Num() == Size.X * Size.Y);
    if (Previous.Num() != Current.Num()) return FIntRect(FIntPoint::ZeroValue, Size);
    // Compare physical texels, not world cells. A shifted world overlap still
    // moves across the texture because the shaders use window-relative UVs.
    int32 Left = Size.X, Right = 0, Top = Size.Y, Bottom = 0;
    for (int32 Y = 0; Y < Size.Y; ++Y)
    {
        const FColor* Before = Previous.GetData() + Y * Size.X;
        const FColor* After = Current.GetData() + Y * Size.X;
        if (FMemory::Memcmp(Before, After, Size.X * sizeof(FColor)) == 0) continue;
        Top = FMath::Min(Top, Y);
        Bottom = Y + 1;
        int32 X = 0;
        while (X < Left && Before[X] == After[X]) ++X;
        Left = X;
        X = Size.X;
        while (X > Right && Before[X - 1] == After[X - 1]) --X;
        Right = X;
    }
    return Bottom > Top ? FIntRect(Left, Top, Right, Bottom) : FIntRect(0, 0, 0, 0);
}

bool BridgeWaterGrid::ShadowLayerPatchChanged(TConstArrayView<FColor> Previous, FIntPoint Size,
    TConstArrayView<FColor> Patch, const FIntRect& Rect)
{
    if (Patch.IsEmpty()) return false;
    check(Patch.Num() == Rect.Area());
    if (Previous.Num() != Size.X * Size.Y) return true;
    // McWaterSunLayer only tests Known/Present, height, depth and the deep flag.
    // Sky, ice, and obstacles still reach the main water texture and its other consumers.
    const auto Layer = [](FColor Cell) -> uint32
    {
        return (Cell.A & 12) == 12
            ? (uint32(Cell.A & 140) << 24) | (uint32(Cell.B & 63) << 16) | (uint32(Cell.G) << 8) | Cell.R
            : 0u;
    };
    for (int32 Y = 0; Y < Rect.Height(); ++Y)
    {
        const FColor* A = Previous.GetData() + (Rect.Min.Y + Y) * Size.X + Rect.Min.X;
        const FColor* B = Patch.GetData() + Y * Rect.Width();
        if (FMemory::Memcmp(A, B, Rect.Width() * sizeof(FColor)) == 0) continue;
        for (int32 X = 0; X < Rect.Width(); ++X)
        {
            if (Layer(A[X]) != Layer(B[X])) return true;
        }
    }
    return false;
}

void BridgeWaterGrid::MoveWindow(const TMap<FIntPoint, TArray<uint32>>& Chunks, FCache& Cache,
    const FIntRect& OldWindow, const FIntRect& Window, const TOptional<FIntRect>& Dirty)
{
    FPixels& Next = Cache.Next;
    const FPixels& Previous = Cache.Current;
    const int32 Area = Window.Area();
    Next.Raw.SetNumUninitialized(Area, EAllowShrinking::No);
    Next.Field.SetNumUninitialized(Area, EAllowShrinking::No);
    Next.Surface.SetNumUninitialized(Area, EAllowShrinking::No);
    const FIntRect Shared = Intersection(OldWindow, Window);
    if (IsNonEmpty(Shared) && Previous.Raw.Num() == OldWindow.Area() && Previous.Field.Num() == OldWindow.Area() &&
        Previous.Surface.Num() == OldWindow.Area())
    {
        TArray<FIntRect, TInlineAllocator<5>> Patches;
        AddNonEmpty(Patches, FIntRect(Window.Min, FIntPoint(Window.Max.X, Shared.Min.Y)));
        AddNonEmpty(Patches, FIntRect(FIntPoint(Window.Min.X, Shared.Max.Y), Window.Max));
        AddNonEmpty(Patches, FIntRect(FIntPoint(Window.Min.X, Shared.Min.Y), FIntPoint(Shared.Min.X, Shared.Max.Y)));
        AddNonEmpty(Patches, FIntRect(FIntPoint(Shared.Max.X, Shared.Min.Y), FIntPoint(Window.Max.X, Shared.Max.Y)));
        if (Dirty) AddNonEmpty(Patches, Intersection(Expanded(*Dirty, FetchLimit), Shared));
        int32 PatchedPixels = 0;
        for (const FIntRect& Rect : Patches) PatchedPixels += Rect.Area();
        if (PatchedPixels <= Area / 2)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ShiftWaterFields);
            CopyGridRect(Previous.Raw, OldWindow, Next.Raw, Window, Shared);
            CopyGridRect(Previous.Field, OldWindow, Next.Field, Window, Shared);
            CopyGridRect(Previous.Surface, OldWindow, Next.Surface, Window, Shared);
            for (const FIntRect& Rect : Patches)
            {
                BuildWaterFields(Chunks, Rect, Rect, Cache.Work, Next, &Window);
            }
            return;
        }
    }
    BuildWaterFields(Chunks, Window, Window, Cache.Work, Next, &Window);
}

void ABridgeViewer::InitializeWaterGrid()
{
    for (auto* Target : {&WaterGridTexture, &WaterFieldTexture, &WaterSurfaceTexture})
    {
        *Target = UTexture2D::CreateTransient(WaterGridSize, WaterGridSize, PF_B8G8R8A8);
        if (UTexture2D* Texture = Target->Get())
        {
            Texture->SRGB = false;
            Texture->Filter = TF_Nearest;
            Texture->AddressX = TA_Clamp;
            Texture->AddressY = TA_Clamp;
            Texture->NeverStream = true;
            Texture->UpdateResource();
        }
    }
}

void ABridgeViewer::ResetWaterGrid()
{
    ChunkWaterData.Reset();
    DirtyWaterChunks.Reset();
    bWaterGridReady = false;
    WaterGridCache = {};
    ++WaterGridRevision;
    ++WaterShadowGridRevision;
    WaterGridOrigin = FIntPoint::ZeroValue;
}

bool ABridgeViewer::ApplyChunkWaterGrid(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != ChunkWaterGridBytes) return false;
    const uint32 Scene = Reader.U32();
    const int32 X = Reader.I32();
    const int32 Z = Reader.I32();
    if (Scene != SceneSerial || Height == 0 || X < -MaxChunkCoordinate || X > MaxChunkCoordinate ||
        Z < -MaxChunkCoordinate || Z > MaxChunkCoordinate) return false;

    TArray<uint32> Cells;
    Cells.SetNumUninitialized(256);
    for (uint32& Cell : Cells)
    {
        Cell = Reader.U32();
        if ((!HasWater(Cell) && Cell != 0 && Cell != Known) ||
            (HasWater(Cell) && (FixedHeight(Cell) > Height * 64 || ((Cell >> 17) & 31) == 0)))
        {
            return false;
        }
    }
    const FIntPoint Chunk(X, Z);
    const TArray<uint32>* Previous = ChunkWaterData.Find(Chunk);
    if (!Previous && ChunkWaterData.Num() >= MaxChunks) return false;
    if (Previous && *Previous == Cells) return true;
    if (!Cells.ContainsByPredicate([](uint32 Cell) { return Cell != 0; }))
    {
        if (ChunkWaterData.Remove(Chunk)) DirtyWaterChunks.Add(Chunk);
        return true;
    }
    ChunkWaterData.Add(Chunk, MoveTemp(Cells));
    DirtyWaterChunks.Add(Chunk);
    return true;
}

uint32 ABridgeViewer::WaterColumn(FIntPoint Block) const
{
    const auto* Cells = ChunkWaterData.Find(FIntPoint(Block.X >> 4, Block.Y >> 4));
    return Cells ? (*Cells)[(Block.Y & 15) * 16 + (Block.X & 15)] : 0;
}

void ABridgeViewer::UpdateWaterGrid()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftWaterGridUpdate);
    if (!WaterGridTexture || !WaterFieldTexture || !WaterSurfaceTexture || CameraFrames == 0) return;
    if (!WaterGridTexture->GetResource() || !WaterFieldTexture->GetResource() || !WaterSurfaceTexture->GetResource())
    {
        // UpdateTextureRegions cannot enqueue without a resource. Do not
        // advance the CPU baseline before all three textures can be updated.
        bWaterGridReady = false;
        WaterGridCache.Reset();
        return;
    }
    const FIntPoint Center(FMath::FloorToInt(CameraPositionMC.X / 16.0), FMath::FloorToInt(CameraPositionMC.Z / 16.0));
    const FIntPoint Origin = (Center - FIntPoint(8, 8)) * 16;
    const FIntRect Window(Origin, Origin + FIntPoint(WaterGridSize, WaterGridSize));
    const bool bMoved = !bWaterGridReady || Origin != WaterGridOrigin;
    const FIntRect OldWindow(WaterGridOrigin, WaterGridOrigin + FIntPoint(WaterGridSize, WaterGridSize));
    if (!bMoved && DirtyWaterChunks.IsEmpty()) return;
    if (bMoved && ChunkWaterData.IsEmpty())
    {
        bWaterGridReady = false;
        WaterGridCache.Reset();
        DirtyWaterChunks.Reset();
        return;
    }

    const FIntRect Influence = Expanded(Window, FetchLimit);
    const TOptional<FIntRect> Dirty = DirtyWaterBounds(DirtyWaterChunks, bOptimizeNearBridge ? &Influence : nullptr);
    if (!bMoved && !Dirty)
    {
        DirtyWaterChunks.Reset();
        return;
    }
    if (bMoved)
    {
        for (auto It = ChunkWaterData.CreateIterator(); It; ++It)
        {
            const FIntPoint Delta = It.Key() - Center;
            if (FMath::Max(FMath::Abs(Delta.X), FMath::Abs(Delta.Y)) > 12) It.RemoveCurrent();
        }
    }
    DirtyWaterChunks.Reset();
    WaterGridOrigin = Origin;
    bWaterGridReady = true;
    ++WaterGridRevision;

    const FIntRect Raw = bMoved ? Window : *Dirty;
    const FIntRect Field = Intersection(Expanded(Raw, FetchLimit), Window);
    if (!IsNonEmpty(Field)) return;
    const FIntRect RawUpload = Intersection(Raw, Window);
    if (bMoved) ++WaterShadowGridRevision;
    if (bOptimizeNearBridge && bMoved)
    {
        BridgeWaterGrid::MoveWindow(ChunkWaterData, WaterGridCache, OldWindow, Window, Dirty);
        const auto& Previous = WaterGridCache.Current;
        const auto& Next = WaterGridCache.Next;
        const int32 RawPixels = UploadChanged(*WaterGridTexture, Previous.Raw, Next.Raw, Window.Size());
        const int32 FieldPixels = UploadChanged(*WaterFieldTexture, Previous.Field, Next.Field, Window.Size());
        const int32 SurfacePixels = UploadChanged(*WaterSurfaceTexture, Previous.Surface, Next.Surface, Window.Size());
        Swap(WaterGridCache.Current, WaterGridCache.Next);
        UE_CLOG(bTrace, LogTemp, VeryVerbose, TEXT("WaterGrid moved scene=%u raw=%d field=%d surface=%d uploadedBytes=%d"),
            SceneSerial, RawPixels, FieldPixels, SurfacePixels, (RawPixels + FieldPixels + SurfacePixels) * 4);
        return;
    }

    BridgeWaterGrid::FPixels Pixels;
    BuildWaterFields(ChunkWaterData, RawUpload, Field, WaterGridCache.Work, Pixels);
    const FIntRect RawTextureRect(RawUpload.Min - Origin, RawUpload.Max - Origin);
    if (!bMoved && !Pixels.Raw.IsEmpty() && (!bOptimizeNearBridge ||
        BridgeWaterGrid::ShadowLayerPatchChanged(WaterGridCache.Current.Raw, Window.Size(), Pixels.Raw, RawTextureRect)))
    {
        ++WaterShadowGridRevision;
    }
    if (bOptimizeNearBridge)
    {
        auto& Current = WaterGridCache.Current;
        if (!Pixels.Raw.IsEmpty()) CopyGridRect(Pixels.Raw, RawUpload, Current.Raw, Window, RawUpload);
        CopyGridRect(Pixels.Field, Field, Current.Field, Window, Field);
        CopyGridRect(Pixels.Surface, Field, Current.Surface, Window, Field);
    }
    if (!Pixels.Raw.IsEmpty())
        Upload(*WaterGridTexture, RawTextureRect, MoveTemp(Pixels.Raw));
    const FIntRect SurfaceUpload(Field.Min - Origin, Field.Max - Origin);
    Upload(*WaterFieldTexture, SurfaceUpload, MoveTemp(Pixels.Field));
    Upload(*WaterSurfaceTexture, SurfaceUpload, MoveTemp(Pixels.Surface));
    UE_CLOG(bTrace, LogTemp, VeryVerbose, TEXT("WaterGrid scene=%u raw=%d derived=%d uploadedBytes=%d"),
        SceneSerial, FMath::Max(0, RawUpload.Width()) * FMath::Max(0, RawUpload.Height()),
        Field.Area(), (FMath::Max(0, RawUpload.Width()) * FMath::Max(0, RawUpload.Height()) + 2 * Field.Area()) * 4);
}


#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterFieldExtentTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.DirectedFetch",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterFieldExtentTest::RunTest(const FString& Parameters)
{
    TMap<FIntPoint, TArray<uint32>> Chunks;
    FRandomStream Random(15382);
    for (int32 Y = -7; Y <= 6; ++Y)
    for (int32 X = -7; X <= 6; ++X)
    {
        auto& Cells = Chunks.Add(FIntPoint(X, Y));
        for (int32 I = 0; I < 256; ++I)
        {
            // Mix uninterrupted open water, shores, height changes, ice and unknown cells.
            const int32 Kind = X < 0 ? Random.RandRange(0, 14) : 5;
            const uint32 Water = Known | Present | Sky | (6u << 17) | 72u;
            Cells.Add(Kind == 0 ? 0u : Kind == 1 ? Known : Kind == 2 ? Water | Ice :
                Kind == 3 ? Water | Obstacle : Kind == 4 ? Water + 1 : Water);
        }
    }
    BridgeWaterGrid::FWorkspace Scratch;
    BridgeWaterGrid::FPixels Full, Reduced;
    for (const FIntRect Rect : {FIntRect(-64, -64, 64, 64), FIntRect(-1, -10, 0, 55),
        FIntRect(4, -23, 55, -22), FIntRect(-82, -81, -57, -58), FIntRect(16, 32, 32, 48)})
    {
        BuildWaterFields(Chunks, Rect, Rect, Scratch, Full, nullptr, false);
        BuildWaterFields(Chunks, Rect, Rect, Scratch, Reduced, nullptr, true);
        TestTrue(TEXT("Directed fetch is identical to the full halo"),
            Full.Raw == Reduced.Raw && Full.Field == Reduced.Field && Full.Surface == Reduced.Surface);
    }
    return !HasAnyErrors();
}
#endif
