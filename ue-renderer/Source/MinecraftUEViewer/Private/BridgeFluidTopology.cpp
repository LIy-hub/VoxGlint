#include "BridgeFluidTopology.h"
#include "Engine/Texture2D.h"

namespace BridgeFluid
{
    static constexpr uint32 Wet = 3u << 26;
    static const FIntPoint Offsets[] = {{-1,0}, {1,0}, {0,-1}, {0,1}};

    bool FChunk::Decode(BridgeWire::FReader Reader, int32 Bytes, TConstArrayView<uint32> Cells, int32 WorldHeight, bool bLinked)
    {
        if (Cells.Num() != 256) return false;
        int32 Count = 0;
        for (uint32 Cell : Cells) Count += (Cell & Wet) == Wet;
        if (!Count) return Bytes == 0;
        if (Bytes < 4 || Reader.U16() != (bLinked ? 2 : 1) || Reader.U16() != Count) return false;
        Bytes -= 4;
        uint64 Expected = 0;
        Top.SetNumZeroed(256);
        for (int32 I = 0; I < 256; ++I)
        {
            if ((Cells[I] & Wet) != Wet) continue;
            if (Bytes < 4 || Reader.Byte() != I) return false;
            const uint8 Flags = Reader.Byte();
            FSurface& A = Top[I];
            A = {Cells[I], Reader.U16(), uint8(Flags & 15)};
            Bytes -= 4;
            if (!A.Group || (Flags & 192) || ((Flags & 32) && !(Flags & 16))) return false;
            if (A.Height64() < 1 || A.Height64() > WorldHeight * 64 || WorldHeight > 1024) return false;
            Expected |= 1ull << ((A.Height64()-1) >> 10);
            if (!(Flags & 16)) continue;
            if (Bytes < 8) return false;
            if (Lower.IsEmpty()) Lower.SetNumZeroed(256);
            FSurface& B = Lower[I];
            B = {Reader.U32(), Reader.U16(), Reader.Byte()};
            Bytes -= 8;
            if (Reader.Byte() || !B.Group || B.Open > 15 || (B.Cell & Wet) != Wet ||
                !((B.Cell >> 17) & 31) || B.Height64() > WorldHeight * 64 || B.Height64() >= A.Height64()) return false;
            if (B.Height64() < 1) return false;
            Expected |= 1ull << ((B.Height64()-1) >> 10);
            if (Flags & 32)
            {
                // More surfaces than slots: preserve geometry, admit no events or history.
                if (A.Open || B.Open) return false;
                A = B = {};
            }
        }
        if (bLinked)
        {
            if (Bytes < 8 || Reader.U64() != Expected) return false;
            Bytes -= 8;
            Tokens.SetNumZeroed(WorldHeight/16);
            for (int32 I=0; I<Tokens.Num(); ++I)
            {
                if (!(Expected & (1ull << I))) continue;
                if (Bytes < 8) return false;
                Tokens[I] = Reader.U64();
                Bytes -= 8;
            }
        }
        return Bytes == 0;
    }

    void FTopology::AdvanceHistory(TSet<FIntPoint>& Dirty)
    {
        if (++HistorySerial!=0) return;
        // Zero is reserved for live surfaces from the previous epoch. A reset
        // alone does not invalidate cached GPU stamps on otherwise clean pages.
        bClearHistory=true;
        for (auto& Pair:Chunks)
        {
            Dirty.Add(Pair.Key);
            for (auto& S:Pair.Value.Top) S.History=0;
            for (auto& S:Pair.Value.Lower) S.History=0;
        }
        ++HistorySerial;
    }

    void FChunk::MatchHistory(const FChunk* Previous,uint16 Serial)
    {
        for (auto* Plane:{&Top,&Lower})
        for (int32 I=0;I<Plane->Num();++I)
        {
            auto& Current=(*Plane)[I];
            if (!Current.Group) continue;
            Current.History=Serial;
            if (!Previous) continue;
            for (const auto* Before:{&Previous->Top,&Previous->Lower})
            {
                if (!Before->IsValidIndex(I)) continue;
                const auto& Old=(*Before)[I];
                if (Old.Group==Current.Group && Old.Height64()==Current.Height64())
                {
                    Current.History=Old.History;
                    break;
                }
            }
        }
    }

    void FTopology::MatchProfiles(FIntPoint Chunk)
    {
        FChunk* Snapshot=Chunks.Find(Chunk);
        if (!Snapshot) return;
        for (auto* Plane:{&Snapshot->Top,&Snapshot->Lower})
            for (auto& S:*Plane) S.WavePreset=0;
        if (!bLinked || !ProfileMode) return;
        for (int32 Y=0;Y<Snapshot->Tokens.Num();++Y)
        {
            const FIntVector Key(Chunk.X,Y+FirstSection,Chunk.Y);
            const auto* Batch=Faces.Find(Key);
            const uint64 Token=Snapshot->Tokens[Y];
            if (!Batch || !Token || Committed.FindRef(Key)!=Token) continue;
            for (const auto& F:*Batch)
            {
                if (!F.WavePreset) continue;
                const uint8 Index=uint8(F.Local);
                const int32 Height=Y*1024+(F.Local>>8)*64+(int32(F.Corners[0])+F.Corners[3]+1)/2;
                for (auto* Plane:{&Snapshot->Top,&Snapshot->Lower})
                {
                    if (!Plane->IsValidIndex(Index)) continue;
                    FSurface& S=(*Plane)[Index];
                    if (S.Group>1 && ((S.Height64()-1)>>10)==Y && FMath::Abs(S.Height64()-Height)<=1)
                        S.WavePreset=F.WavePreset;
                }
            }
        }
    }

