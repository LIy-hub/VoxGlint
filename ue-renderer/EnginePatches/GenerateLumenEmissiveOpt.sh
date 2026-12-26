#!/usr/bin/env bash
# Generates the Lumen emissive-only card optimization patch from hash-verified UE 5.8.4 sources.
set -euo pipefail

src="old/Engine/Source/Runtime/Renderer/Private/Lumen/LumenSceneLighting.cpp"
{
    sed -n '1,69p' "$src"
    cat <<'CODE'

static TAutoConsoleVariable<int32> CVarLumenSceneSkipZeroChannelCardLighting(
	TEXT("r.LumenScene.SkipZeroChannelCardLighting"),
	1,
	TEXT("Skip recurring direct lighting and radiosity updates on cards with LightingChannelMask == 0 (purely emissive cards still combine once after capture)."),
	ECVF_RenderThreadSafe
);
CODE
    sed -n '70,371p' "$src"
    cat <<'CODE'
		SHADER_PARAMETER(uint32, SkipZeroChannelCardLighting)
CODE
    sed -n '372,455p' "$src"
    cat <<'CODE'
		SHADER_PARAMETER(uint32, SkipZeroChannelCardLighting)
CODE
    sed -n '456,682p' "$src"
    cat <<'CODE'
		PassParameters->SkipZeroChannelCardLighting = CVarLumenSceneSkipZeroChannelCardLighting.GetValueOnRenderThread() != 0 ? 1u : 0u;
CODE
    sed -n '683,743p' "$src"
    cat <<'CODE'
		PassParameters->SkipZeroChannelCardLighting = CVarLumenSceneSkipZeroChannelCardLighting.GetValueOnRenderThread() != 0 ? 1u : 0u;
CODE
    sed -n '744,$p' "$src"
} > "new/Engine/Source/Runtime/Renderer/Private/Lumen/LumenSceneLighting.cpp"

src="old/Engine/Shaders/Private/Lumen/LumenSceneLighting.usf"
{
    sed -n '1,52p' "$src"
    cat <<'CODE'
uint SkipZeroChannelCardLighting;
CODE
    sed -n '53,201p' "$src"
    cat <<'CODE'
		if (NumCardPageTiles > 0)
		{
			const bool bEmissiveOnlyCard = (SkipZeroChannelCardLighting != 0) && (Card.LightingChannelMask == 0);
			if (!bEmissiveOnlyCard || CardPage.LastDirectLightingUpdateFrameIndex == 0)
			{
				BuildUpdatePriorityHistogram(Card, CardPage, CardPageIndex, NumCardPageTiles, CARD_UPDATE_CONTEXT_DIRECT_LIGHTING);
			}
			if (!bEmissiveOnlyCard)
			{
				BuildUpdatePriorityHistogram(Card, CardPage, CardPageIndex, NumCardPageTiles, CARD_UPDATE_CONTEXT_INDIRECT_LIGHTING);
			}
		}
CODE
    sed -n '207,320p' "$src"
    cat <<'CODE'
		if (NumCardPageTiles > 0)
		{
			bool bUpdatedCardPage = false;
			const bool bEmissiveOnlyCard = (SkipZeroChannelCardLighting != 0) && (Card.LightingChannelMask == 0);

			// On radiosity atlas reset invalidate all history data
			if (IndirectLightingHistoryValid == 0 && !bEmissiveOnlyCard)
			{
				CardPage.LastIndirectLightingUpdateFrameIndex = 0;
				bUpdatedCardPage = true;
			}

			if ((!bEmissiveOnlyCard || CardPage.LastDirectLightingUpdateFrameIndex == 0) &&
				BuildCardsUpdateList(
					Card,
					CardPage,
					CardPageIndex,
					NumCardPageTiles,
					CARD_UPDATE_CONTEXT_DIRECT_LIGHTING,
					RWDirectLightingCardPageIndexAllocator,
					RWDirectLightingCardPageIndexData))
			{
				CardPage.LastDirectLightingUpdateFrameIndex = SurfaceCacheUpdateFrameIndex;
				CardPage.DirectLightingTemporalIndex += 1;
				bUpdatedCardPage = true;
			}

			if (!bEmissiveOnlyCard &&
				BuildCardsUpdateList(
					Card,
					CardPage,
					CardPageIndex,
					NumCardPageTiles,
					CARD_UPDATE_CONTEXT_INDIRECT_LIGHTING,
					RWIndirectLightingCardPageIndexAllocator,
					RWIndirectLightingCardPageIndexData))
			{
				CardPage.LastIndirectLightingUpdateFrameIndex = SurfaceCacheUpdateFrameIndex;
				CardPage.IndirectLightingTemporalIndex = CardPage.IndirectLightingTemporalIndex + 1;
				bUpdatedCardPage = true;
			}

			if (bUpdatedCardPage && FreezeUpdateFrame == 0)
			{
				SetCardPageUpdateData(CardPageIndex, CardPage);
			}
		}
CODE
    sed -n '365,$p' "$src"
} > "new/Engine/Shaders/Private/Lumen/LumenSceneLighting.usf"
