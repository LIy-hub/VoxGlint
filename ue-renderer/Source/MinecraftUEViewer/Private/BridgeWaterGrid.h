#pragma once

#include "CoreMinimal.h"

namespace BridgeWaterGrid
{
    struct FPixels
    {
        TArray<FColor> Raw;
        TArray<FColor> Field;
        TArray<FColor> Surface;

        void Reset()
        {
            Raw.Reset();
            Field.Reset();
            Surface.Reset();
        }
    };

    struct FWorkspace
    {
        TArray<uint32> Cells;
        TArray<uint8> Shore, Clearance, IceDistance;
        TArray<FIntPoint> Queue, IceQueue;
    };

    // Game-thread storage only. Upload commands receive independent snapshots.
    struct FCache
    {
        FPixels Current, Next;
        FWorkspace Work;
        void Reset()
        {
            Current.Reset();
            Next.Reset();
        }
    };

    void MoveWindow(const TMap<FIntPoint, TArray<uint32>>& Chunks, FCache& Cache,
        const FIntRect& OldWindow, const FIntRect& Window, const TOptional<FIntRect>& Dirty);

    FIntRect ChangedBounds(const TArray<FColor>& Previous, const TArray<FColor>& Current, FIntPoint Size);
    bool ShadowLayerPatchChanged(TConstArrayView<FColor> Previous, FIntPoint Size,
        TConstArrayView<FColor> Patch, const FIntRect& Rect);
}
