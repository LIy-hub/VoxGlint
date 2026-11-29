#pragma once

#include "MinecraftAnvil.h"

namespace MinecraftAnvil
{
FLoadResult LoadWindow(const FLoadRequest& Request, const TAtomic<bool>& Stopping);
}
