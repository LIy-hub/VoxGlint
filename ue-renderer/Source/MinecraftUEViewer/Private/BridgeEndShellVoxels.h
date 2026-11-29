#pragma once

#include "BridgeEndShellLod.h"

// A rectangle is already clipped to its owning chunk. Axis and sign describe the
// outward normal in flat Minecraft X/Y/Z. Source coordinates stay integral.
struct FEndShellVoxelFace
{
    FIntPoint Chunk;
    FBridgeEndShellVertex Corners[4];
    int32 Axis;
    int32 Sign;
    TOptional<FIntPoint> RigidOrigin; // Whole building shares one tangent, including across tiles.
};

void GenerateEndShellVoxels(int64 WorldSeed, FIntPoint WindowCenterBlocks, int32 RadiusBlocks,
                            TFunctionRef<FVector(const FVector&)> KeyInSource,
                            TFunctionRef<void(const FEndShellVoxelFace&)> Emit);
