#include "BridgeVoxelData.h"
#include "BridgeWire.h"

namespace BridgeVoxel
{
    namespace
    {
        bool ValidMaterial(uint32 Value)
        {
            return (Value & (Shape | Occupied)) == Occupied;
        }

        int32 PageIndex(int32 X, int32 Y, int32 Z)
        {
            return (Y * Edge + Z) * Edge + X;
        }

        int32 SlotIndex(const FIntVector& Key)
        {
            return PageIndex(Key.X & (Edge - 1), (Key.Y % Height + Height) % Height, Key.Z & (Edge - 1));
        }
    }

    bool Validate(TConstArrayView<uint8> Bytes)
    {
        if (Bytes.Num() < 8 || Bytes.Num() > MaxBytes) return false;
        BridgeWire::FReader Runs{Bytes.GetData()};
        if (Runs.U32() != Magic) return false;
        const int32 Count = Runs.U16();
        const int32 Words = Runs.U16();
        if (Count < 1 || Count > Cells || Words > ShapeWords || Bytes.Num() != 8 + 6 * Count + 4 * Words) return false;
        BridgeWire::FReader Shapes{Runs.Data + 6 * Count};
        uint64 Starts[ShapeWords / 64]{};
        for (int32 I = 0; I < Words;)
        {
            Starts[I >> 6] |= 1ull << (I & 63);
            if (I + 2 > Words || !ValidMaterial(Shapes.U32())) return false;
            const uint32 Boxes = Shapes.U32();
            if (Boxes < 1 || Boxes > 32 || I + 2 + 2 * int32(Boxes) > Words) return false;
            for (uint32 B = 0; B < Boxes; ++B)
            {
                const uint32 Lo = Shapes.U32(), Hi = Shapes.U32();
                if ((Lo | Hi) >> 24) return false;
                for (int32 Shift = 0; Shift < 24; Shift += 8)
                {
                    const uint32 A = (Lo >> Shift) & 255, Z = (Hi >> Shift) & 255;
                    if (A >= Z || Z > 128) return false;
                }
            }
            I += 2 + 2 * int32(Boxes);
        }
        int32 Total = 0;
        for (int32 I = 0; I < Count; ++I)
        {
            const int32 Length = Runs.U16();
            if (Length == 0 || (Total += Length) > Cells) return false;
            const uint32 Value = Runs.U32();
            if (Value & Shape)
            {
                // Per-cell light belongs to the unoccupied part of a partial shape.
                // Keep it out of the shared shape table and reject all reserved bits.
                const uint32 Allowed = Shape | ShapeOffset | ((Value & ShapeLight) ? ShapeLight | (255u << ShapeLightShift) : 0u);
                if (Value & ~Allowed) return false;
                const uint32 Offset = Value & ShapeOffset;
                if (Offset >= uint32(Words) || !(Starts[Offset >> 6] & (1ull << (Offset & 63)))) return false;
            }
            else if (Value > 255 && !ValidMaterial(Value)) return false;
        }
        return Total == Cells;
    }

    void Expand(TConstArrayView<uint8> Bytes, TArray<uint32>& Out)
    {
        checkSlow(Validate(Bytes));
        BridgeWire::FReader Data{Bytes.GetData() + 4};
        const int32 Runs = Data.U16(), Words = Data.U16();
        Out.SetNumUninitialized(Cells + Words, EAllowShrinking::No);
        int32 Cell = 0;
        for (int32 I = 0; I < Runs; ++I)
        {
            const int32 End = Cell + Data.U16();
            const uint32 Value = Data.U32();
            while (Cell < End) Out[Cell++] = Value;
        }
        for (int32 I = 0; I < Words; ++I) Out[Cells + I] = Data.U32();
    }

