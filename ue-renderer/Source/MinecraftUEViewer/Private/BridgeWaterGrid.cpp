#include "BridgeViewer.h"

#include "Engine/Texture2D.h"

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
    ++WaterGridRevision;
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
    const FIntPoint Center(FMath::FloorToInt(CameraPositionMC.X / 16.0), FMath::FloorToInt(CameraPositionMC.Z / 16.0));
    const FIntPoint Origin = (Center - FIntPoint(8, 8)) * 16;
    const FIntRect Window(Origin, Origin + FIntPoint(WaterGridSize, WaterGridSize));
    const bool bMoved = !bWaterGridReady || Origin != WaterGridOrigin;
    if (!bMoved && DirtyWaterChunks.IsEmpty()) return;
    if (bMoved && ChunkWaterData.IsEmpty())
    {
        bWaterGridReady = false;
        DirtyWaterChunks.Reset();
        return;
    }

    FIntRect Raw = Window;
    if (bMoved)
    {
        for (auto It = ChunkWaterData.CreateIterator(); It; ++It)
        {
            const FIntPoint Delta = It.Key() - Center;
            if (FMath::Max(FMath::Abs(Delta.X), FMath::Abs(Delta.Y)) > 12) It.RemoveCurrent();
        }
    }
    else
    {
        bool bFirst = true;
        for (const FIntPoint Chunk : DirtyWaterChunks)
        {
            const FIntRect ChunkRect(Chunk * 16, Chunk * 16 + FIntPoint(16, 16));
            if (bFirst)
            {
                Raw = ChunkRect;
                bFirst = false;
            }
            else
            {
                Raw.Min = FIntPoint(FMath::Min(Raw.Min.X, ChunkRect.Min.X), FMath::Min(Raw.Min.Y, ChunkRect.Min.Y));
                Raw.Max = FIntPoint(FMath::Max(Raw.Max.X, ChunkRect.Max.X), FMath::Max(Raw.Max.Y, ChunkRect.Max.Y));
            }
        }
    }
    const int32 DirtyCount = DirtyWaterChunks.Num();
    int32 InWindowDirty = 0;
    for (const FIntPoint Chunk : DirtyWaterChunks)
    {
        const FIntRect ChunkRect(Chunk * 16, Chunk * 16 + FIntPoint(16, 16));
        if (Intersection(Expanded(ChunkRect, FetchLimit), Window).Area() > 0)
        {
            ++InWindowDirty;
        }
    }
    DirtyWaterChunks.Reset();
    WaterGridOrigin = Origin;
    bWaterGridReady = true;
    ++WaterGridRevision;

    const FIntRect Field = Intersection(Expanded(Raw, FetchLimit), Window);
    if (bTrace)
    {
        static double LastGridLog = 0.0;
        static uint32 GridRevBumps = 0, GridMovedBumps = 0, GridDirtySum = 0, GridInWindowSum = 0, GridEmptyField = 0;
        ++GridRevBumps;
        if (bMoved) ++GridMovedBumps;
        GridDirtySum += DirtyCount;
        GridInWindowSum += InWindowDirty;
        if (Field.Width() <= 0 || Field.Height() <= 0) ++GridEmptyField;
        const double Now = FPlatformTime::Seconds();
        if (LastGridLog == 0.0) LastGridLog = Now;
        if (Now - LastGridLog >= 1.0)
        {
            UE_LOG(LogTemp, Display,
                TEXT("WaterGridTrace revBumps=%u moved=%u dirtyChunks=%u inWindowDirty=%u emptyField=%u"),
                GridRevBumps, GridMovedBumps, GridDirtySum, GridInWindowSum, GridEmptyField);
            GridRevBumps = GridMovedBumps = GridDirtySum = GridInWindowSum = GridEmptyField = 0;
            LastGridLog = Now;
        }
    }
    if (Field.Width() <= 0 || Field.Height() <= 0) return;
    const FIntRect Work = Expanded(Field, FetchLimit + 1);
    const int32 WorkWidth = Work.Width();
    const auto WorkIndex = [&](FIntPoint P)
    {
        return (P.Y - Work.Min.Y) * WorkWidth + (P.X - Work.Min.X);
    };
    TArray<uint32> Cells;
    TArray<uint8> Shore;
    TArray<uint8> Clearance;
    TArray<uint8> IceDistance;
    TArray<FIntPoint> Queue;
    TArray<FIntPoint> IceQueue;
    Cells.SetNumZeroed(Work.Area());
    Shore.Init(ShoreLimit * 2, Work.Area());
    Clearance.Init(0, Work.Area());
    IceDistance.Init(4, Work.Area());
    // Snapshot overlapping chunk spans once. Both the raw upload and the derived
    // fields then reuse the same values without a hash lookup per cell.
    for (int32 ChunkZ = Work.Min.Y >> 4; ChunkZ <= ((Work.Max.Y - 1) >> 4); ++ChunkZ)
    {
        for (int32 ChunkX = Work.Min.X >> 4; ChunkX <= ((Work.Max.X - 1) >> 4); ++ChunkX)
        {
            const TArray<uint32>* Chunk = ChunkWaterData.Find(FIntPoint(ChunkX, ChunkZ));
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
    const FIntRect RawUpload = Intersection(Raw, Window);
    if (RawUpload.Width() > 0 && RawUpload.Height() > 0)
    {
        TArray<FColor> Pixels;
        Pixels.Reserve(RawUpload.Area());
        for (int32 Z = RawUpload.Min.Y; Z < RawUpload.Max.Y; ++Z)
        {
            for (int32 X = RawUpload.Min.X; X < RawUpload.Max.X; ++X)
            {
                const uint32 Cell = Cells[WorkIndex(FIntPoint(X, Z))];
                Pixels.Emplace(uint8(Cell), uint8(Cell >> 8), uint8(Cell >> 16), uint8(Cell >> 24));
            }
        }
        Upload(*WaterGridTexture, FIntRect(RawUpload.Min - Origin, RawUpload.Max - Origin), MoveTemp(Pixels));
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
        FetchOffsets[I - 1] = (I * 42 + 50) / 100 - I * WorkWidth;
    }
    TArray<FColor> FieldPixels, SurfacePixels;
    FieldPixels.Reserve(Field.Area());
    SurfacePixels.Reserve(Field.Area());
    for (int32 Z = Field.Min.Y; Z < Field.Max.Y; ++Z)
    {
        for (int32 X = Field.Min.X; X < Field.Max.X; ++X)
        {
            const FIntPoint P(X, Z);
            const int32 From = WorkIndex(P);
            const uint32 Cell = Cells[From];
            if (!HasWater(Cell))
            {
                FieldPixels.Emplace(0, 0, 0, 0);
                SurfacePixels.Emplace(0, 0, 0, 0);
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
            FieldPixels.Emplace(ShoreU8, FetchU8, Clearance[From] * 16, (bRaisedLip ? 128 : 0) | IceWeight);
            // This texture stores independent filterable values. The raw column and ice/lip flags stay exact.
            const uint8 DepthU8 = uint8(FMath::Min(8u, (Cell >> 17) & 31u) * 31u);
            SurfacePixels.Emplace(ShoreU8, FetchU8, DepthU8, (Cell & Sky) ? 255 : 0);
        }
    }
    const FIntRect SurfaceUpload(Field.Min - Origin, Field.Max - Origin);
    Upload(*WaterFieldTexture, SurfaceUpload, MoveTemp(FieldPixels));
    Upload(*WaterSurfaceTexture, SurfaceUpload, MoveTemp(SurfacePixels));
    UE_CLOG(bTrace, LogTemp, VeryVerbose, TEXT("WaterGrid scene=%u raw=%d derived=%d uploadedBytes=%d"),
        SceneSerial, FMath::Max(0, RawUpload.Width()) * FMath::Max(0, RawUpload.Height()),
        Field.Area(), (FMath::Max(0, RawUpload.Width()) * FMath::Max(0, RawUpload.Height()) + 2 * Field.Area()) * 4);
}

