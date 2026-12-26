#pragma once

#include "ClipmapBuild.h"

namespace MinecraftVoxelClipmap
{
FString GetPyramidLayoutCachePath(const IPyramidVoxelSource& Source, const FBuildSettings& Settings, bool bLiveJoin);
bool RestorePyramidLayout(const FString& Path, IPyramidVoxelSource& Source, const FLayout& Layout,
    const FBuildCancellation& Cancellation, FBuildMemoryTracker& Memory);
bool SavePyramidLayout(const FString& Path, uint64 RegionStamp, FIntPoint Center, const FBuildResult& Result,
    const FBuildCancellation& Cancellation);

bool RestoreStreamTile(const FString& File, uint64 ContentStamp, FTileMesh& Mesh);
bool SaveStreamTile(const FString& File, uint64 ContentStamp, const FTileMesh& Mesh,
    TFunctionRef<bool()> IsCurrent);
}
