#pragma once

#include "RHIShaderPlatform.h"

namespace MinecraftVoxelClipmap
{
// The built-in Anvil terrain and water share the same packed vertex factories.
// External shared-memory LOD providers have a separate platform contract.
constexpr bool SupportsBuiltinClipmap(EShaderPlatform Platform)
{
    return Platform == SP_PCD3D_SM6 || Platform == SP_METAL_SM5 || Platform == SP_METAL_SM6;
}
}
