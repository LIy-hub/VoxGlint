#pragma once

#include "CoreMinimal.h"

class FQueuedThreadPool;

namespace MinecraftVoxelClipmap
{
    // Set at standalone process startup and shared by bridge and clipmap workers.
    MINECRAFTVOXELCLIPMAP_API bool UsesProtectedWorkScheduling();
    MINECRAFTVOXELCLIPMAP_API FQueuedThreadPool* TerrainDecodePool();
}
