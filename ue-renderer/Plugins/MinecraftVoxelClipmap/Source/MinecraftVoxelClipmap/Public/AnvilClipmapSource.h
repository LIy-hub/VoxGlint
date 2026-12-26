#pragma once

#include "MinecraftVoxelClipmap.h"

namespace MinecraftVoxelClipmap
{
struct FAnvilSourceSettings
{
    FString SaveDirectory;
    FString Dimension = TEXT("minecraft:overworld");
    FString CacheDirectory;
    FString PyramidDirectory;
    int32 DimensionMinY = MinBlockY;
    int32 DimensionHeight = 0; // Use the default height of the selected vanilla dimension.
};

MINECRAFTVOXELCLIPMAP_API TSharedRef<IVoxelSource, ESPMode::ThreadSafe> MakeAnvilClipmapSource(
    FAnvilSourceSettings Settings, bool bLiveJoin);
}