    TOptional<uint8> FWindow::SampleLight(const FVector& Eye, bool bIncludeShapes) const
    {
        const FIntVector Block(FMath::FloorToInt(Eye.X), FMath::FloorToInt(Eye.Y), FMath::FloorToInt(Eye.Z));
        const FSection* Entry = Sections.Find(FIntVector(Block.X >> 4, Block.Y >> 4, Block.Z >> 4));
        if (!Entry) return {};
        int32 Index = ((Block.Y & 15) << 8) | ((Block.Z & 15) << 4) | (Block.X & 15);
        BridgeWire::FReader Runs{Entry->Volume.GetData() + 8};
        for (;;)
        {
            Index -= Runs.U16();
            const uint32 Word = Runs.U32();
            if (Index < 0)
            {
                if (bIncludeShapes && (Word & (Shape | ShapeLight)) == (Shape | ShapeLight)) return uint8(Word >> ShapeLightShift);
                return Word <= 255 ? TOptional<uint8>(uint8(Word)) : TOptional<uint8>();
            }
        }
    }

    bool FWindow::SeesDaylight(const FVector& Eye, const FVector& Forward, const FVector& Right, const FVector& Up) const
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CaveDaylight);
        if (Sections.IsEmpty() || Forward.IsNearlyZero()) return false;

        // Decode only touched sections, once per probe. Repeated SampleLight calls
        // would rescan the compressed runs for every voxel on every ray.
        TMap<FIntVector, TArray<uint8>> Sky;
        const auto Trace = [&](const FVector& Ray)
        {
            const FVector Direction = Ray.GetSafeNormal();
            FIntVector Cell(FMath::FloorToInt(Eye.X), FMath::FloorToInt(Eye.Y), FMath::FloorToInt(Eye.Z));
            FIntVector Step;
            FVector Next, Delta;
            constexpr double Range = 96.0;
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                Step[Axis] = Direction[Axis] < 0.0 ? -1 : 1;
                Delta[Axis] = 1.0 / FMath::Max(FMath::Abs(Direction[Axis]), 1.e-12);
                const double Fraction = Eye[Axis] - Cell[Axis];
                Next[Axis] = (Step[Axis] > 0 ? 1.0 - Fraction : Fraction) * Delta[Axis];
            }
            const uint8* Light = nullptr;
            FIntVector Current = FIntVector::ZeroValue;
            for (;;)
            {
                const FIntVector Key(Cell.X >> 4, Cell.Y >> 4, Cell.Z >> 4);
                if (!Light || Key != Current)
                {
                    Current = Key;
                    TArray<uint8>* Page = Sky.Find(Key);
                    if (!Page)
                    {
                        const FSection* Entry = Sections.Find(Key);
                        if (!Entry) return false; // Never infer an opening across unloaded terrain.
                        Page = &Sky.Add(Key);
                        Page->SetNumUninitialized(Cells);
                        BridgeWire::FReader Runs{Entry->Volume.GetData() + 8};
                        for (int32 Index = 0; Index < Cells;)
                        {
                            const int32 Count = Runs.U16();
                            const uint32 Word = Runs.U32();
                            // Only open cells qualify. Block light is in the high nibble.
                            FMemory::Memset(Page->GetData() + Index, Word <= 255 ? Word & 15u : 255u, Count);
                            Index += Count;
                        }
                    }
                    Light = Page->GetData();
                }
                const uint8 Level = Light[((Cell.Y & 15) << 8) | ((Cell.Z & 15) << 4) | (Cell.X & 15)];
                if (Level == 255) return false;
                if (Level == 15) return true;

                int32 Axis = Next.X <= Next.Y ? 0 : 1;
                if (Next.Z < Next[Axis]) Axis = 2;
                if (Next[Axis] > Range) return false;
                Cell[Axis] += Step[Axis];
                Next[Axis] += Delta[Axis];
            }
        };
        // Test the crosshair first, then the rest of the frustum.
        if (Trace(Forward)) return true;
        for (int32 Y = -3; Y <= 3; ++Y)
        for (int32 X = -5; X <= 5; ++X)
        {
            if ((X || Y) && Trace(Forward + Right * (X / 5.5) + Up * (Y / 3.5))) return true;
        }
        return false;
    }

    void FWindow::Commit(const FIntVector& Section, TArray<uint8>&& Volume)
    {
        if (Volume.IsEmpty())
        {
            Remove(Section);
            return;
        }
        FSection& Entry = Sections.FindOrAdd(Section);
        if (Entry.Volume == Volume) return;
        Entry.Volume = MoveTemp(Volume);
        Entry.Revision = ++Serial;
        bDirty = true;
    }

    void FWindow::Remove(const FIntVector& Section)
    {
        bDirty |= Sections.Remove(Section) != 0;
    }

    void FWindow::Invalidate()
    {
        bValid = false;
        for (auto& Slot : Slots) Slot = {};
    }

    void FWindow::Reset()
    {
        Invalidate();
        Sections.Empty();
        Serial = 0;
        bDirty = false;
    }

    bool FWindow::Prepare(const FVector& Eye, uint32 Frame, FWindowUpdate& Update)
    {
        Update.Pages.Reset();
        Update.Uploads.Reset();
        Update.Resident = 0;
        const FIntVector Next(FMath::FloorToInt(Eye.X / 16.0 + 0.5) - Edge / 2,
            FMath::FloorToInt(Eye.Y / 16.0 + 0.5) - Height / 2,
            FMath::FloorToInt(Eye.Z / 16.0 + 0.5) - Edge / 2);
        const bool bMoved = !bValid || MinSection != Next;
        if (!bMoved && !bDirty) return false;

        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_VoxelWindow);
        bDirty = false;
        bValid = true;
        MinSection = Next;
        Update.Origin = Next * 16;
        Update.Pages.SetNumZeroed(PageCount);
        // A section can affect cached lighting within two sections (32 blocks).
        // Clamp in world space first: modulo slot indices must not wrap the
        // invalidation halo to the opposite side of a rolling window.
        const auto MarkLightingChanged = [&](FIntVector Section)
        {
            const FIntVector Local = Section - Next;
            for (int32 Y = FMath::Max(Local.Y - 2, 0); Y <= FMath::Min(Local.Y + 2, Height - 1); ++Y)
            for (int32 Z = FMath::Max(Local.Z - 2, 0); Z <= FMath::Min(Local.Z + 2, Edge - 1); ++Z)
            for (int32 X = FMath::Max(Local.X - 2, 0); X <= FMath::Min(Local.X + 2, Edge - 1); ++X)
                Slots[SlotIndex(Next + FIntVector(X, Y, Z))].Changed = Frame;
        };
        bool bChanged = bMoved;
        for (int32 Y = 0; Y < Height; ++Y)
        for (int32 Z = 0; Z < Edge; ++Z)
        for (int32 X = 0; X < Edge; ++X)
        {
            const FIntVector Key = Next + FIntVector(X, Y, Z);
            const int32 Slot = SlotIndex(Key);
            FSlot& Current = Slots[Slot];
            const FSection* Entry = Sections.Find(Key);
            const uint64 Revision = Entry ? Entry->Revision : 0;
            if (Current.Revision != Revision)
            {
                if (Current.Revision && (!Entry || Current.Section != Key))
                    MarkLightingChanged(Current.Section);
                Current = {Revision, Frame, Key};
                bChanged = true;
                if (Entry)
                {
                    MarkLightingChanged(Key);
                    Expand(Entry->Volume, Update.Uploads.Add(Slot));
                }
            }
            FPage& Page = Update.Pages[PageIndex(X, Y, Z)];
            if (Entry)
            {
                Page.BasePlusOne = uint32(Slot * PageWords + 1);
                ++Update.Resident;
            }
        }
        if (!bChanged) return false;
        for (int32 Y = 0; Y < Height; ++Y)
        for (int32 Z = 0; Z < Edge; ++Z)
        for (int32 X = 0; X < Edge; ++X)
        {
            Update.Pages[PageIndex(X, Y, Z)].Changed = Slots[SlotIndex(Next + FIntVector(X, Y, Z))].Changed;
        }
        return true;
    }
}
