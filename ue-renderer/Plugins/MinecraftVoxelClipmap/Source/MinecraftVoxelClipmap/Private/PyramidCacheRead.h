#pragma once

#include "GenericPlatform/GenericPlatformFile.h"

namespace MinecraftVoxelClipmap
{
// An open POSIX descriptor stays valid when the cache is replaced atomically.
// UE's generic OpenRead rejects the Windows share-delete flag before opening it.
#if PLATFORM_MAC
inline constexpr auto PyramidCacheReadFlags = IPlatformFile::EOpenReadFlags::None;
#else
inline constexpr auto PyramidCacheReadFlags = IPlatformFile::EOpenReadFlags::AllowDelete;
#endif
}