    bool FTopology::Ready(FIntPoint Chunk, const FChunk& Data, FSurface Surface) const
    {
        if (!bLinked) return true;
        const int32 Index = (Surface.Height64()-1) >> 10;
        return Data.Tokens.IsValidIndex(Index) && Data.Tokens[Index] &&
            Data.Tokens[Index] == Committed.FindRef(FIntVector(Chunk.X, FirstSection+Index, Chunk.Y));
    }

    FSurface FTopology::Get(FIntPoint P, int32 Layer) const
    {
        const FChunk* Chunk = Chunks.Find({P.X >> 4, P.Y >> 4});
        if (!Chunk) return {};
        const TArray<FSurface>& Plane = Layer ? Chunk->Lower : Chunk->Top;
        if (Plane.IsEmpty()) return {};
        FSurface S = Plane[(P.Y & 15) * 16 + (P.X & 15)];
        if (S.WavePreset && (!ProfileMode || !ProfileArea.Contains(P))) S.WavePreset=0;
        return S.Group && Ready({P.X >> 4,P.Y >> 4}, *Chunk, S) ? S : FSurface{};
    }

    uint8 FTopology::Edges(FIntPoint P, FSurface Surface) const
    {
        uint8 Result = 0;
        for (int32 D = 0; D < 4; ++D)
        {
            if (!(Surface.Open & (1 << D))) continue;
            const FIntPoint Next = P + Offsets[D];
            for (int32 Slot = 0; Slot < 2; ++Slot)
            {
                const FSurface Other = Get(Next, Slot);
                if ((Other.Cell & 2047u) == (Surface.Cell & 2047u) && Other.Group == Surface.Group &&
                    Other.WavePreset==Surface.WavePreset && (Other.Open & (1 << (D ^ 1))) &&
                    FMath::Abs(Other.Height64() - Surface.Height64()) <= 35)
                {
                    Result |= (Slot + 1) << (D * 2);
                    break;
                }
            }
        }
        return Result;
    }

    static TOptional<FIntRect> UploadRect(FIntPoint Origin, const FIntRect& Dirty)
    {
        // Largest domain is 64 m across. Camera moves up to 16 m from the
        // grid anchor before recentering. Include a halo for off-domain impulses.
        FIntRect Rect(Origin + FIntPoint(88, 88), Origin + FIntPoint(184, 184));
        Rect.Clip(Dirty);
        // TIntRect::IsEmpty requires BOTH axes to be zero. A zero-height strip
        // underflows the row count in a D3D12 placed footprint.
        if (Rect.Width() <= 0 || Rect.Height() <= 0) return {};
        return Rect;
    }

    void FTopology::Upload(UTexture2D& Texture, FIntPoint Origin, const FIntRect& Dirty) const
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_RippleTopology);
        const auto Cut = UploadRect(Origin, Dirty);
        if (!Cut) return;
        const FIntRect& Rect = Cut.GetValue();
        for (int32 Slot = 0; Slot < 2; ++Slot)
        {
            auto* Pixels = new TArray<FVector4f>;
            Pixels->SetNumUninitialized(Rect.Area());
            int32 Index = 0;
            for (int32 Z = Rect.Min.Y; Z < Rect.Max.Y; ++Z)
            {
                for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
                {
                    const FIntPoint P(X,Z);
                    const FSurface S = Get(P, Slot);
                    (*Pixels)[Index++] = FVector4f(float(S.Cell & 65535), float(S.Cell >> 16),
                        float(uint32(S.Group) | (ProfileMode && S.WavePreset && S.Group>1 ? (uint32(ProfileMode==1 ? S.WavePreset : ProfileMode)<<16) : 0u)),
                        float(uint32(Edges(P,S)) | (uint32(S.History)<<8)));
                }
            }
            const FIntPoint At = Rect.Min - Origin;
            auto* Region = new FUpdateTextureRegion2D(At.X, At.Y + 256 * Slot, 0, 0, Rect.Width(), Rect.Height());
            Texture.UpdateTextureRegions(0, 1, Region, Rect.Width() * sizeof(FVector4f), sizeof(FVector4f),
                reinterpret_cast<uint8*>(Pixels->GetData()),
                [Pixels](uint8*, const FUpdateTextureRegion2D* Updated) { delete Pixels; delete Updated; });
        }
    }
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRippleUploadBoundsTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.RippleUploadBounds",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRippleUploadBoundsTest::RunTest(const FString&)
{
    const FIntPoint Origin(-128,-128);
    for (int32 Z = -128; Z < 128; Z += 16)
    for (int32 X = -128; X < 128; X += 16)
    {
        const FIntRect Dirty(X-1, Z-1, X+17, Z+17);
        const auto Cut = BridgeFluid::UploadRect(Origin, Dirty);
        const bool bOverlap = X+17 > -40 && Z+17 > -40 && X-1 < 56 && Z-1 < 56;
        if (!TestEqual(TEXT("dirty halo intersects on both axes"), Cut.IsSet(), bOverlap)) return false;
        if (Cut && !TestTrue(TEXT("positive upload area"), Cut->Area() > 0)) return false;
    }
    return true;
}
#endif
