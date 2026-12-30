#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"

// Scene-local game-thread precipitation columns. No Viewer, UObject, lighting,
// wetness, or render-resource access; callers keep their existing side-effect order.
class FBridgePrecipitationColumns
{
public:
    // ReadCell is invoked exactly once for each column, in wire order. The caller
    // has already checked message length, scene identity and chunk coordinate.
    // Borrowed result is only valid until the next mutation; consume synchronously.
    template <typename TReadCell>
    TConstArrayView<uint16> ReplaceChunk(FIntPoint Chunk, int32 WorldHeight, TReadCell&& ReadCell)
    {
        TArray<uint16>& Cells = Chunks.FindOrAdd(Chunk);
        Cells.SetNumUninitialized(256);
        for (int32 I = 0; I < 256; ++I)
        {
            const uint16 Cell = ReadCell();
            Cells[I] = BridgeWire::IsKnownPrecipColumn(Cell, WorldHeight) ? Cell : 0;
        }
        return TConstArrayView<uint16>(Cells);
    }

    bool DropChunk(FIntPoint Chunk) { return Chunks.Remove(Chunk) != 0; }
    void Reset() { Chunks.Reset(); }
    bool IsEmpty() const { return Chunks.IsEmpty(); }
    int32 Num() const { return Chunks.Num(); }

    // A read-only borrow for immediate texture reconstruction on the game thread.
    // Missing chunks yield an empty view, not a generated replacement.
    TConstArrayView<uint16> FindChunk(FIntPoint Chunk) const;
    uint16 GetColumnCode(int32 BlockX, int32 BlockZ) const;
    bool SampleColumn(int32 BlockX, int32 BlockZ, int32 MinY, int32& OutTopY, uint8& OutType) const;
    uint8 GetNearbyMask(FIntPoint Center, int32 RadiusInBlocks) const;

private:
    TMap<FIntPoint, TArray<uint16>> Chunks;
};
