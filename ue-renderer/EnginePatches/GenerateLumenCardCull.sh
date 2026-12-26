#!/usr/bin/env bash
# Generates the native Lumen patch from hash-verified UE 5.8.4 sources.
set -euo pipefail

src="old/Engine/Source/Runtime/Renderer/Private/Lumen/LumenSceneDirectLighting.cpp"
{
    sed -n '1,101p' "$src"
    cat <<'CODE'
static TAutoConsoleVariable<int32> CVarLumenDirectLightingOrientedRectCardCull(
	TEXT("r.LumenScene.DirectLighting.OrientedRectCardCull"),
	0,
	TEXT("Use the oriented Surface Cache tile bounds to reject cards wholly behind Rect Lights."),
	ECVF_RenderThreadSafe
);

CODE
    sed -n '102,489p' "$src"
    cat <<'CODE'
		SHADER_PARAMETER(uint32, OrientedRectCardCull)
CODE
    sed -n '490,1871p' "$src"
    cat <<'CODE'
		PassParameters->OrientedRectCardCull = CVarLumenDirectLightingOrientedRectCardCull.GetValueOnRenderThread() != 0;
CODE
    sed -n '1872,$p' "$src"
} > "new/Engine/Source/Runtime/Renderer/Private/Lumen/LumenSceneDirectLighting.cpp"

src="old/Engine/Shaders/Private/Lumen/LumenSceneDirectLightingCulling.usf"
{
    sed -n '1,191p' "$src"
    cat <<'CODE'
bool DoesLightInfluenceSphereAffectCardTile(float4 InfluenceSphere, FLumenCardData Card, float3 TileLocalCenter, float3 TileLocalExtent)
{
	float3 LightInfluenceSphereLocalCenter = mul(InfluenceSphere.xyz - Card.Origin, Card.WorldToLocalRotation);
	const float BoxDistanceSq = ComputeSquaredDistanceFromBoxToPoint(TileLocalCenter, TileLocalExtent, LightInfluenceSphereLocalCenter);
CODE
    sed -n '200,203p' "$src"
    cat <<'CODE'
bool DoesLightAffectCardTile(FLumenLight LumenLight, FLumenCardData Card, float3 CardPageWorldCenter,
	float3 CardPageWorldExtent, float3 CardPageLocalExtent, float CardPageWorldBoundingSphere, bool bOrientedRectCardCull)
{
	if (!(Card.LightingChannelMask & LumenLight.LightingChannelMask))
	{
		return false;
	}
CODE
    sed -n '220,251p' "$src"
    cat <<'CODE'
		float MaxExtent = dot(CardPageWorldExtent, abs(BackPlane.xyz));
		if (bOrientedRectCardCull)
		{
			// Project the actual oriented tile onto the emitter normal. The world AABB
			// can span both sides of the light even if every texel is behind it.
			const float3 PlaneInCardSpace = mul(BackPlane.xyz, Card.WorldToLocalRotation);
			const float OrientedExtent = dot(CardPageLocalExtent, abs(PlaneInCardSpace));
			const float PrecisionMargin = max(0.1f, dot(abs(CardPageWorldCenter) + abs(LightPosition), abs(BackPlane.xyz)) * 1.e-6f);
			MaxExtent = min(MaxExtent, OrientedExtent + PrecisionMargin);
		}
CODE
    sed -n '253,366p' "$src"
    cat <<'CODE'
uint OrientedRectCardCull;

CODE
    sed -n '367,471p' "$src"
    cat <<'CODE'
			float3 TileLocalCenter;
			float3 TileLocalExtent;
			GetCardLocalBBox(CardPage, Card, UVMin, UVMax, CardTileDepthRange, TileLocalCenter, TileLocalExtent);
			const float3 TileWorldCenter = mul(Card.WorldToLocalRotation, TileLocalCenter) + Card.Origin;
			const float3 TileWorldExtent = mul(abs(Card.WorldToLocalRotation), TileLocalExtent);
			const float TileBoundingSphereRadius = length(TileLocalExtent);
			const FDFVector3 PreViewTranslation = GetPreViewTranslation(ViewIndex);

CODE
    sed -n '472,479p' "$src"
    cat <<'CODE'
				if (DoesLightInfluenceSphereAffectCardTile(LoadLumenLightInfluenceSphere(LightIndex), Card, TileLocalCenter, TileLocalExtent))
				{
					FLumenLight LumenLight = LoadLumenLight(LightIndex, DFHackToFloat(PreViewTranslation), GetViewExposure(ViewIndex));
					const bool bLightAffectsCard = DoesLightAffectCardTile(LumenLight, Card, TileWorldCenter, TileWorldExtent,
						TileLocalExtent, TileBoundingSphereRadius, OrientedRectCardCull != 0);
CODE
    sed -n '487,489p' "$src"
    cat <<'CODE'
						float3 TranslatedWorldPosition = TileWorldCenter + DFHackToFloat(PrimaryView.PreViewTranslation);
CODE
    sed -n '491,$p' "$src"
} > "new/Engine/Shaders/Private/Lumen/LumenSceneDirectLightingCulling.usf"
