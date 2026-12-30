#pragma once

#include "CoreMinimal.h"
#include "BridgeFluidFrame.h"

class UWorld;
class UMaterialInstanceDynamic;
class ABridgeViewer;
namespace BridgeHabitat { struct FTile; }

// Per-viewer state. Only immutable uploads leave the game thread.
class FBridgeFluidHabitat
{
public:
    FBridgeFluidHabitat();
    ~FBridgeFluidHabitat();

    static bool Requested();
    void DropChunk(FIntPoint Chunk);
    void Tick(UWorld& World, const BridgeFluid::FFrame& Frame, TConstArrayView<BridgeFluid::FContact> Contacts, bool bWaterfallFX=false);
    void Bind(UMaterialInstanceDynamic& Material);
    void Reset();

private:
    friend class ABridgeViewer;
    void Replace(FIntPoint Chunk, BridgeHabitat::FTile&& Tile);
    struct FStorage;
    TUniquePtr<FStorage> Storage;
};
