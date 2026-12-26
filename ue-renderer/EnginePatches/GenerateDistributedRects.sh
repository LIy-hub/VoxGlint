#!/usr/bin/env bash
# Generates the runtime Rect Light distribution support using local UE sources.
set -euo pipefail

src="old/Engine/Source/Runtime/Engine/Classes/Components/RectLightComponent.h"
{
    sed -n '1,91p' "$src"
    cat <<'CODE'
	/** Preserve a distributed source's local cutoff when its culling sphere encloses the full area. Runtime only. */
	ENGINE_API void SetDistributedSourceAttenuationRadius(float Radius);

CODE
    sed -n '92,124p' "$src"
    cat <<'CODE'
	float DistributedSourceAttenuationRadius = 0.0f;

CODE
    sed -n '125,$p' "$src"
} > "new/Engine/Source/Runtime/Engine/Classes/Components/RectLightComponent.h"

src="old/Engine/Source/Runtime/Engine/Public/RectLightSceneProxyDesc.h"
{
    sed -n '1,18p' "$src"
    cat <<'CODE'
	/** Runtime cutoff for an individual part of a distributed source. Zero uses the light's regular radius. */
	float DistributedSourceAttenuationRadius = 0.0f;

CODE
    sed -n '19,$p' "$src"
} > "new/Engine/Source/Runtime/Engine/Public/RectLightSceneProxyDesc.h"

src="old/Engine/Source/Runtime/Engine/Public/RectLightSceneProxy.h"
{
    sed -n '1,20p' "$src"
    cat <<'CODE'
	float		DistributedSourceAttenuationRadius;
CODE
    sed -n '21,$p' "$src"
} > "new/Engine/Source/Runtime/Engine/Public/RectLightSceneProxy.h"

src="old/Engine/Source/Runtime/Engine/Private/Components/RectLightComponent.cpp"
{
    sed -n '1,159p' "$src"
    cat <<'CODE'
void URectLightComponent::SetDistributedSourceAttenuationRadius(float Radius)
{
	Radius = FMath::Max(0.0f, Radius);
	if (AreDynamicDataChangesAllowed() && DistributedSourceAttenuationRadius != Radius)
	{
		DistributedSourceAttenuationRadius = Radius;
		MarkRenderStateDirty();
	}
}

CODE
    sed -n '160,374p' "$src"
    cat <<'CODE'
	OutProxyDesc.DistributedSourceAttenuationRadius = InLightComponent.DistributedSourceAttenuationRadius;
CODE
    sed -n '375,$p' "$src"
} > "new/Engine/Source/Runtime/Engine/Private/Components/RectLightComponent.cpp"

src="old/Engine/Source/Runtime/Engine/Private/RectLightSceneProxy.cpp"
{
    sed -n '1,20p' "$src"
    cat <<'CODE'
	, DistributedSourceAttenuationRadius(LightDesc.DistributedSourceAttenuationRadius)
CODE
    sed -n '21,61p' "$src"
    cat <<'CODE'
	// Rect lights don't use punctual soft source radius. Carry the local cutoff in
	// that slot so forward/MegaLights and Lumen retain their existing light layouts.
	LightParameters.SoftSourceRadius = DistributedSourceAttenuationRadius;
CODE
    sed -n '63,96p' "$src"
    cat <<'CODE'
		LightParameters.SoftSourceRadius = 0.0f;
CODE
    sed -n '97,$p' "$src"
} > "new/Engine/Source/Runtime/Engine/Private/RectLightSceneProxy.cpp"

src="old/Engine/Shaders/Private/DeferredLightingCommon.ush"
{
    sed -n '1,245p' "$src"
    cat <<'CODE'
float GetDistributedRectLightAttenuation(FDeferredLightData LightData, float3 ToLight)
{
	const float3 AxisU = cross(LightData.Tangent, LightData.Direction);
	const float3 AxisV = LightData.Tangent;
	const float LocalU = max(abs(dot(ToLight, AxisU)) - LightData.SourceRadius, 0.0f);
	const float LocalV = max(abs(dot(ToLight, AxisV)) - LightData.SourceLength, 0.0f);
	const float LocalN = dot(ToLight, LightData.Direction);
	const float ClosestDistSq = LocalU * LocalU + LocalV * LocalV + LocalN * LocalN;
	const float InvRadiusSq = rcp(Square(LightData.SoftSourceRadius));
	return Square(saturate(1.0f - Square(ClosestDistSq * InvRadiusSq)));
}

CODE
    sed -n '246,282p' "$src"
    cat <<'CODE'
		if (LightMask > 0 && LightData.bInverseSquared && LightData.SoftSourceRadius > 0.0f)
		{
			LightMask = GetDistributedRectLightAttenuation(LightData, ToLight);
		}
CODE
    sed -n '283,$p' "$src"
} > "new/Engine/Shaders/Private/DeferredLightingCommon.ush"
