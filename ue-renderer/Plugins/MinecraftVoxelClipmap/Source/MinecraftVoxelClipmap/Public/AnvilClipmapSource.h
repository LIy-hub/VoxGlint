#pragma once

#include "MinecraftVoxelClipmap.h"

namespace MinecraftVoxelClipmap
{
struct FAnvilSourceSettings
{
    FString SaveDirectory;
    FString Dimension = TEXT("minecraft:overworld");
    FString CacheDirectory;
};

MINECRAFTVOXELCLIPMAP_API TSharedRef<IVoxelSource, ESPMode::ThreadSafe> MakeAnvilClipmapSource(
    FAnvilSourceSettings Settings, bool bLiveJoin);
}
