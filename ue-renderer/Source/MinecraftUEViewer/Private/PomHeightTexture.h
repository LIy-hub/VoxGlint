#pragma once
#include "PomHeightLookup.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/StrongObjectPtr.h"

// Game-thread only. Keep these resources separate from baseline atlas textures.
// Callers must verify base identity, dispatch the
// staged receiver and disable on scene/base changes before invoking it.
class FPomHeightTexture
{
public:
    bool Build(const McPomHeight::ReadyPlane& Plane);
    void Bind(UMaterialInstanceDynamic& Material, bool bExperimentalEnabled) const;
    void Reset();
private:
    TStrongObjectPtr<UTexture2D> Depth;
    TStrongObjectPtr<UTexture2D> Lookup;
};
