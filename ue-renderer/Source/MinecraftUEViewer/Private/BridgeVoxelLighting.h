#pragma once

#include "BridgeVoxelData.h"

class FSceneInterface;
class FBridgeVoxelRenderer;

struct FBridgeVoxelFrame
{
    FVector3f Sky = FVector3f::ZeroVector;
    FVector3f Sun = FVector3f::ZeroVector;
    FVector3f ToSun = FVector3f::UpVector;
    float Emission = 0;
    float FarSkyVisibility = 1;
    float Roughness = 0;
    int32 Tier = 0;
    bool bTravel = false;
    uint32 Frame = 0;
    uint32 Scene = 0;
};

class FBridgeVoxelLighting final
{
public:
    explicit FBridgeVoxelLighting(FSceneInterface* Scene);
    ~FBridgeVoxelLighting();

    static bool Supported();
    void Reset();
    void Update(const FVector& Eye, FBridgeVoxelFrame Frame, bool bEnabled);

    BridgeVoxel::FWindow Window;

private:
    TSharedPtr<FBridgeVoxelRenderer, ESPMode::ThreadSafe> Renderer;
    uint32 Sequence = 0;
    bool bActive = false;
};
