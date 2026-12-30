#pragma once

#include "CoreMinimal.h"

class FBridgeWaterSim;
struct FBridgeRippleFrame;
namespace BridgeFluid { struct FTopology; }

// Explicit command-line opt-in only. A probe reads the *previous* rendered
// frame before launching the next one. Readback must never be used for timing.
struct FBridgeRippleProbe
{
#if !UE_BUILD_SHIPPING
    void Tick(FBridgeRippleFrame& Frame, FBridgeWaterSim& Sim, const BridgeFluid::FTopology& Topology, int32 MinY);
    struct FPoint
    {
        FString Name;
        FVector Position;
        int32 Layer = -1;
        int32 Group = 0, Edges = 0;
        float Peak = 0;
    };
    TArray<FPoint> Points;
    FString Label;
    FVector Seed{};
    TSet<FIntVector> Reachable; // previous frame, physical surface at each block and page
    int32 Frames = 0, Target = 0;
    bool bActive = false;
    bool bSeenActive = false, bSawForeign = false;
    FVector2d Origin{};
    int32 Size = 0, Layers = 0;
    float Dx = 0;
#endif
};
