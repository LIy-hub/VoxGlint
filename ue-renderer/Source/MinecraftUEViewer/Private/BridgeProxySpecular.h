#pragma once

#include "CoreMinimal.h"

// Synthetic lights distribute energy from visible emitters. Their own analytic
// highlights would reveal the point/rect used to approximate that geometry.
// Keep diffuse lighting on reflection hits, including surfaces lit by the proxy.
struct FBridgeProxySpecular
{
    bool bLegacy = false;

    static FBridgeProxySpecular Read();

    float Scale(float LegacyScale = 1.f) const { return bLegacy ? LegacyScale : 0.f; }

    float WithOverride(float OverrideValue, float LegacyScale) const
    {
        return OverrideValue >= 0.f ? FMath::Clamp(OverrideValue, 0.f, 1.f) : Scale(LegacyScale);
    }

    static bool IsAutomatic(uint32 Id) { return (Id & 0x80000000u) != 0; }
    float Api(uint32 Id) const { return IsAutomatic(Id) ? Scale() : 1.f; }
    float Cluster(bool bMega) const { return Scale(bMega ? .14f : .04f); }
    float WaterStrike(bool bFab, float Power) const { return bFab ? 0.f : Scale(Power); }
};
