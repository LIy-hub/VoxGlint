#pragma once

#include "Materials/MaterialInstanceDynamic.h"

namespace BridgeFluid
{
    // MID ignores a null texture. Explicitly replace the reference before
    // retiring a transient water resource, even when its branch is disabled.
    inline void RestoreTexture(UMaterialInstanceDynamic& Material,FName Name)
    {
        UTexture* Default=nullptr;
        if (Material.GetTextureParameterDefaultValue(FHashedMaterialParameterInfo(Name),Default) && Default)
            Material.SetTextureParameterValue(Name,Default);
    }
}
