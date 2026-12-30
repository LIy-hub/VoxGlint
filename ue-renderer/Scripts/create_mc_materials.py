"""Build the cinematic sky, water, terrain wetness, precipitation and lightning materials."""

import math
import os
from pathlib import Path
import random
import struct
import sys
import tempfile

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mc_fluid_habitat
sys.dont_write_bytecode = True
import create_fluid_impact_material
from create_terrain_materials import assets, custom_inputs, library, link, tools
from create_stock_cloud_layers import (
    CUMULUS_SHADER, VOLUME_CLOUD_INCLUDE, build_cloud, build_stock_cloud_volume, cloud_input,
)
from lunar_moon_shading import LUNAR_SKY_RENDER

WATER_INCLUDE = "/MinecraftUEViewer/Private/McWaterP1.ush"
WATER_INTERFACE_INCLUDE = "/MinecraftUEViewer/Private/McWaterInterface.ush"
WATER_P3_INCLUDE = "/MinecraftUEViewer/Private/McWaterP3.ush"
WATER_FALLBACK = "/Game/Bridge/T_WaterArrayFallback"
WET_TERRAIN_INCLUDE = "/MinecraftUEViewer/Private/McWetTerrain.ush"
TERRAIN_WEATHER_INCLUDE = "/MinecraftUEViewer/Private/McTerrainWeather.ush"
TERRAIN_SKY_LIGHT_INCLUDE = "/MinecraftUEViewer/Private/McTerrainSkyLight.ush"
TERRAIN_MATERIAL_RESPONSE = "/MinecraftUEViewer/Private/McTerrainMaterialResponse.ush"
LIGHTING_LOD_INCLUDE = "/MinecraftUEViewer/Private/McLightingLod.ush"
NIGHT_CLOUD_INCLUDE = "/MinecraftUEViewer/Private/McNightCloudLighting.ush"
CIRRUS_INCLUDE = "/MinecraftUEViewer/Private/McCirrusSky.ush"
CLOUD_OCCUPANCY_SHADER = Path(__file__).resolve().parents[1] / "Shaders" / "Private" / "McCloudOccupancy.ush"
REGIONAL_CLOUD_INCLUDE = "/MinecraftUEViewer/Private/McRegionalCloud.ush"
SPACE_SKY_INCLUDE = "/MinecraftUEViewer/Private/McSpaceSky.ush"
END_BLACK_HOLE_INCLUDE = "/MinecraftUEViewer/Private/McEndBlackHole.ush"
SOLAR_DISK_INCLUDE = "/MinecraftUEViewer/Private/McSolarDisk.ush"
LUNAR_DISK_INCLUDE = "/MinecraftUEViewer/Private/McLunarDisk.ush"
SOLAR_DISK_PATH = "/Game/SolarSky/MF_SolarDisk"
EARTH_FOLDER = "/Game/Bridge/EarthOrbit"

SPRITE_INCLUDE = "/MinecraftUEViewer/Private/McBoundedTerrainAtlas.ush"
SAMPLE = """
#if RAYHITGROUPSHADER
    return McSpriteRaySample(Atlas, AtlasSampler, UV, Dimensions.xy, Rect);
#else
    return McSpriteSample(Atlas, AtlasSampler, UV, Dimensions.xyz, Rect, Mode, ddx(UV), ddy(UV));
#endif
"""

# Shared HLSL helper snippet for sampling the player-centered 256x256 precipitation height/biome grid.
# PrecipOrigin = (OriginMcX, OriginMcZ, GridSizeBlocks=256, MinY)
# UE coords: mcX = -WorldPos.y / 100.0, mcZ = WorldPos.x / 100.0, mcY = WorldPos.z / 100.0
PRECIP_EXPOSURE_FN = r"""
float3 sampleExposure(Texture2D gridTex, float4 gridOrigin, float gridValid, float3 worldPos) {
    // Returns float3(exposedRain, exposedSnow, isExposed)
    if (gridValid < 0.5) {
        return float3(1.0, 0.0, 1.0);
    }
    float mcX = -worldPos.y * 0.01;
    float mcZ =  worldPos.x * 0.01;
    float2 cell = float2(mcX - gridOrigin.x, mcZ - gridOrigin.y);
    float2 uv = (floor(cell) + 0.5) / gridOrigin.z;
    if (uv.x <= 0.002 || uv.x >= 0.998 || uv.y <= 0.002 || uv.y >= 0.998) {
        return float3(1.0, 0.0, 1.0);
    }
    float4 s = Texture2DSampleLevel(gridTex, GlobalPointClampedSampler, uv, 0);
    if (s.b < 0.5) {
        return float3(1.0, 0.0, 1.0);
    }
    // Slight 4-neighbor softness (0.18 block) only at eaves boundary, never leaking under full roofs.
    float topZ = s.r;
    float exposed = smoothstep(topZ - 18.0, topZ - 2.0, worldPos.z);
    float isRain = smoothstep(0.25, 0.45, s.g) * (1.0 - smoothstep(0.60, 0.80, s.g));
    float isSnow = smoothstep(0.75, 0.95, s.g);
    return float3(exposed * isRain, exposed * isSnow, exposed);
}
"""

# ---------------------------------------------------------------------------
# Terrain Wetness, Puddles, Roof Drying & Snow Frost (all driven by PrecipGrid + NormalAtlas.A porosity)
# ---------------------------------------------------------------------------
TERRAIN_WETNESS = r"""
// Inputs: Albedo(3), NormalTS(3), Roughness(1), Metallic(1), Porosity(1),
//         WorldPos(3), VertexNormalWS(3), Clock(1), Wetness(1), PuddleLevel(1),
//         LocalRain(1), LocalSnow(1), PrecipGrid(tex), GridOrigin(4), GridValid(1)
// Output: float4(AlbedoR, AlbedoG, AlbedoB, NewRoughness) -- normals updated in companion node.
float wetGlobal = saturate(Wetness);
float snowGlobal = saturate(LocalSnow);
float absorbFactor = saturate(Porosity) * (1.0 - Metallic);
float3 shoreAlbedo = Albedo * lerp(1.0, lerp(0.97, 0.60, absorbFactor) * (1.0 - Metallic) + Metallic, Shore.x);
float shoreRough = lerp(Roughness, min(Roughness, lerp(0.15, 0.085, absorbFactor)), Shore.y * (1.0 - Metallic));
if (wetGlobal < 0.002 && snowGlobal < 0.002) {
    return float4(shoreAlbedo, shoreRough);
}

float exposedRain = 1.0;
float exposedSnow = 0.0;
if (GridValid > 0.5) {
    float mcX = -WorldPos.y * 0.01;
    float mcZ =  WorldPos.x * 0.01;
    float2 uv = (floor(float2(mcX - GridOrigin.x, mcZ - GridOrigin.y)) + 0.5) / GridOrigin.z;
    if (uv.x > 0.002 && uv.x < 0.998 && uv.y > 0.002 && uv.y < 0.998) {
        float4 g = Texture2DSampleLevel(PrecipGrid, GlobalPointClampedSampler, uv, 0);
        if (g.b > 0.5) {
            float expMask = smoothstep(g.r - 18.0, g.r - 2.0, WorldPos.z);
            float isRain = smoothstep(0.25, 0.45, g.g) * (1.0 - smoothstep(0.60, 0.80, g.g));
            float isSnow = smoothstep(0.75, 0.95, g.g);
            exposedRain = expMask * isRain;
            exposedSnow = expMask * isSnow;
        }
    }
}

float upFacing = saturate(VertexNormalWS.z);
float sideWet = lerp(0.32, 1.0, smoothstep(0.15, 0.75, upFacing));
float localWet = wetGlobal * exposedRain * sideWet;

// Porous surfaces darken when wet; conductors/glass keep albedo and only form a thin water film.
float3 wetAlbedo = shoreAlbedo * lerp(1.0, lerp(0.94, 0.48, absorbFactor), localWet);

// Low-frequency world-space puddle mask on exposed upward faces.
float2 wp = WorldPos.xy * 0.0026;
float n1 = sin(wp.x * 2.1 + sin(wp.y * 1.7)) * 0.5 + 0.5;
float n2 = cos(wp.y * 3.3 - cos(wp.x * 2.9 + 1.1)) * 0.5 + 0.5;
float puddleNoise = n1 * 0.6 + n2 * 0.4;
float puddle = smoothstep(0.56, 0.78, puddleNoise) * saturate(PuddleLevel) * exposedRain * smoothstep(0.85, 0.96, upFacing);

float wetRough = lerp(shoreRough, min(shoreRough, lerp(0.22, 0.11, absorbFactor)), localWet);
float finalRough = lerp(wetRough, 0.018, puddle);

// Subtle frost/snow dusting on exposed snow-biome top faces.
float frost = snowGlobal * exposedSnow * smoothstep(0.70, 0.95, upFacing) * 0.58;
wetAlbedo = lerp(wetAlbedo, float3(0.84, 0.89, 0.96), frost);
finalRough = lerp(finalRough, 0.72, frost);

return float4(wetAlbedo, finalRough);
"""

TERRAIN_WET_NORMAL = r"""
// Flattens tangent normal inside puddles and adds subtle raindrop ripples on puddles.
float puddleGlobal = saturate(PuddleLevel);
if (puddleGlobal < 0.005 || VertexNormalWS.z < 0.85) {
    return NormalTS;
}
float exposedRain = 1.0;
if (GridValid > 0.5) {
    float mcX = -WorldPos.y * 0.01;
    float mcZ =  WorldPos.x * 0.01;
    float2 uv = (floor(float2(mcX - GridOrigin.x, mcZ - GridOrigin.y)) + 0.5) / GridOrigin.z;
    if (uv.x > 0.002 && uv.x < 0.998 && uv.y > 0.002 && uv.y < 0.998) {
        float4 g = Texture2DSampleLevel(PrecipGrid, GlobalPointClampedSampler, uv, 0);
        if (g.b > 0.5) {
            float expMask = smoothstep(g.r - 18.0, g.r - 2.0, WorldPos.z);
            float isRain = smoothstep(0.25, 0.45, g.g) * (1.0 - smoothstep(0.60, 0.80, g.g));
            exposedRain = expMask * isRain;
        }
    }
}
float2 wp = WorldPos.xy * 0.0026;
float n1 = sin(wp.x * 2.1 + sin(wp.y * 1.7)) * 0.5 + 0.5;
float n2 = cos(wp.y * 3.3 - cos(wp.x * 2.9 + 1.1)) * 0.5 + 0.5;
float puddle = smoothstep(0.56, 0.78, n1 * 0.6 + n2 * 0.4) * puddleGlobal * exposedRain * smoothstep(0.85, 0.96, VertexNormalWS.z);
float3 flatN = normalize(lerp(NormalTS, float3(0.0, 0.0, 1.0), puddle * 0.94));
if (LocalRain > 0.02 && puddle > 0.15) {
    float2 rp = WorldPos.xy * 0.014;
    float2 cid = floor(rp);
    float2 cf = frac(rp);
    float h1 = frac(sin(dot(cid, float2(127.1, 311.7))) * 43758.5453);
    float h2 = frac(sin(dot(cid, float2(269.5, 183.3))) * 43758.5453);
    float cyc = frac(Clock * (1.3 + 0.4 * h2) + h1);
    float2 diff = cf - float2(0.25 + 0.5 * h1, 0.25 + 0.5 * h2);
    float r = length(diff);
    float rad = cyc * 0.45;
    float ring = exp(-pow((r - rad) * 20.0, 2.0)) * sin((r - rad) * 44.0) * (1.0 - cyc) * smoothstep(0.48, 0.32, r);
    flatN = normalize(flatN + float3((diff / max(r, 0.001)) * ring * 0.16 * puddle * saturate(LocalRain), 0.0));
}
return flatN;
"""

# ---------------------------------------------------------------------------
SKYDOME_NIGHT_AND_FALLBACK = r"""
float3 viewDir = normalize(-CameraVector);
float overcast = saturate(Overcast);
bool reflectionCapture = !McNightCloudMainView();
float3 solarDisk = SunDisk * SunDiskLuminanceScale;
#if MCUE_CIRRUS_SKY && !MCUE_FULL_ORBIT
[branch] if (reflectionCapture && CirrusControls.w > 0.5)
{
    float3 legacySky = AtmoLuminance + solarDisk;
    [branch] if (CirrusControls.y > 0.0)
        legacySky = McCirrusOverSky(Parameters, legacySky, CameraPosition, viewDir, PlanetGroundOriginKm,
            PlanetRadiusKm, CirrusControls.y, SunDir.xyz, 0, 0, 0, 0, 0, 0, 0, CloudSHCeiling, Clock, float3(CirrusSeed, QualityTier, CirrusHeightKm), CirrusStorm);
    return legacySky;
}
#endif
float weatherAtten = 1.0 - 0.82 * overcast;
#if MCUE_CIRRUS_SKY
weatherAtten = lerp(weatherAtten, 1.0, reflectionCapture ? 0.0 : CirrusControls.z);
#endif
float3 sky = AtmoLuminance + solarDisk * weatherAtten;
#if MCUE_FULL_ORBIT
[branch] if (reflectionCapture)
    return sky;
#endif
float up = viewDir.z;
float sunAlt = SunDir.z;
float horizonMask = smoothstep(-0.02, 0.14, up);

#if MCUE_SPACE_SKY
#if MCUE_FULL_ORBIT
const float spaceFactor = 1.0;
const float spaceNightUnlock = 1.0;
const float planetSurface = 1.0;
#else
const float spaceFactor = reflectionCapture ? 0.0 : SpaceParams.x;
const float spaceNightUnlock = reflectionCapture ? 0.0 : SpaceParams.y;
const float planetSurface = reflectionCapture ? 0.0 : SpaceParams.w;
#endif
const float radiusKm = PlanetCenterRelKm.w;
const float topKm = radiusKm + ResolvedView.SkyAtmosphereTopRadiusKm - ResolvedView.SkyAtmosphereBottomRadiusKm;
const float3 eyeKm = -PlanetCenterRelKm.xyz;
FMcSpaceSurface surfaceHit = (FMcSpaceSurface)0;
[branch] if (max(spaceFactor, planetSurface) > 0.001)
{
    surfaceHit = McIntersectSpaceSurface(PlanetCenterRelKm.xyz, viewDir, radiusKm);
    float visible = 1.0 - surfaceHit.Coverage;
    float3 sun = solarDisk * lerp(weatherAtten, 1.0, spaceNightUnlock);
    [branch] if (visible > 0.0 && SpaceOptics.x > 0.0 && spaceNightUnlock > 0.0)
        sun += McSpaceSunCorona(eyeKm, viewDir, radiusKm, topKm, SunDiameter,
            SpaceOptics.x * spaceFactor * spaceNightUnlock, SpaceOptics.y, Clock);
    float planetInterior = surfaceHit.Coverage * smoothstep(0.05, 0.48, surfaceHit.ViewCos);
    sky = McSpaceAtmosphereRadiance(AtmoLuminance, spaceFactor, planetInterior) + sun * visible;
}
#if MATERIAL_SKY_ATMOSPHERE && PROJECT_SUPPORT_SKY_ATMOSPHERE && !MCUE_FULL_ORBIT
[branch] if (!reflectionCapture)
    sky = McSpaceFlightHorizon(Parameters, sky, viewDir, PlanetCenterRelKm.xyz, radiusKm, sunAlt, spaceFactor);
#endif
#endif

// The sun altitude comes from the material instance and is uniform across the view.
// The night paths use explicit texture LODs or analytic gradients inside this branch.
#if MCUE_SPACE_SKY
[branch] if ((sunAlt < 0.08 || spaceNightUnlock > 0.001) &&
             (surfaceHit.Coverage < 1.0 || spaceNightUnlock < 1.0))
#else
[branch] if (sunAlt < 0.08)
#endif
{
    float nightFade = 1.0 - smoothstep(-0.14, 0.08, sunAlt);
    float3 celestial = McCelestialDirection(viewDir, NightSkyRotation.xy);
#if PIXELSHADER
    float3 lunarViewDx;
    float3 lunarViewDy;
    McSkyRayFootprint(viewDir, lunarViewDx, lunarViewDy);
    float3 celestialDx = McCelestialDirection(lunarViewDx, NightSkyRotation.xy);
    float3 celestialDy = McCelestialDirection(lunarViewDy, NightSkyRotation.xy);
    float lunarPixelAngle = max(length(lunarViewDx), length(lunarViewDy));
#else
    float3 lunarViewDx = 0.0;
    float3 lunarViewDy = 0.0;
    float3 celestialDx = 0.0;
    float3 celestialDy = 0.0;
    float lunarPixelAngle = 0.0003;
#endif
    float3 spaceTransmittance = 1.0;
    float3 airglow = 0.0;
#if MATERIAL_SKY_ATMOSPHERE && PROJECT_SUPPORT_SKY_ATMOSPHERE
    float3 planetToEyeKm = (ResolvedView.SkyCameraTranslatedWorldOrigin -
                            ResolvedView.SkyPlanetTranslatedWorldCenterAndViewHeight.xyz) * CM_TO_SKY_UNIT;
    float planetRadiusKm = ResolvedView.SkyAtmosphereBottomRadiusKm;
    float atmosphereRadiusKm = ResolvedView.SkyAtmosphereTopRadiusKm;
    if (atmosphereRadiusKm > planetRadiusKm + 0.001)
    {
#if MCUE_SPACE_SKY
        spaceTransmittance = McSkyToBackgroundTransmittance(planetToEyeKm, viewDir, planetRadiusKm, atmosphereRadiusKm);
        [branch] if (NightAirglowIntensity > 0.0 && spaceNightUnlock < 1.0)
#else
        float3 airEntry = planetToEyeKm;
        bool crossesAtmosphere = true;
        if (length(airEntry) >= atmosphereRadiusKm)
        {
            float2 hit = McNightRaySphere(airEntry, viewDir, atmosphereRadiusKm);
            crossesAtmosphere = hit.x >= 0.0 && hit.y > hit.x + 0.001;
            airEntry += viewDir * (max(0.0, hit.x) + 0.001);
        }
        if (crossesAtmosphere)
        {
            spaceTransmittance = GetAtmosphereTransmittance(airEntry, viewDir, planetRadiusKm, atmosphereRadiusKm,
                                                          View.TransmittanceLutTexture, View.TransmittanceLutTextureSampler);
        }
        [branch] if (NightAirglowIntensity > 0.0)
#endif
        {
            float midpointKm;
            float path = McAirglowPath(planetToEyeKm, viewDir, planetRadiusKm, midpointKm);
            float3 sampleKm = planetToEyeKm + viewDir * midpointKm;
            float3 shellTransmittance = spaceTransmittance;
            if (path > 0.0 && length(sampleKm) < atmosphereRadiusKm)
            {
                float3 shellToSpace = GetAtmosphereTransmittance(sampleKm, viewDir, planetRadiusKm, atmosphereRadiusKm,
                                                               View.TransmittanceLutTexture, View.TransmittanceLutTextureSampler);
                shellTransmittance = saturate(spaceTransmittance / max(shellToSpace, 0.00001));
            }
            airglow = NightAirglowIntensity * path * shellTransmittance * float3(0.20, 0.64, 0.45) *
                     (1.0 - overcast * 0.55);
        }
    }
#endif

    // A low, direction-independent indigo base keeps clear nights above display black.
    airglow += float3(6.0, 10.0, 31.0) * (NightAirglowIntensity * horizonMask * (1.0 - overcast * 0.65));
#if MCUE_SPACE_SKY
    airglow *= 1.0 - spaceNightUnlock;
#endif
    float3 auroraRadiance = 0.0;
#if PIXELSHADER && MATERIAL_SKY_ATMOSPHERE && PROJECT_SUPPORT_SKY_ATMOSPHERE
    bool realtimeCapture = ResolvedView.RealTimeReflectionCapture != 0.0;
    bool auroraForView = realtimeCapture
        ? NightAuroraSkyLightCapture > 0.5 : ResolvedView.RenderingReflectionCaptureMask == 0.0;
#if MCUE_SPACE_SKY
    auroraForView = auroraForView && spaceNightUnlock < 1.0;
#endif
    [branch] if (NightAuroraIntensity > 0.001 && sunAlt < -0.0348995 && up > 0.0 && auroraForView &&
                 atmosphereRadiusKm - planetRadiusKm < NightAuroraGeometry.x)
    {
        FMcAuroraParameters aurora;
        aurora.Geometry = NightAuroraGeometry;
        aurora.Motion = NightAuroraMotion;
        aurora.Light = float4(NightAuroraIntensity, NightAuroraPalette, NightAuroraFilamentStrength, NightAuroraHorizonSin);
        aurora.ColorShift = float2(NightAuroraColorShiftStrength, NightAuroraColorShiftSpeed);
        aurora.Twilight = NightAuroraTwilight;
        aurora.Moonrise = NightAuroraMoonrise;
        aurora.Clock = NightAuroraClock;
        [branch] if (realtimeCapture)
        {
            auroraRadiance = EvaluateAuroraWorldDir(NightAuroraField, NightAuroraFieldSampler,
                planetToEyeKm, viewDir, planetRadiusKm, aurora, spaceTransmittance, 5u, lunarPixelAngle) *
                NightAuroraSkyLightScale;
        }
        else
        {
            FMcAuroraSegment segment;
            [branch] if (McAuroraTraceSegment(planetToEyeKm, viewDir, planetRadiusKm, aurora, segment))
            {
                float jitter = 0.5;
                if (View.BlueNoiseDimensions.z > 1)
                    jitter = ViewScalarBlueNoise(uint2(Parameters.SvPosition.xy), ResolvedView.StateFrameIndex);
                uint steps = McAuroraSteps(NightSkyQualityTier);
                auroraRadiance = McAuroraIntegrate(NightAuroraField, NightAuroraFieldSampler, viewDir,
                    aurora, segment, steps, jitter, lunarPixelAngle) * spaceTransmittance;
            }
        }
    }
#endif
    float3 background = 0.0;
    [branch] if (max(spaceTransmittance.r, max(spaceTransmittance.g, spaceTransmittance.b)) > 0.0001)
    {
#if MCUE_SPACE_SKY
        [branch] if (spaceNightUnlock < 1.0)
        {
#endif
        float3 galaxyLight = 0.0;
        [branch] if (NightMilkyWayIntensity > 0.0)
        {
            galaxyLight = McGalaxyRadiance(NightGalaxyMap, NightGalaxyMapSampler, celestial, celestialDx, celestialDy,
                                           NightDustContrast, NightGalaxyVeilMipBias, NightGalaxyVeilMix,
                                           NightGalaxyVeilFlowStrength, Clock, reflectionCapture,
                                           NightGemStars > 0.5 && !reflectionCapture) * NightMilkyWayIntensity;
        }

        float3 dim = 0.0;
        float3 hero = 0.0;
        bool drawDim = NightDimStarIntensity > 0.0;
        bool drawHero = NightHeroStarIntensity > 0.0;
        [branch] if (drawDim || drawHero)
        {
            float halo = NightSkyQualityTier > 0.5 ? saturate(NightHeroStarHalo) : 0.0;
            bool gemStars = NightGemStars > 0.5 && !reflectionCapture;
            float gemStrength = gemStars ? lerp(0.45, 0.25, smoothstep(0.08, 0.88, up)) : 0.0;
            float scintillation = reflectionCapture || gemStars ? 0.0 : NightStarScintillation *
                                  lerp(1.0, 0.15, smoothstep(0.13, 0.72, up));
            McAccumulateStars(NightGalaxyMap, NightGalaxyMapSampler, celestial, lunarPixelAngle, 108.0,
                              NightStarClusterStrength, 0.020,
                              saturate(NightHeroStarDensity * 0.0036), NightHeroStarRadiusDeg,
                              NightHeroStarSaturation, halo, drawDim, drawHero, Clock, scintillation, gemStrength, dim, hero);
            [branch] if (drawDim && NightSkyQualityTier > 0.5)
            {
                float fineGrid = NightSkyQualityTier > 1.5 ? 252.0 : 211.0;
                McAccumulateStars(NightGalaxyMap, NightGalaxyMapSampler, celestial, lunarPixelAngle, fineGrid,
                                  NightStarClusterStrength, 0.007, 0.0,
                                  NightHeroStarRadiusDeg, 0.0, 0.0, true, false, Clock, 0.0, 0.0, dim, hero);
            }
        }
        galaxyLight *= 1.0 - McAuroraMilkyWayMask(auroraRadiance);
        background = (galaxyLight + dim * NightDimStarIntensity + hero * NightHeroStarIntensity) *
#if MCUE_SPACE_SKY
                     lerp(smoothstep(-0.022, 0.215, up), 1.0, spaceFactor) *
                     lerp(1.0 - overcast * 0.72, 1.0, spaceNightUnlock);
        }
        [branch] if (spaceNightUnlock > 0.0 && NightMilkyWayIntensity > 0.0)
        {
            // Solar glare hides the survey's unresolved stellar texels close to the photosphere.
            float solarGlare = 1.0 - smoothstep(0.9962, 0.99981, dot(viewDir, SunDir.xyz));
            float3 survey = McOrbitalGalaxyRadiance(NightGalaxyMap, NightGalaxyMapSampler, celestial,
                celestialDx, celestialDy) * (NightMilkyWayIntensity * solarGlare);
            float horizon = lerp(smoothstep(-0.022, 0.215, up), 1.0, spaceFactor);
            background = lerp(background, survey * horizon * lerp(1.0 - overcast * 0.72, 1.0, spaceNightUnlock),
                spaceNightUnlock);
        }
#else
                     smoothstep(-0.022, 0.215, up) * (1.0 - overcast * 0.72);
#endif
    }
""" + LUNAR_SKY_RENDER + r"""
    float3 deep = lerp(background, moonRadiance, moonCoverage) + moonHalo;
    // The lunar silhouette occludes stars. Aurora emits in front of the entire lunar disk.
#if MCUE_SPACE_SKY
    sky += (airglow + deep * spaceTransmittance * (1.0 - surfaceHit.Coverage)) * max(nightFade, spaceNightUnlock);
    sky += auroraRadiance * (1.0 - spaceNightUnlock);
#else
    sky += (airglow + deep * spaceTransmittance) * nightFade + auroraRadiance;
#endif
}

#if MCUE_SPACE_SKY
float3 earthDx = 0.0;
float3 earthDy = 0.0;
#if PIXELSHADER
earthDx = ddx_coarse(viewDir);
earthDy = ddy_coarse(viewDir);
#endif
[branch] if (surfaceHit.Coverage > 0.0)
{
    sky += planetSurface * surfaceHit.Coverage * McShadeSpaceSurface(EarthAlbedo, EarthAlbedoSampler,
        EarthData, EarthDataSampler, PlanetCenterRelKm.xyz, viewDir, earthDx, earthDy,
        surfaceHit, radiusKm, topKm, PlanetScrollRad.xy, Clock, SunDir.xyz);
}
#endif

#if !MCUE_FULL_ORBIT
// Performance-tier lightweight sky-plane cloud fallback when VolumetricCloud is disabled
if (QualityTier < 0.5 && up > 0.02) {
    float2 skyProj = viewDir.xy / (up + 0.14) * 0.22 + WindVec.xy * Clock * 0.025;
    float c0 = Texture2DSampleLevel(WeatherTex, WeatherTexSampler, skyProj, 0).r;
    float c1 = Texture2DSampleLevel(WeatherTex, WeatherTexSampler, skyProj * 2.3 + float2(0.4, 0.2), 0).g;
    float cov = saturate((c0 * 0.65 + c1 * 0.35 - lerp(0.48, 0.18, overcast)) * 2.8);
    float fade = smoothstep(0.02, 0.22, up);
    float sunsetWarm = exp(-abs(sunAlt) * 6.0) * smoothstep(-0.1, 0.85, dot(viewDir, normalize(SunDir.xyz)));
    float3 dayCol = lerp(float3(1.05, 1.08, 1.15), float3(0.55, 0.60, 0.66), overcast);
    float3 warmCol = float3(1.65, 0.72, 0.36) * sunsetWarm * (1.0 - overcast * 0.7);
    float3 planeRadiance = (dayCol + warmCol) * max(0.0, CloudFallbackLum);
    [branch] if (CloudSHStrength > 0.0 && !reflectionCapture)
    {
        float3 diffuse = McCloudSH(viewDir * 1.0e4, CloudSH0, CloudSHX, CloudSHY, CloudSHZ, CloudSHCeiling);
        planeRadiance = lerp(planeRadiance, diffuse, saturate(CloudSHStrength * 2.5));
    }
    #if MCUE_SPACE_SKY
    fade *= SpaceCloudFade;
    #endif
    sky = lerp(sky, planeRadiance, cov * fade * 0.72);
}

// Thunder sky flash boost
#if MCUE_SPACE_SKY
horizonMask *= 1.0 - spaceNightUnlock;
#endif
sky += float3(0.55, 0.72, 1.0) * saturate(SkyFlash) * max(0.0, SkyFlashLum) * horizonMask;

#if MCUE_CIRRUS_SKY
[branch] if (CirrusControls.x > 0.0 && !reflectionCapture)
    sky = McCirrusOverSky(Parameters, sky, CameraPosition, viewDir, PlanetGroundOriginKm, PlanetRadiusKm,
        CirrusControls.x, SunDir.xyz, CirrusMoon, NightMoonHalo22Intensity,
        CloudSH0, CloudSHX, CloudSHY, CloudSHZ, NightCirrusSHStrength, CloudSHCeiling, Clock, float3(CirrusSeed, QualityTier, CirrusHeightKm), CirrusStorm);
[branch] if (ResolvedView.RealTimeReflectionCapture != 0.0 && NightCirrusCapture > 0.5 &&
             CirrusControls.x > 0.0 && sunAlt < -0.0348995)
    sky = McCirrusOverCapture(Parameters, sky, CameraPosition, viewDir, PlanetGroundOriginKm, PlanetRadiusKm,
        CirrusControls.x * smoothstep(0.0348995, 0.15643447, -sunAlt), CirrusMoon, Clock, float3(CirrusSeed, QualityTier, CirrusHeightKm), CirrusStorm);
#endif
#endif
return max(float3(0.0, 0.0, 0.0), sky);
"""


class MaterialGraph:
    def __init__(self, name, shading, blend, *, recreate=True, folder="/Game/Bridge"):
        path = f"{folder}/{name}"
        if recreate and assets.does_asset_exist(path):
            assets.delete_asset(path)
        self.material = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
            name, folder, unreal.Material, unreal.MaterialFactoryNew()
        )
        if not self.material:
            raise RuntimeError(f"Could not create {path}")
        if name in ("M_McSolid", "M_McWater", "M_McLava", "M_McFluidWater", "M_McFluidImpact", "M_McFluidLava", "M_McSkyDome", "M_CirrusSky", "M_McEndSkyDome") and not recreate:
            # Repeat until the editor has removed every old expression before rebuilding the retained package.
            count = library.get_num_material_expressions(self.material)
            while count:
                library.delete_all_material_expressions(self.material)
                remaining = library.get_num_material_expressions(self.material)
                if remaining >= count:
                    raise RuntimeError(f"Could not remove stale expressions from {path}")
                count = remaining
        else:
            library.delete_all_material_expressions(self.material)
        self.material.set_editor_property("shading_model", shading)
        self.material.set_editor_property("blend_mode", blend)

    def node(self, kind, x, y, **properties):
        expression = library.create_material_expression(self.material, getattr(unreal, f"MaterialExpression{kind}"), x, y)
        for key, value in properties.items():
            expression.set_editor_property(key, value)
        return expression

    def output(self, expression, pin):
        if not library.connect_material_property(expression, "", getattr(unreal.MaterialProperty, f"MP_{pin}")):
            raise RuntimeError(f"Could not connect {self.material.get_name()}.{pin}")

    def custom(self, name, code, channels, x, y, *, include_paths=(), extra_outputs=(), **inputs):
        output_type = getattr(unreal.CustomMaterialOutputType, f"CMOT_FLOAT{channels}")
        expression = self.node(
            "Custom", x, y, description=name, code=code, output_type=output_type, inputs=custom_inputs(*inputs)
        )
        if include_paths:
            expression.set_editor_property("include_file_paths", list(include_paths))
        if extra_outputs:
            outputs = []
            for label, size in extra_outputs:
                output = unreal.CustomOutput()
                output.set_editor_properties(dict(
                    output_name=label, output_type=getattr(unreal.CustomMaterialOutputType, f"CMOT_FLOAT{size}"),
                ))
                outputs.append(output)
            expression.set_editor_property("additional_outputs", outputs)
        for key, source in inputs.items():
            if isinstance(source, tuple):
                link(source[0], expression, key, source[1])
            else:
                link(source, expression, key)
        return expression

    def mask(self, source, channels, x, y):
        mask = self.node("ComponentMask", x, y, **{channel: channel in channels for channel in "rgba"})
        link(source, mask)
        return mask

    def texture(self, object_path, parameter, x, y, *, linear=False):
        texture = unreal.load_asset(object_path)
        if not texture:
            raise RuntimeError(f"Missing texture asset {object_path}")
        use_srgb = (not linear) and texture.get_editor_property("srgb")
        sampler = (
            unreal.MaterialSamplerType.SAMPLERTYPE_COLOR if use_srgb
            else unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR
        )
        return self.node(
            "TextureObjectParameter", x, y, parameter_name=parameter, texture=texture, sampler_type=sampler
        )

    def scalar(self, value, x, y):
        return self.node("Constant", x, y, r=value)

    def scalar_param(self, name, default, x, y):
        return self.node("ScalarParameter", x, y, parameter_name=name, default_value=default)

    def vector_param(self, name, default, x, y):
        return self.node("VectorParameter", x, y, parameter_name=name, default_value=default)

    def save(self, *, check_compile=False):
        errors = library.recompile_material(self.material)
        if check_compile and errors:
            raise RuntimeError(f"{self.material.get_name()} failed to compile:\n" + "\n".join(errors))
        if not assets.save_loaded_asset(self.material, False):
            raise RuntimeError(f"Could not save {self.material.get_name()}")
        count = library.get_num_material_expressions(self.material)
        unreal.log(f"MCUE_V26_MATERIAL_SAVED {self.material.get_name()} exprs={count}")


def water_optical_scale(graph, x, y):
    collection_name = "MPC_McWaterOptics"
    parameter_name = "WaterOpticalScale"
    path = f"/Game/Bridge/{collection_name}"
    if assets.does_asset_exist(path):
        collection = assets.load_asset(path)
    else:
        collection = tools.create_asset(collection_name, "/Game/Bridge", unreal.MaterialParameterCollection,
                                        unreal.MaterialParameterCollectionFactoryNew())
        if not collection:
            raise RuntimeError(f"Could not create {path}")
        parameter = unreal.CollectionVectorParameter()
        parameter.set_editor_property("parameter_name", parameter_name)
        parameter.set_editor_property("default_value", unreal.LinearColor(1.0, 1.0, 0.0, 0.0))
        collection.set_editor_property("vector_parameters", [parameter])
        if not assets.save_loaded_asset(collection, False):
            raise RuntimeError(f"Could not save {path}")
    return graph.node("CollectionParameter", x, y, collection=collection, parameter_name=parameter_name)


def lighting_lod_parameters(graph):
    path = "/Game/Bridge/MPC_McLightingLod"
    collection = assets.load_asset(path) if assets.does_asset_exist(path) else None
    names = ("LightingLodEyeHigh", "LightingLodEyeLow", "LightingLodSettings",
             "LightingLodCacheMin", "LightingLodCacheWrap", "LightingLodPeaks")
    if not collection:
        collection = tools.create_asset("MPC_McLightingLod", "/Game/Bridge", unreal.MaterialParameterCollection,
                                        unreal.MaterialParameterCollectionFactoryNew())
        if not collection:
            raise RuntimeError(f"Could not create {path}")
        parameters = []
        for name in names:
            parameter = unreal.CollectionVectorParameter()
            parameter.set_editor_property("parameter_name", name)
            parameter.set_editor_property("default_value", unreal.LinearColor(0.0, 0.0, 0.0, 0.0))
            parameters.append(parameter)
        collection.set_editor_property("vector_parameters", parameters)
        if not assets.save_loaded_asset(collection, False):
            raise RuntimeError(f"Could not save {path}")
    return [graph.node("CollectionParameter", -870, 1280 + index * 90, collection=collection,
                       parameter_name=name) for index, name in enumerate(names)]


def raster_sky_parameters(graph):
    path = "/Game/Bridge/MPC_McRasterSky"
    specs = (
        ("RasterSkyZenith", unreal.LinearColor(0.0, 0.0, 0.0, 0.0)),
        ("RasterSkyHorizon", unreal.LinearColor(0.0, 0.0, 0.0, 0.0)),
        ("RasterSkyGround", unreal.LinearColor(0.0, 0.0, 0.0, 0.0)),
        ("RasterSunBounce", unreal.LinearColor(0.0, 0.0, 1.0, 0.0)),
    )
    collection = assets.load_asset(path) if assets.does_asset_exist(path) else None
    if not collection:
        collection = tools.create_asset("MPC_McRasterSky", "/Game/Bridge", unreal.MaterialParameterCollection,
                                        unreal.MaterialParameterCollectionFactoryNew())
        if not collection:
            raise RuntimeError(f"Could not create {path}")
        parameters = []
        for name, default in specs:
            parameter = unreal.CollectionVectorParameter()
            parameter.set_editor_property("parameter_name", name)
            parameter.set_editor_property("default_value", default)
            parameters.append(parameter)
        collection.set_editor_property("vector_parameters", parameters)
        if not assets.save_loaded_asset(collection, False):
            raise RuntimeError(f"Could not save {path}")
    else:
        existing = list(collection.get_editor_property("vector_parameters"))
        existing_names = {str(param.get_editor_property("parameter_name")) for param in existing}
        changed = False
        for name, default in specs:
            if name not in existing_names:
                parameter = unreal.CollectionVectorParameter()
                parameter.set_editor_property("parameter_name", name)
                parameter.set_editor_property("default_value", default)
                existing.append(parameter)
                changed = True
        if changed:
            collection.set_editor_property("vector_parameters", existing)
            if not assets.save_loaded_asset(collection, False):
                raise RuntimeError(f"Could not save {path}")
    return [graph.node("CollectionParameter", -870, 2040 + index * 90, collection=collection,
                       parameter_name=name) for index, (name, _) in enumerate(specs)]


def lighting_ray_switch(graph, normal, ray_traced, x, y):
    switch = graph.node("RayTracingQualitySwitch", x, y)
    for pin, source in (("Normal", normal), ("RayTraced", ray_traced)):
        if isinstance(source, tuple):
            link(source[0], switch, pin, source[1])
        else:
            link(source, switch, pin)
    return switch


def terrain_weather_position(graph, y):
    return graph.node("WorldPosition", -1080, y,
                      world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE_NO_OFFSETS)


def terrain_weather_wind(graph, y):
    wind = graph.vector_param("TerrainWeatherWind", unreal.LinearColor(1, 0, 0, 0), -1080, y)
    clock = graph.scalar_param("TerrainWeatherClock", 0.0, -1080, y - 120)
    return (wind, "RGBA"), clock


def build_wet_coat(graph, uv, atlas_size, rect, normal_atlas, normal, porosity, metallic, base, base_roughness,
                   vertex, vertex_normal, precip_grid, grid_origin, grid_valid):
    gray = "/Engine/EngineResources/Gray"
    options = dict(include_paths=(WET_TERRAIN_INCLUDE,))
    position = terrain_weather_position(graph, -2040)
    history = graph.texture(gray, "TerrainWetHistory", -1080, -2150, linear=True)
    history_valid = graph.scalar_param("TerrainWetHistoryValid", 0.0, -1080, -2280)
    puddles = graph.scalar_param("TerrainWetPuddlesEnabled", 1.0, -1080, -2400)
    rain_enabled = graph.scalar_param("TerrainWetRainEnabled", 0.0, -1080, -3310)
    snow_enabled = graph.scalar_param("TerrainDynamicSnowEnabled", 0.0, -1080, -3430)
    rain_rate = graph.scalar_param("SurfaceRainRate", 0.0, -1080, -2520)
    clock = graph.scalar_param("TerrainPuddleClock", 0.0, -1080, -2640)
    footsteps = graph.texture(gray, "TerrainPuddleFootsteps", -1080, -2760, linear=True)
    foot_count = graph.scalar_param("TerrainPuddleFootstepCount", 0.0, -1080, -2890)
    wind = graph.vector_param("TerrainPuddleWind", unreal.LinearColor(1, 0, 0, 0), -1080, -3010)
    depression = graph.scalar_param("TerrainPuddleDepression", 0.0, -1080, -3130)
    weather_wind, weather_clock = terrain_weather_wind(graph, -3550)
    curvature = graph.custom(
        "Small-scale curvature from the existing stone normal",
        "return McWetMicroCurvature(UV, Dimensions.xy, BaseNormal);",
        1, -821, -1930, **options, UV=uv, Dimensions=atlas_size, BaseNormal=normal
    )
    permeable = graph.custom("Permeable grass, soil and sand", "return smoothstep(0.76, 0.90, saturate(Porosity));",
                             1, -820, -2360, Porosity=porosity)
    wet = graph.custom(
        "Column rain, snow and melt history with height masking",
        "return McWetTerrainState(Position, VertexNormal, Curvature, History, Precip, Origin, Valid, RainEnabled, Puddles, SnowEnabled, Rain, Permeable, Snow);",
        4, -675, -2150, **options, Position=position, VertexNormal=vertex_normal, Curvature=curvature,
        History=history, Precip=precip_grid, Origin=grid_origin, Valid=history_valid, Puddles=puddles, Rain=rain_rate,
        RainEnabled=rain_enabled, SnowEnabled=snow_enabled, Permeable=permeable, extra_outputs=(("Snow", 1),),
    )
    snow = (wet, "Snow")
    snow_detail = graph.custom(
        "Snow grain and sparse ice facets",
        "return McSnowDetail(Position, Cover, SnowNormal, OptionalNormal);",
        3, -675, -3430, **options, Position=position, Cover=snow,
        SnowNormal=graph.texture(gray, "TerrainFabSnowNormal", -1080, -3790, linear=True),
        OptionalNormal=graph.scalar_param("TerrainFabSnowNormalValid", 0.0, -1080, -3910),
    )
    wall_rain = graph.custom(
        "Gravity-driven exposed wall rain",
        "return McWetWallRain(Position, VertexNormal, Precip, Origin, GridValid, Rain * Enabled, Wind, Clock);",
        3, -675, -3650, **options, Position=position, VertexNormal=vertex_normal, Precip=precip_grid,
        Origin=grid_origin, GridValid=grid_valid, Rain=rain_rate, Enabled=rain_enabled, Wind=weather_wind, Clock=weather_clock,
    )
    color = graph.custom(
        "Soaked stone and snow albedo",
        "float absorb = saturate(Porosity) * (1.0 - Metallic);"
        "float cover = 0.024 * smoothstep(0.70, 5.6, Wet.w) + 0.20 * Wall.x;"
        "float3 stone = Base * (1.0 - Wet.x * lerp(0.025, 0.45, absorb)) * (1.0 - cover);"
        "float pigment = 0.92 + 0.08 * saturate(dot(Base, float3(.2126, .7152, .0722)));"
        "return lerp(stone, pigment * float3(0.79, 0.83, 0.88), Snow);",
        3, 100, -340, Base=base, Wet=wet, Porosity=porosity, Metallic=metallic, Snow=snow, Wall=wall_rain,
    )
    weight = graph.custom(
        "Thin dielectric film and pooled coverage",
        "float film = smoothstep(0.015, 0.90, Wet.x) * lerp(lerp(0.24, 0.15, saturate(Porosity)), 0.035, Permeable);"
        "float pool = lerp(film, lerp(0.68, 0.23, Permeable), smoothstep(lerp(0.48, 0.75, Permeable), 5.3, Wet.w));"
        "return max(lerp(0.32, 0.07, Permeable) * Wall.x, pool) * (1.0 - Snow);",
        1, -355, -2500, Wet=wet, Porosity=porosity, Permeable=permeable, Snow=snow, Wall=wall_rain,
    )
    roughness = graph.custom(
        "Independent water-surface roughness",
        "float pool = smoothstep(0.55, 5.0, Wet.w);"
        "float coat = lerp(0.33, 0.098, pool) - 0.038 * Wet.y * (1.0 - pool) + 0.016 * pool * Wet.z;"
        "coat = lerp(coat, lerp(0.54, 0.42, smoothstep(0.75, 2.3, Wet.w)), Permeable);"
        "return lerp(coat, lerp(0.13, 0.46, Permeable), saturate(Wall.x));",
        1, -150, -2310, Wet=wet, Permeable=permeable, Wall=wall_rain,
    )
    top_normal = graph.custom(
        "Water impulses, wall trails and snow normal",
        "float3 layer = McWetCoatNormal(Position, Parameters.TangentToWorld, Bottom, Wet, Coat, Clock, Footsteps, Feet, Origin.xy, Wind, Permeable);"
        "layer = McTerrainRainNormal(Parameters.TangentToWorld, NormalWS, layer, Wall, 0.38);"
        "return normalize(lerp(layer, float3(Bottom.xy * 0.20 + Detail.xy, 1.0), Snow));",
        3, -150, -2150, **options, Position=position, Bottom=normal, Wet=wet, Coat=weight, Clock=clock,
        Footsteps=footsteps, Feet=foot_count, Origin=grid_origin, Wind=wind,
        NormalWS=vertex_normal, Permeable=permeable, Wall=wall_rain, Snow=snow, Detail=snow_detail,
    )
    refraction = graph.custom(
        "Shallow bed refraction with the water surface kept in place",
        "return McPuddleBedRefraction(UV, Position, Parameters.CameraVector, Wet.w, Enabled, FullFace);",
        4, -525, -3060, **options, UV=uv, Position=position, Wet=wet, Enabled=depression, FullFace=(vertex, "A")
    )
    bed_uv = graph.custom("Texture coordinate on the apparent stone bed", "return UV + Refraction.xy;",
                          2, -275, -3060, UV=uv, Refraction=refraction)
    bed_normal = graph.custom(
        "Stone bed normal and local basin slope",
        "return McPuddleBedNormal(Atlas, UV, Refraction, Original, Parameters.TangentToWorld, Dimensions.xyz, Rect);",
        3, -275, -2920, **options, Atlas=normal_atlas, UV=uv, Refraction=refraction, Original=normal,
        Dimensions=atlas_size, Rect=rect
    )
    snow_bed = graph.custom("Reduced relief under snow", "return normalize(lerp(Bed, float3(Bed.xy * 0.20 + Detail.xy, 1.0), Cover));",
                            3, -82, -2840, Bed=bed_normal, Detail=snow_detail, Cover=snow)
    bottom_normal = graph.node("ClearCoatNormalCustomOutput", -150, -2000)
    link(snow_bed, bottom_normal)
    base_roughness = graph.custom("Snow crystals in the rough dielectric layer",
                                  "return lerp(Roughness, lerp(0.86, 0.23, Detail.z), Cover);",
                                  1, 100, -250, Roughness=base_roughness, Detail=snow_detail, Cover=snow)
    metallic = graph.custom("Dielectric snow coverage", "return Metallic * (1.0 - Cover);", 1, 100, -125,
                            Metallic=metallic, Cover=snow)
    return color, top_normal, weight, roughness, bed_uv, base_roughness, metallic


def build_glass_weather(graph, normal, vertex_normal, precip, grid_origin, grid_valid, roughness, window, texel):
    wet_options = dict(include_paths=(WET_TERRAIN_INCLUDE,))
    wind, clock = terrain_weather_wind(graph, -2990)
    position = terrain_weather_position(graph, -2430)
    drops = graph.custom(
        "Exposed window droplets",
        "return McTerrainGlassRain(Position, Normal, Precip, Origin, GridValid, Rain * Enabled, Wind, Clock, Drops, OptionalDrops);",
        3, -675, -2430, **wet_options, Position=position, Normal=vertex_normal,
        Precip=precip, Origin=grid_origin, GridValid=grid_valid,
        Rain=graph.scalar_param("SurfaceRainRate", 0.0, -1080, -2550),
        Enabled=graph.scalar_param("TerrainWetRainEnabled", 0.0, -1080, -2670), Wind=wind, Clock=clock,
        Drops=graph.texture("/Engine/EngineResources/Gray", "TerrainFabGlassDroplets", -1080, -3230, linear=True),
        OptionalDrops=graph.scalar_param("TerrainFabGlassDropletsValid", 0.0, -1080, -3350),
    )
    glass_normal = graph.custom("Polished window rim and droplets", """
        float3 N = McTerrainRainNormal(Parameters.TangentToWorld, NormalWS, Base, Drops, 0.42);
    #if PIXELSHADER && !RAYHITGROUPSHADER
        // Confine the bevel to the painted border. Connected edges already have
        // that texel trimmed. Fade subpixel detail instead of shimmering at range.
        float Footprint = max(length(ddx(Position)), length(ddy(Position)));
        float Paint = Window * smoothstep(0.435, 0.62, Texel.a);
        [branch] if (Paint > 0.0 && Footprint < 2.0)
        {
            float3 P = McTerrainWeatherPeriod(McTerrainWeatherPosition(Position), 100.0) - 50.0;
            float3 Rim = sign(P) * smoothstep(48.7, 50.0, abs(P)) * (1.0 - abs(NormalWS));
            float2 Slope = TransformWorldVectorToTangent(Parameters.TangentToWorld, Rim).xy;
            N = normalize(N + float3(Slope * (0.32 * Paint * (1.0 - smoothstep(0.35, 2.0, Footprint))), 0.0));
        }
    #endif
        return N;
    """, 3, -330, -2430, **wet_options, NormalWS=vertex_normal, Base=normal, Drops=drops,
        Position=position, Window=window, Texel=texel)
    # Flat opposite faces have parallel exit rays. A single screen-space IOR warp
    # shifts silhouettes and reveals the wrong side of an opaque edge.
    ior = graph.custom("Window refraction index",
                       "return lerp(1.08, 1.0, Window) + 0.027 * saturate(Drops.x);", 1, -330, -2310,
                       Drops=drops, Window=window)
    gloss = graph.custom("Dry glass and water film roughness", """
        // Vanilla uses a polished dielectric. Keep authored frosted glass rough.
        float dry = lerp(Roughness, max(Roughness, 0.06), Window);
    #if defined(FRONT_LAYER_TILE_SIZE)
        // UE 5.8 FrontLayerTranslucencyGBufferPS writes perceptual roughness
        // to the Lumen ray generator. Limit its smooth bias to polished windows.
        // Preserve the base pass BRDF, painted rim, rough packs and the rain film.
        float pane = Window * (1.0 - smoothstep(0.09, 0.17, dry));
        pane *= 1.0 - smoothstep(0.435, 0.66, Texel.a);
        dry = lerp(dry, dry * smoothstep(0.0, 1.0, dry), pane);
    #endif
        return lerp(dry, 0.12, 0.51 * saturate(Drops.x));
    """, 1, -330, -2550, Roughness=roughness, Drops=drops, Window=window, Texel=texel)
    return glass_normal, ior, gloss


def build_foliage_wind(graph, vegetation, light_uv):
    def motion(current, previous, y, rgba):
        now = graph.vector_param(current, unreal.LinearColor(0, 0, 0, 0), -1300, y)
        last = graph.vector_param(previous, unreal.LinearColor(0, 0, 0, 0), -1300, y - 125)
        switch = graph.node("PreviousFrameSwitch", -995, y)
        link(now, switch, "Current Frame", "RGBA" if rgba else "")
        link(last, switch, "Previous Frame", "RGBA" if rgba else "")
        return switch
    wind = motion("TerrainWeatherWind", "TerrainPreviousWind", -2800, True)
    phase = motion("TerrainWindPhase", "TerrainPreviousWindPhase", -3100, False)
    enabled = graph.scalar_param("TerrainFoliageWindEnabled", 0.0, -1080, -3220)
    shadow_wind = graph.scalar_param("TerrainFoliageShadowWind", 0.0, -1080, -3340)
    shadow_switch = graph.node("ShadowReplace", -795, -3220)
    link(enabled, shadow_switch, "Default")
    link(shadow_wind, shadow_switch, "Shadow")
    anchor = graph.custom("Base-anchored vegetation bend", "return float(uint(round(Packed.x * 65535.0)) & 127u) / 127.0;",
                          1, -770, -2650, Packed=light_uv) if vegetation else graph.scalar(1.0, -775, -2650)
    wpo = graph.custom(
        "Two-scale wind with shadow-pass control",
        f"return McTerrainFoliageWind(Parameters, Wind, Travel, Enabled, Anchor, {'true' if vegetation else 'false'});",
        3, -525, -2780, include_paths=(TERRAIN_WEATHER_INCLUDE,), Wind=wind,
        Travel=phase, Enabled=shadow_switch, Anchor=anchor,
    )
    graph.output(wpo, "WORLD_POSITION_OFFSET")
    if vegetation:
        # Remove the per-vertex bending bits before interpolating the existing block and sky light.
        unpacked_light = graph.custom("Plant vertex light", "return float2(float(uint(round(Packed.x * 65535.0)) & 65408u) / 65535.0, Packed.y);",
                                      2, -775, 680, Packed=light_uv)
        interpolated_light = graph.node("VertexInterpolator", -560, 680)
        link(unpacked_light, interpolated_light, "VS")
        return interpolated_light
    return light_uv


def build_terrain(name, blend, shading, *, two_sided=None, subsurface_scale=1.0, subsurface_opacity=0.62):
    water = shading == unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER
    thin_translucent = shading == unreal.MaterialShadingModel.MSM_THIN_TRANSLUCENT
    wet_coat = shading == unreal.MaterialShadingModel.MSM_CLEAR_COAT
    foliage = shading == unreal.MaterialShadingModel.MSM_TWO_SIDED_FOLIAGE
    vegetation = name == "M_McVegetation"
    translucent = blend == unreal.BlendMode.BLEND_TRANSLUCENT
    weather_material = wet_coat or foliage or translucent
    # UE recompiles during edits. Set Water / ThinTranslucent once the required output expression is wired.
    assembly_shading = unreal.MaterialShadingModel.MSM_DEFAULT_LIT if (water or thin_translucent) else shading
    graph = MaterialGraph(name, assembly_shading, blend, recreate=not (weather_material or water))
    graph.material.set_editor_property("two_sided", foliage if two_sided is None else two_sided)
    graph.material.set_editor_property("opacity_mask_clip_value", 0.5)

    uv = graph.node("TextureCoordinate", -1520, -140)
    light_uv = graph.node("TextureCoordinate", -875, 635, coordinate_index=1)
    if foliage:
        light_uv = build_foliage_wind(graph, vegetation, light_uv)
    if thin_translucent:
        # Decode before interpolation: neighbouring corners can have different light nibbles.
        payload = graph.custom("Window flag and undisturbed block light", """
            uint word = uint(round(Packed.x * 65535.0));
            return float3(float(word & 65408u) / 65535.0, Packed.y, float((word >> 6) & 1u));
        """, 3, -820, 755, Packed=light_uv)
        surface_data = graph.node("VertexInterpolator", -550, 710)
        link(payload, surface_data, "VS")
        light_uv = graph.mask(surface_data, "rg", -420, 740)
        window = graph.mask(surface_data, "b", -420, 850)
        graph.material.set_editor_property("screen_space_reflections", True)
        graph.material.set_editor_property("use_hq_forward_reflections", True)
    size = graph.vector_param("AtlasDimensions", unreal.LinearColor(16, 16, 0, 0), -1520, 30)
    mode = graph.scalar_param("TerrainFilter", 0.0, -1520, 205)
    white = "/Engine/EngineResources/WhiteSquareTexture"
    gray = "/Engine/EngineResources/Gray"

    # Resolve once from the original UV, before bending albedo and PBR for the puddle bed.
    bounds = graph.texture(gray, "AtlasSpriteBounds", -1520, 480, linear=True)
    rect = graph.custom("Source sprite in base texels", "return McSpriteRect(Bounds, UV, Dimensions.xyz);",
                        4, -1250, 500, include_paths=(SPRITE_INCLUDE,), Bounds=bounds, UV=uv, Dimensions=size)

    # Compute one offset from the original UV. Never feed the refracted UV or the
    # sampled normal back into the march. Keep the old gradients for all 3 planes.
    sample_code = SAMPLE
    extra = {}
    if name == "M_McSolid":
        delta = graph.custom("Dry solid terrain parallax", """
#if PIXELSHADER && !RAYHITGROUPSHADER
    float2 Dx = ddx(UV), Dy = ddy(UV);
    [branch] if (Enabled < 0.5 || Rain > 0.001 || Snowfall > 0.001) return 0;
    float4 Content = McPomContentRect(Lookup, UV, Dimensions.xy);
    [branch] if (Content.z <= Content.x) return 0;
    float SnowCover;
    float4 State = McWetTerrainState(Position, FaceNormal, 0, History, Precip, Origin, Valid,
                                     RainEnabled, Puddles, SnowEnabled, Rain, 0, SnowCover);
    [branch] if (State.x > 0 || State.w > 0 || SnowCover > 0) return 0;
    float3 Eye = mul(Parameters.TangentToWorld, Parameters.CameraVector);
    return McTerrainPomUV(DepthMap, DepthMapSampler, UV, Dimensions.xy, Content, Eye,
                          Dx, Dy, Enabled, Strength, 16.0) - UV;
#else
    return 0;
#endif
""", 2, -1890, 850, include_paths=(WET_TERRAIN_INCLUDE, "/MinecraftUEViewer/Private/McTerrainPom.ush"),
            UV=uv, Dimensions=size, Position=terrain_weather_position(graph, -3860),
            FaceNormal=graph.node("VertexNormalWS", -2140, 900),
            Enabled=graph.scalar_param("TerrainPomEnabled", 0.0, -2130, 1010),
            Strength=graph.scalar_param("TerrainPomStrength", 1.0, -2130, 1120),
            DepthMap=graph.texture(gray, "TerrainDepthAtlas", -2130, 1230, linear=True),
            Lookup=graph.texture(gray, "TerrainPomLookup", -2130, 1350, linear=True),
            History=graph.texture(gray, "TerrainWetHistory", -2130, 1470, linear=True),
            Precip=graph.texture(gray, "PrecipGrid", -2130, 1590, linear=True),
            Origin=graph.vector_param("PrecipGridOrigin", unreal.LinearColor(0, 0, 256, -64), -2130, 1710),
            Valid=graph.scalar_param("TerrainWetHistoryValid", 0.0, -2130, 1830),
            RainEnabled=graph.scalar_param("TerrainWetRainEnabled", 0.0, -2130, 1950),
            Puddles=graph.scalar_param("TerrainWetPuddlesEnabled", 1.0, -2130, 2070),
            SnowEnabled=graph.scalar_param("TerrainDynamicSnowEnabled", 0.0, -2130, 2190),
            Rain=graph.scalar_param("SurfaceRainRate", 0.0, -2130, 2310),
            Snowfall=graph.scalar_param("LocalSnow", 0.0, -2130, 2430))
        sample_code = """
#if RAYHITGROUPSHADER
    return McSpriteRaySample(Atlas, AtlasSampler, UV, Dimensions.xy, Rect);
#else
    return McSpriteSample(Atlas, AtlasSampler, UV + PomDelta, Dimensions.xyz, Rect, Mode, ddx(UV), ddy(UV));
#endif
"""
        extra["PomDelta"] = delta

    def sample(parameter, preview, y, atlas=None):
        if atlas is None:
            atlas = graph.texture(preview, parameter, -1520, y)
        return graph.custom(f"Sample {parameter}", sample_code, 4, -1100, y,
                            include_paths=(SPRITE_INCLUDE,), Atlas=atlas, UV=uv, Dimensions=size, Rect=rect, Mode=mode, **extra)

    pbr = sample("PbrAtlas", gray, 730)
    vertex = graph.node("VertexColor", -870, -170)

    # Shared weather / wetness inputs
    precip_grid = graph.texture(gray, "PrecipGrid", -1100, -830, linear=True)
    grid_origin = graph.vector_param("PrecipGridOrigin", unreal.LinearColor(0, 0, 256, -64), -1100, -680)
    grid_valid = graph.scalar_param("PrecipGridValid", 0.0, -1100, -560)
    local_rain = graph.scalar_param("LocalRain", 0.0, -860, -1080)

    p1 = graph.scalar_param("WaterP1", 0, -1320, -1700)
    debug = graph.scalar_param("WaterDebug", 0, -1320, -1810)
    face_uvs = {f"F{i}": graph.node("TextureCoordinate", -1500, -2050 - i * 96, coordinate_index=i)
                for i in range(2, 8)}

    if water:
        pack_normals = graph.texture(gray, "NormalAtlas", -1520, 330, linear=True)
        foam, debug_color, exit_transmission, sky_reflection = build_water(
            graph, vertex, pack_normals, uv, size, rect, mode, precip_grid, grid_origin, grid_valid, local_rain, p1, debug, face_uvs)
        albedo = sample("VoxelAtlas", white, -455)
        emissive_base = graph.scalar_param("EmissiveBase", 48.0, -610, 560)
        water_glow = graph.custom("Resource pack water emission",
                                  "return Debug > 0.5 ? DebugColor * DebugLuminance : ExitTransmission + SkyReflection + Texel.rgb * Tint.rgb * (Packed.b * EmissiveBase) * (1.0 - Foam);",
                                  3, -130, 555, Packed=pbr, Texel=albedo, Tint=vertex, Foam=foam,
                                  EmissiveBase=emissive_base, Debug=debug, DebugColor=debug_color,
                                  DebugLuminance=graph.scalar_param("WaterDebugLuminance", 520.0, -840, -1890),
                                  ExitTransmission=exit_transmission, SkyReflection=sky_reflection)
        graph.output(water_glow, "EMISSIVE_COLOR")
        graph.output(graph.mask(pbr, "a", -95, 825), "AMBIENT_OCCLUSION")
    else:
        albedo = sample("VoxelAtlas", white, -455)
        normal_atlas = graph.texture(gray, "NormalAtlas", -1520, 330)
        encoded_normal = sample("NormalAtlas", gray, 330, normal_atlas)
        tint = graph.custom("Biome tint and vertex AO", "return Texel.rgb * Tint;", 3, -608, -380,
                            Texel=albedo, Tint=vertex)
        normal = graph.custom(
            "LabPBR tangent-space normal",
            "return McTerrainLabNormal(Encoded);",
            3, -610, 330, include_paths=(TERRAIN_MATERIAL_RESPONSE,), Encoded=encoded_normal
        )
        porosity = graph.mask(encoded_normal, "a", -610, 470)
        roughness = graph.custom("Convert linear roughness to UE perceptual roughness",
                                 "return McTerrainLabRoughness(Packed.r);", 1, -610, 730,
                                 include_paths=(TERRAIN_MATERIAL_RESPONSE,), Packed=pbr)
        metallic = graph.mask(pbr, "g", -610, 830)
        fallback = graph.scalar_param("FallbackBlockFill", 0.0, -875, 497)
        sky_fill = graph.vector_param("FallbackSkyFill", unreal.LinearColor(0.0, 0.0, 0.0, 0.0), -860, 925)
        emissive_base = graph.scalar_param("EmissiveBase", 48.0, -875, 390)
        emissive_day = graph.scalar_param("EmissiveDayBoost", 0.0, -875, 290)
        ambient_floor = graph.vector_param("AmbientFloor", unreal.LinearColor(0.0, 0.0, 0.0, 0.0), -860, 1040)
        sky_occlusion = graph.scalar_param("OverworldSkyOcclusion", 0.0, -860, 1150)
        world_pos = graph.node("WorldPosition", -1100, -1080)
        clock = graph.scalar_param("EnvClock", 0.0, -1100, -950)
        local_snow = graph.scalar_param("LocalSnow", 0.0, -860, -980)
        wetness = (graph.scalar(0.0, -860, -880) if wet_coat else
                   graph.scalar_param("SurfaceWetness", 0.0, -860, -880))
        puddle_level = (graph.scalar(0.0, -860, -780) if foliage or wet_coat else
                        graph.scalar_param("PuddleLevel", 0.0, -860, -780))
        v_normal = graph.node("VertexNormalWS", -860, -680)

        shore = graph.custom("Dry shore", "return float2(0.0, 0.0);", 2, -600, -1890) if translucent or foliage else graph.custom(
            "Water film and porous shore wetness from mesh contact segments",
            r"""
            if (Enabled < 0.5) return 0.0;
            float3 A[2] = {float3(F2, F3.x), float3(F5, F6.x)};
            float2 B[2] = {float2(F3.y, F4.x), float2(F6.y, F7.x)};
            float2 Fade = float2(F4.y, F7.y);
            float2 Wet = 0.0;
            [unroll] for (uint I = 0; I < 2; ++I)
            {
                float Span = B[I].x;
                float3 Segment = float3(max(0, Span), max(0, -Span), B[I].y);
                float LengthSq = dot(Segment.xy, Segment.xy);
                if (LengthSq < 0.0001) continue;
                float T = saturate(dot(-A[I].xy, Segment.xy) / LengthSq);
                float3 Near = A[I] + Segment * T;
                float Above = -Near.z;
                float Lateral = length(Near.xy);
                float Height = max(0, Above);
                float Dist = length(float2(Lateral, Height));
                float Reach = lerp(13.0, 34.0, saturate(Porosity));
                float Film = 1.0 - smoothstep(2.0, 10.0, Dist);
                float Bulk = 1.0 - smoothstep(4.0, Reach, Dist);
                float WettedSide = smoothstep(-4.0, -0.9, Above);
                Wet = max(Wet, float2(Bulk * Fade[I], Film * pow(Fade[I], 4)) * WettedSide);
            }
            return Wet;
            """, 2, -600, -1890, Enabled=p1, Porosity=porosity, **face_uvs
        )
        wet_surface = graph.custom(
            "Weather surface wetness, puddles and snow frost",
            TERRAIN_WETNESS, 4, -220, -340,
            Albedo=tint, NormalTS=normal, Roughness=roughness, Metallic=metallic, Porosity=porosity,
            WorldPos=world_pos, VertexNormalWS=v_normal, Clock=clock,
            Wetness=wetness, PuddleLevel=puddle_level, LocalRain=local_rain, LocalSnow=local_snow, Shore=shore,
            PrecipGrid=precip_grid, GridOrigin=grid_origin, GridValid=grid_valid
        )
        final_albedo = graph.mask(wet_surface, "rgb", 80, -380)
        final_rough = graph.mask(wet_surface, "a", 80, -250)
        if vegetation:
            final_rough = graph.custom("Matte grass and petal roughness",
                                       "return max(Roughness, lerp(0.94, 0.86, saturate(Wetness)));",
                                       1, 290, -250, Roughness=final_rough, Wetness=wetness)
        if wet_coat:
            final_albedo, final_normal, coat_weight, coat_roughness, bed_uv, final_rough, metallic = build_wet_coat(
                graph, uv, size, rect, normal_atlas, normal, porosity, metallic, final_albedo, final_rough, vertex, v_normal,
                precip_grid, grid_origin, grid_valid)
            link(bed_uv, albedo, "UV")
            link(bed_uv, pbr, "UV")
        elif translucent:
            final_normal, glass_ior, final_rough = build_glass_weather(
                graph, normal, v_normal, precip_grid, grid_origin, grid_valid, final_rough, window, albedo)
            metallic = graph.custom("Glass dielectric interface", "return Metal * (1.0 - Window);",
                                    1, -320, 980, Metal=metallic, Window=window)
        else:
            final_normal = graph.custom(
                "Puddle normal flattening and rain ripples",
                TERRAIN_WET_NORMAL, 3, -180, 220,
                NormalTS=normal, WorldPos=world_pos, VertexNormalWS=v_normal, Clock=clock,
                PuddleLevel=puddle_level, LocalRain=local_rain,
                PrecipGrid=precip_grid, GridOrigin=grid_origin, GridValid=grid_valid
            )
        eye_high, eye_low, lod_settings, cache_min, cache_wrap, lod_peaks = lighting_lod_parameters(graph)
        sky_zenith, sky_horizon, sky_ground, sun_bounce = raster_sky_parameters(graph)
        unlit_fixture = shading == unreal.MaterialShadingModel.MSM_UNLIT
        tint_cache = graph.texture("/Engine/EngineResources/DefaultVolumeTexture", "LightingLodVolume",
                                   -870, 1880, linear=True)
        normal_setup = (
            "float3 worldNormal = WorldNormal;" if unlit_fixture
            else "float3 worldNormal = TransformTangentVectorToWorld(Parameters.TangentToWorld, NormalTS);"
        )
        normal_input = dict(WorldNormal=v_normal) if unlit_fixture else dict(NormalTS=final_normal)
        emission_parts = graph.custom("Surface emission, sky and legacy light", f"""
            Surface = 0.0;
            if (Debug > 5.5 && Debug < 6.5) return float3(Shore.r, Shore.g * 0.68, 0.02) * 24.0;
            float flags;
            float level = McTerrainBlockLight(LightUV.x, flags);
            float mode = fmod(flags,8.0);
            float block = flags < 8.0 ? level : 0;
            float mask = Packed.b;
            if (mode > 0.5 && mode < 1.5) mask = 0;
            if (mode > 1.5) {{
                float y = dot(Texel.rgb, float3(.2126, .7152, .0722));
                float peak = max(Texel.r, max(Texel.g, Texel.b));
                float value = .5 * (peak + y);
                if (mode > 4.5) {{
                    // Preserve the hue of dark mineral grains while keeping bright deposits subtle.
                    mask *= .006 / (.012 + .988*peak);
                }} else if (mode > 3.5) {{
                    float reference = max(1.0/255.0, (1.0-mask)/.75);
                    float ring = smoothstep(.89, 1.005, y / reference);
                    mask = .018 + saturate(4.0*mask) * .30 * ring * ring;
                }} else if (mode > 2.5) {{
                    mask = smoothstep(.032, .74, value);
                }} else {{
                    mask *= .035 + .965 * smoothstep(.015, .80, value);
                }}
            }}
            if (flags >= 8.0) mask *= pow(level,1.25);
            float emissiveGain = EmissiveBase + EmissiveDayBoost * (LightUV.y * LightUV.y);
            Surface = Pigment * (mask * emissiveGain);
            if (SkyZenith.a > 0.001 && abs(SunBounce.a - 7.0) < 0.5) Surface = 0.0;
            {normal_setup}
            return McTerrainAmbientColorDirectional(Tint, block, LightUV.y, Packed.a,
                Fill, Sky.rgb, AmbientFloor.rgb, SkyOcclusion, LodSettings.x,
                worldNormal, SkyZenith, SkyHorizon, SkyGround, SunBounce);
            """, 3, -130, 555, Packed=pbr, Texel=albedo, Pigment=tint, Tint=final_albedo, Fill=fallback, Sky=sky_fill, LightUV=light_uv,
            EmissiveBase=emissive_base, EmissiveDayBoost=emissive_day, AmbientFloor=ambient_floor,
            SkyOcclusion=sky_occlusion, Shore=shore, Debug=debug, LodSettings=lod_settings,
            SkyZenith=sky_zenith, SkyHorizon=sky_horizon, SkyGround=sky_ground, SunBounce=sun_bounce,
            **normal_input, include_paths=(TERRAIN_MATERIAL_RESPONSE,), extra_outputs=(("Surface", 3),))
        surface = (emission_parts, "Surface")
        clamped_surface = graph.custom("Distance limit for visible emitter peaks", """
            return McLightingLodClamp(Parameters, Surface, EyeHigh.rgb, EyeLow.rgb, Peaks, SmallFixture);
            """, 3, 110, 660, include_paths=(LIGHTING_LOD_INCLUDE,), Surface=surface, EyeHigh=eye_high,
            EyeLow=eye_low, Peaks=lod_peaks, SmallFixture=graph.scalar(float(unlit_fixture), -220, 1230))
        surface_output = lighting_ray_switch(graph, clamped_surface, surface, 370, 660)
        block_fill = graph.custom("Primary-view Minecraft block light", """
            if (Debug > 5.5 && Debug < 6.5) return 0.0;
            if (SkyZenith.a > 0.001 && abs(SunBounce.a - 7.0) < 0.5) return 0.0;
            return McLightingLodFill(Parameters, Cache, CacheSampler, LightUV.x, Albedo, EyeHigh.rgb, EyeLow.rgb,
                Settings, CacheMin, CacheWrap, ReceivesDirect);
            """, 3, 110, 900, include_paths=(LIGHTING_LOD_INCLUDE,), Cache=tint_cache, LightUV=light_uv,
            Albedo=final_albedo, EyeHigh=eye_high, EyeLow=eye_low, Settings=lod_settings, CacheMin=cache_min,
            CacheWrap=cache_wrap, ReceivesDirect=graph.scalar(float(not unlit_fixture), -220, 1350), Debug=debug,
            SkyZenith=sky_zenith, SunBounce=sun_bounce)
        fill_output = lighting_ray_switch(graph, block_fill, graph.scalar(0.0, 110, 1140), 370, 900)
        emissive = graph.custom("Terrain emission and direct-view fill", "return Ambient + Surface + Fill;", 3,
                                600, 650, Ambient=emission_parts, Surface=surface_output, Fill=fill_output)

        texture_ao = graph.mask(pbr, "a", -320, 825)
        occlusion = graph.custom("LabPBR occlusion with Minecraft sky and block light", """
            float Flags;
            float BlockLight = McTerrainBlockLight(LightUV.x, Flags);
            return lerp(TextureAO, McTerrainSkyOcclusion(TextureAO, LightUV.y, BlockLight), SkyOcclusion);
            """,
            1, -95, 825, TextureAO=texture_ao, LightUV=light_uv, SkyOcclusion=sky_occlusion,
            include_paths=(TERRAIN_SKY_LIGHT_INCLUDE,))
        if shading == unreal.MaterialShadingModel.MSM_UNLIT:
            graph.output(emissive, "EMISSIVE_COLOR")
        elif wet_coat:
            # Incandescent molten lava and strong glowing solid blocks must never accumulate rain puddles,
            # clear-coat mirror films, snow frost, or GGX rect-light specular/diffuse washout hotspots up close.
            hot_surface = graph.custom(
                "Hot emissive surface suppression for lava and glowing solid blocks",
                """
                float flags;
                float level = McTerrainBlockLight(LightUV.x, flags);
                float mode = fmod(flags, 8.0);
                float isLive = step(1.5, mode) * step(mode, 2.5);
                float isSource = step(7.5, flags) * smoothstep(0.70, 0.90, level);
                float hotLava = isLive * isSource * smoothstep(0.70, 0.92, Packed.b);
                float hotEmitter = max(hotLava, isSource * smoothstep(0.55, 0.90, Packed.b));
                return float2(hotLava, hotEmitter);
                """,
                2, 220, -470, include_paths=(TERRAIN_SKY_LIGHT_INCLUDE,), LightUV=light_uv, Packed=pbr
            )
            solid_albedo = graph.custom(
                "Suppress external diffuse washout and snow frost on molten lava",
                "return lerp(WetAlbedo, DryAlbedo * 0.12, saturate(Hot.x));",
                3, 250, -360, WetAlbedo=final_albedo, DryAlbedo=tint, Hot=hot_surface
            )
            solid_rough = graph.custom(
                "Keep molten lava viscous and matte without wet gloss",
                "return max(WetRough, lerp(0.0, 0.94, saturate(Hot.x)));",
                1, 250, -250, WetRough=final_rough, Hot=hot_surface
            )
            solid_specular = graph.custom(
                "Suppress dielectric specular highlights on molten lava",
                "return lerp(0.5, 0.0, saturate(Hot.x));",
                1, 250, -155, Hot=hot_surface
            )
            solid_normal = graph.custom(
                "Exclude rain ripples and snow normals from molten lava",
                "return normalize(lerp(WetNormal, BaseNormal, saturate(Hot.x)));",
                3, 250, -60, WetNormal=final_normal, BaseNormal=normal, Hot=hot_surface
            )
            solid_coat = graph.custom(
                "Prevent rain clear-coat puddles on hot emitting blocks",
                "return Coat * (1.0 - saturate(Hot.y));",
                1, 250, 45, Coat=coat_weight, Hot=hot_surface
            )
            # With Clear Coat, Lumen applies sharp reflections only to the film.
            # At zero coverage that loses the base's entire traced reflection.
            # Select Default Lit while the film rounds to zero in the GBuffer.
            model = unreal.MaterialShadingModel
            graph.material.set_editor_property("shading_model", model.MSM_FROM_MATERIAL_EXPRESSION)
            dry = graph.node("ShadingModel", 260, 340, shading_model=model.MSM_DEFAULT_LIT)
            wet = graph.node("ShadingModel", 260, 220, shading_model=model.MSM_CLEAR_COAT)
            shading_choice = graph.node("If", 500, 140, const_b=0.5 / 255.0)
            link(solid_coat, shading_choice, "A")
            link(wet, shading_choice, "A > B")
            link(dry, shading_choice, "A < B")
            # The raw CustomData outputs are hidden from the editor's Python enum.
            attributes = graph.node("MakeMaterialAttributes", 490, -255)
            for pin, expression in (("BaseColor", solid_albedo), ("Specular", solid_specular),
                                    ("Roughness", solid_rough),
                                    ("Metallic", metallic), ("AmbientOcclusion", occlusion),
                                    ("EmissiveColor", emissive), ("Normal", solid_normal),
                                    ("ClearCoat", solid_coat), ("ClearCoatRoughness", coat_roughness),
                                    ("ShadingModel", shading_choice)):
                link(expression, attributes, pin)
            graph.material.set_editor_property("use_material_attributes", True)
            graph.output(attributes, "MATERIAL_ATTRIBUTES")
        else:
            graph.output(final_albedo, "BASE_COLOR")
            graph.output(final_rough, "ROUGHNESS")
            graph.output(metallic, "METALLIC")
            graph.output(occlusion, "AMBIENT_OCCLUSION")
            graph.output(emissive, "EMISSIVE_COLOR")
            graph.output(final_normal, "NORMAL")

        if foliage:
            specular = graph.custom("Matte foliage specular in dry and wet weather",
                                    ("return lerp(0.08, 0.12, saturate(Wetness));" if vegetation else
                                     "return lerp(0.12, 0.18, saturate(Wetness));"),
                                    1, 290, -110, Wetness=wetness)
            graph.output(specular, "SPECULAR")
            if subsurface_scale != 1.0:
                sss_scale = graph.scalar_param("VegetationSubsurfaceScale", subsurface_scale, -355, 40)
                sss_color = graph.custom(
                    "Pigment and highlight control for vegetation transmission", r"""
                    float3 pigment = pow(saturate(Albedo), 1.22);
                    float peak = max(pigment.r, max(pigment.g, pigment.b));
                    return pigment * (saturate(Scale) / (1.0 + 1.45 * peak));
                    """, 3, -130, 10,
                    Albedo=final_albedo, Scale=sss_scale
                )
                graph.output(sss_color, "SUBSURFACE_COLOR")
            else:
                graph.output(final_albedo, "SUBSURFACE_COLOR")
            graph.output(graph.scalar(subsurface_opacity, -130, 105), "OPACITY")

    if blend == unreal.BlendMode.BLEND_MASKED:
        coverage = graph.custom("Minecraft alpha coverage",
                                "float a = Texel.a * VertexAlpha; return a < 0.1 ? 0.0 : a;",
                                1, -355, -165, Texel=albedo, VertexAlpha=(vertex, "A"))
        graph.output(coverage, "OPACITY_MASK")
    elif translucent:
        if thin_translucent:
            glass_optics = graph.custom(
                "Physical stained-glass RGB transmission and coverage",
                """
                float a = saturate(Texel.a * VertexAlpha);
                if (Window > 0.5)
                {
                    // ThinTranslucent already applies the two Fresnel factors. Each
                    // covered window has a specular layer even on clear sprite pixels.
                    SurfaceCoverage = 1.0;
                    // Preserve the painted pixel rim without an opaque, glowing inner frame.
                    // The 1.20.1 stained sprite uses 102/255 in the centre and
                    // 163/255 on its frame. Keep the centre purely transmissive.
                    TopOpacity = 0.155 * smoothstep(0.435, 0.66, a) + 0.075 * smoothstep(0.7, 0.99, a);
                    if (a < 0.08 || a > 0.98) return 1.0.xxx;
                #if PIXELSHADER
                    // A short normal probe distinguishes a real absorption volume
                    // from clear/tinted glass or an explicit resource-pack opt-out.
                    float3 N = normalize(NormalWS);
                    float3 T = McGlassTrace(Position + N, -N, 2.0);
                    if (any(T < 0.99999)) return 1.0.xxx;
                #endif
                    // Keep coloured windows visible when volume lighting is disabled.
                    float3 dye = saturate(Albedo);
                    float peak = max(dye.r, max(dye.g, dye.b));
                    float3 tint = dye / max(0.12, peak);
                    return lerp(1.0.xxx, tint * lerp(0.42, 0.94, peak), 0.76 * smoothstep(0.08, 0.30, a));
                }
                if (a < 0.08)
                {
                    SurfaceCoverage = 0.0;
                    TopOpacity = 0.0;
                    return float3(1.0, 1.0, 1.0);
                }
                float3 col = saturate(Albedo);
                float peak = max(col.r, max(col.g, col.b));
                float minC = min(col.r, min(col.g, col.b));
                float chroma = (peak > 1.0e-4) ? saturate((peak - minC) / peak) : 0.0;
                float3 normHue = (peak > 1.0e-4) ? (col / peak) : float3(1.0, 1.0, 1.0);
                float3 tintedFilter = pow(max(normHue, float3(1.0e-4, 1.0e-4, 1.0e-4)), 1.65) * lerp(0.50, 0.92, peak);
                float3 neutralFilter = lerp(float3(0.08, 0.08, 0.08), float3(0.95, 0.95, 0.95), peak);
                float3 glassFilter = lerp(neutralFilter, tintedFilter, chroma);
                SurfaceCoverage = smoothstep(0.06, 0.14, a);
                // Vanilla Minecraft stained glass panes have center alpha ~0.298 (76/255); reach full filter
                // strength by a=0.25 so backlit and head-on stained glass never looks washed out or clear.
                float filterWeight = smoothstep(0.06, 0.25, a) * lerp(0.72, 0.92, chroma);
                float3 transmittance = clamp(lerp(float3(1.0, 1.0, 1.0), glassFilter, filterWeight), 0.025, 1.0);
                float borderMask = smoothstep(0.76, 0.96, a);
                float paneTop = lerp(a * 0.48, a * 0.30, chroma);
                TopOpacity = lerp(paneTop, a, borderMask);
                return transmittance;
                """,
                3, -120, -165,
                Texel=albedo, VertexAlpha=(vertex, "A"), Albedo=final_albedo, Window=window, NormalWS=v_normal,
                Position=terrain_weather_position(graph, -3500),
                include_paths=("/MinecraftUEViewer/Private/McGlassTrace.ush",),
                extra_outputs=(("SurfaceCoverage", 1), ("TopOpacity", 1)),
            )
            if not library.connect_material_property(glass_optics, "TopOpacity", unreal.MaterialProperty.MP_OPACITY):
                raise RuntimeError(f"Failed connecting TopOpacity -> OPACITY on {name}")
            thin_out = graph.node("ThinTranslucentMaterialOutput", 340, -165)
            trans_pin, cov_pin = library.get_material_expression_input_names(thin_out)
            link(glass_optics, thin_out, trans_pin)
            link(glass_optics, thin_out, cov_pin, "SurfaceCoverage")
            graph.material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_THIN_TRANSLUCENT)
        else:
            coverage = graph.custom("Minecraft alpha coverage",
                                    "float a = Texel.a * VertexAlpha; return a < 0.1 ? 0.0 : a;",
                                    1, -355, -165, Texel=albedo, VertexAlpha=(vertex, "A"))
            graph.output(coverage, "OPACITY")
        graph.material.set_editor_property("translucency_lighting_mode",
                                           unreal.TranslucencyLightingMode.TLM_SURFACE_PER_PIXEL_LIGHTING)
        graph.material.set_editor_property("refraction_method", unreal.RefractionMode.RM_INDEX_OF_REFRACTION)
        graph.output(glass_ior, "REFRACTION")

    graph.save(check_compile=weather_material or water)
    if name == "M_McWater":
        build_terrain("M_McFluidWater", blend, shading, two_sided=two_sided)


def lunar_surface_inputs(graph, x, y):
    albedo = graph.texture("/Game/Bridge/LunarSky/T_McMoonAlbedo_4K", "LunarAlbedo", x, y)
    relief_texture = assets.load_asset("/Game/Bridge/LunarSky/T_McMoonNormal_4K")
    if not relief_texture:
        raise RuntimeError("Missing Minecraft lunar relief texture")
    relief = graph.node("TextureObjectParameter", x, y + 140, parameter_name="LunarRelief",
                        texture=relief_texture, sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL)
    diameter = graph.scalar_param("MoonAngularDiameterDegrees", 2.9, x, y + 280)
    return dict(LunarAlbedo=albedo, LunarRelief=relief, MoonDiameter=diameter)


def build_water(graph, tint, pack_normals, uv, size, rect, mode, precip_grid, grid_origin, grid_valid, local_rain,
                p1, debug, faces):
    def pixel(name, code, channels, x, y, *, fallback="0.0", **kwargs):
        return graph.custom(name, f"#if PIXELSHADER\n{code}\n#else\nreturn {fallback};\n#endif",
                            channels, x, y, include_paths=(WATER_P3_INCLUDE, WATER_INTERFACE_INCLUDE), **kwargs)

    def simulation_texture(parameter, y):
        return graph.texture(WATER_FALLBACK, parameter, -1520, y, linear=True)

    displacement = simulation_texture("DisplacementFoamTex", -1480)
    derivatives = simulation_texture("DerivativesTex", -1260)
    moments = simulation_texture("SlopeMomentsTex", -1150)
    caustics = simulation_texture("CausticsTex", -1030)
    ready = graph.scalar_param("WaterSimReady", 0.0, -860, -1460)
    wind = graph.scalar_param("WindStrength", 0.18, -860, -1360)
    smoothing = graph.scalar_param("WaterSmoothing", 0.0, -860, -1160)
    pack_weight = graph.scalar_param("WaterLabPbrNormalWeight", 0.0, -860, -1260)
    relative_pos = graph.node("WorldPosition", -1100, -1080,
                              world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE_NO_OFFSETS)
    water_grid = graph.texture("/Engine/EngineResources/Gray", "WaterGrid", -1520, -1560, linear=True)
    water_field = graph.texture("/Engine/EngineResources/Gray", "WaterField", -1520, -1660, linear=True)
    water_surface = graph.texture("/Engine/EngineResources/Gray", "WaterSurface", -1520, -1695, linear=True)
    water_info = graph.vector_param("WaterGridInfo", unreal.LinearColor(0, 0, -64, 0), -1520, -1750)
    ripple = graph.texture("/Engine/EngineResources/Gray", "WaterRipple", -1520, -2440, linear=True)
    ripple_topology = graph.texture("/Engine/EngineResources/Gray", "WaterRippleTopology", -1850, -2440, linear=True)
    ripple_layers = graph.scalar_param("WaterRippleLayers", 0.0, -1850, -2550)
    ripple_info = graph.vector_param("WaterRippleInfo", unreal.LinearColor(0, 0, 0, 0), -1520, -2550)
    ripple_rain = graph.scalar_param("WaterRippleRain", 0.0, -1520, -2660)
    p3 = graph.scalar_param("WaterP3Enabled", 0.0, -1520, -2760)
    wpo_enabled = graph.scalar_param("WaterWpoEnabled", 0.0, -1520, -2860)
    loaded_sections = graph.texture("/Engine/EngineResources/Gray", "WaterHandoffSections", -1520, -2950, linear=True)
    handoff_info = graph.vector_param("WaterHandoffInfo", unreal.LinearColor(0, 0, 0, 0), -1520, -3070)
    global_rain = graph.scalar_param("GlobalWaterRain", 0, -1280, -1500)
    turbidity = graph.scalar_param("StormWaterTurbidity", 0, -1100, -430)
    clock = graph.scalar_param("EnvClock", 0, -1280, -1570)
    flow, strength, drop, face_mode, west_east, north_south = (faces[f"F{i}"] for i in range(2, 8))
    p2 = graph.scalar_param("WaterP2", 0.0, -1150, -2080)
    optical_scale = water_optical_scale(graph, -1150, -1970)
    flat = graph.scalar_param("WaterP2FlatInterface", 0.0, -1150, -2190)
    eye_in_water = graph.scalar_param("WaterEyeInWater", 0.0, -860, -2060)
    exit_face = pixel("Camera-side check for the underside of a free water surface",
                      "return McWaterExitFace(Parameters, EyeInWater, Mode.x, Debug);", 1, -600, -2020,
                      EyeInWater=eye_in_water, Mode=face_mode, Debug=debug)
    exit_optics = pixel("Water-to-air direction and Fresnel including total internal reflection",
                        "return McWaterExitOptics(Parameters, ExitFace, Flat);", 4, -340, -2000, ExitFace=exit_face, Flat=flat)
    site = graph.custom("Continuously filtered water depth, shore, fetch and exposure", """
        #if PIXELSHADER
        return McWaterSite(Parameters, Grid, Field, Surface, Origin, Valid, max(P1, P3), Mode.x, Coverage);
        #else
        Coverage = 0.0;
        return float4(-1, 0, 0, 0);
        #endif
        """, 4, -960, -1750, include_paths=(WATER_P3_INCLUDE,), extra_outputs=(("Coverage", 1),),
        Grid=water_grid, Field=water_field, Surface=water_surface, Origin=water_info, Valid=(water_info, "A"),
        P1=p1, P3=p3, Mode=face_mode)
    coverage = (site, "Coverage")
    local_ripple = pixel("Local free-surface gradient, foam history and height",
                         "return McWaterLayeredRipple(Parameters, Ripple, float4(Domain, CellSize), GridInfo, Site, Coverage, Mode.x, Topology, Layers);", 4, -695, -2450,
                         Mode=face_mode, Topology=ripple_topology, Layers=ripple_layers,
                         Ripple=ripple, Domain=ripple_info, CellSize=(ripple_info, "A"), GridInfo=water_info, Site=site, Coverage=coverage)
    ice = pixel("Damping and optical preset near surface ice",
                "return McWaterIce(Parameters, Field, Origin.xyz, Site, Enabled);", 1, -950, -2630,
                Field=water_field, Origin=water_info, Site=site, Enabled=p3)
    ice, habitat = mc_fluid_habitat.sample(graph, face_mode, ice)
    waves = pixel("Near and far weights for the three water spectra",
                  "return McWaterP1Waves(Site, Coverage, P1, Mode, Ice, Smoothing);", 3, -700, -1630, fallback="1.0",
                  Site=site, Coverage=coverage, P1=p1, Mode=face_mode, Ice=ice, Smoothing=smoothing)
    waves = mc_fluid_habitat.fetch(graph, waves, habitat)
    exposure = pixel("Rain exposure at the water surface", """
                     return McWaterRainWithLocalRipple(Parameters, Grid, Origin, Valid, LocalRain, GlobalRain, P1,
                         Mode.x, Site, Coverage, Domain, RippleRain, WaterOrigin.xyz);
                     """, 1, -600, -1060, Grid=precip_grid, Origin=grid_origin, Valid=grid_valid,
                     LocalRain=local_rain, GlobalRain=global_rain, P1=p1, Mode=face_mode, Site=site,
                     Domain=ripple_info, RippleRain=ripple_rain, WaterOrigin=water_info, Coverage=coverage)
    flow_map = graph.texture("/Engine/EngineResources/Gray", "WaterFlowField", -1820, -3240, linear=True)
    flow_mode = graph.scalar_param("WaterFlowMode", 0, -1820, -3350)
    falls = graph.scalar_param("WaterFluidFalls", 0, -1820, -3460)
    if graph.material.get_name() == "M_McFluidWater":
        falls = graph.custom("Water-only falling faces", "return Active * (Mask < .5 ? 1 : 0);",
                             1,-1680,-3440,Active=falls,Mask=(tint,"A"))
    motion = pixel("Dual-phase horizontal stream flow and gravity-aligned falling water",
                   "return McWaterP1Motion(Parameters, Flow, Strength, Drop, Mode, Clock, P1, Field, GridOrigin, FlowMode, Falls);",
                   3, -400, -1550, Field=flow_map, GridOrigin=water_info, FlowMode=flow_mode, Falls=falls, Flow=flow, Strength=strength, Drop=drop, Mode=face_mode, Clock=clock, P1=p1)
    debug_color = pixel("Per-face water diagnostic views",
                        "return Debug > 7.5 ? McWaterP3Debug(Parameters, Debug, Ripple) : McWaterP1Debug(Parameters, Debug, Flow, Strength, Drop, Mode, Site, Rain, Clock);",
                        3, -400, -1870, Debug=debug, Flow=flow, Strength=strength, Drop=drop, Mode=face_mode,
                        Site=site, Rain=exposure, Clock=clock, Ripple=local_ripple)
    # The unprofiled permutation has constant inputs. It does not read UV1 for optics.
    if graph.material.get_name() == "M_McFluidWater":
        profile_mask = (tint, "A")
        fluid_settings = graph.node("TextureCoordinate", -1050, -3450, coordinate_index=1)
    else:
        profile_mask = fluid_settings = graph.scalar(0.0, -1050, -3450)
    surface = pixel(
        "FFT and local ripple normal with slope variance", """
        [branch] if (ProfileMask > 0.5 && Settings.x > 0.5)
            return float4(normalize(float3(Ripple.xy, 1)), 0.08);
        return McWaterSurface(Parameters, Position, Derivatives, Moments, Ready, Wind, Exposed,
                              PackNormals, PackNormalsSampler, UV, Dimensions.xyz, Rect, Mode, PackWeight, Waves, Motion, ExitFace, Ripple.xy, Smoothing);
        """, 4, -150, -1260, fallback="float4(0, 0, 1, 0.018)",
        Position=relative_pos, Derivatives=derivatives, Moments=moments, Ready=ready, Wind=wind, Exposed=exposure,
        PackNormals=pack_normals, UV=uv, Dimensions=size, Rect=rect, Mode=mode,
        PackWeight=pack_weight, Waves=waves, Motion=motion, ExitFace=exit_face,
        Ripple=local_ripple, Smoothing=smoothing, ProfileMask=profile_mask, Settings=fluid_settings
    )
    graph.output(graph.mask(surface, "rgb", 120, -1240), "NORMAL")
    rough = graph.mask(surface, "a", 120, -1130)
    impacts = graph.scalar_param("WaterFluidImpacts", 0, -1560, -2960)
    age_map = graph.texture("/Engine/EngineResources/Black", "WaterFoamAge", -1560, -2760, linear=True)
    age_active = graph.scalar_param("WaterTrackAge", 0.0, -1560, -2860)
    crest_data = pixel("FFT crests, persistent whitecaps and local wake foam", """
                       const float Near = P1 > 0.5 ? McWaterPixelNearWeight(Parameters) : 1.0;
                       [branch] if (Near <= 0.0 || (ProfileMask > 0.5 && Settings.x > 0.5)) return Ripple.zw;
                       float2 Crest = Near * McWaterCrestData(Parameters, Position, Displacement, Ready, Waves);
                       float Mask=Ripple.z;
                       [branch] if (Impacts>.5 && FlowMode>.5 && AgeActive>.5 && Mask>.001 && Layers>.5)
                       {
                           float3 Local=McWaterRelativeMC(Parameters,WaterOrigin);
                           float2 V,G;
                           float Blend;
                           McWaterFlowAt(FlowField,Local,V,G,Blend);
                           float Mass=McRippleReadLayer(Local,AgeMap,float4(Domain,CellSize),Topology,Layers).x;
                           float2 Pos=Local.xy+fmod(WaterOrigin.xy,256.0);
                           Mask=McFluidImpactFoam(Pos,Mask,Mass*Near/max(.001,Mask),Clock,V);
                       }
                       return float2(max(Crest.x, Mask), Crest.y + Ripple.w);
                       """, 2, -450, -920, Position=relative_pos, Displacement=displacement, Ready=ready,
                       Waves=waves, Ripple=local_ripple, P1=p1, ProfileMask=profile_mask, Settings=fluid_settings,
                       Impacts=impacts, FlowMode=flow_mode, AgeActive=age_active, Layers=ripple_layers,
                       WaterOrigin=water_info, FlowField=flow_map, AgeMap=age_map, Domain=ripple_info,
                       CellSize=(ripple_info,"A"), Topology=ripple_topology, Clock=clock)

    sun_power = graph.scalar_param("SunCaustics", 0.0, -620, -350)
    sun_dir = graph.vector_param("WaterSunDirection", unreal.LinearColor(0, 0, 1, 0), -620, -250)
    crest = pixel("Forward scattering at wave crests",
                  "return McWaterCrest(Parameters, FoamAndHeight.y, SunDir.xyz, SunPower);", 1, -90, -240,
                  FoamAndHeight=crest_data, SunDir=sun_dir, SunPower=sun_power)
    phase_g = graph.custom("Scattering phase at crests",
                           "float3 A, S; float G; McWaterOpticalPreset(Tint.rgb, A, S, G); return lerp(lerp(0.40, 0.72, Crest), G, P2);",
                           1, 155, 35, Crest=crest, Tint=tint, P2=p2, include_paths=(WATER_INCLUDE,))
    volume = graph.node("SingleLayerWaterMaterialOutput", 460, -560)
    scattering, absorption, phase, color_scale = library.get_material_expression_input_names(volume)
    link(phase_g, volume, phase)
    # Depth below water only compiles after the shading model and its required output are active.
    graph.material.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)

    scene_depth = graph.node("SceneDepthWithoutWater", -620, -620)
    pixel_depth = graph.node("PixelDepth", -620, -510)
    vertical_depth = pixel("Vertical bed depth in centimetres",
                           "return McWaterVerticalDepth(Parameters, SceneD);", 1, -270, -620, SceneD=scene_depth)
    foam_enabled = graph.scalar_param("WaterFoamEnabled", 0.0, -620, -785)
    foam = pixel("Shore foam and persistent whitecaps",
                 """
                 [branch] if (Enabled < 0.5 || Debug > 0.5) return 0.0;
                 if (P1 < 0.5) return McWaterFoam(Parameters, Lace, Micro, Depth, FoamAndHeight) * Ready;
                 float2 Impact = Drop;
                 if (Mode.x < 0.5 && Drop.y > 0.0 && Domain.z > 0.0 && Site.x >= 0.0)
                 {
                     float2 Local = McWaterRelativeMC(Parameters, WaterOrigin).xy - Domain.xy;
                     Impact.y *= 1.0 - McRippleFade(Local, Domain.z);
                 }
                 float3 Transport=0;
                 float Age=-1;
                 [branch] if (Mode.x<0.5 && FlowMode>0.5)
                 {
                     float3 Local=McWaterRelativeMC(Parameters,WaterOrigin);
                     float2 V,Gradient;
                     float Blend;
                     if (McWaterFlowAt(FlowField,Local,V,Gradient,Blend)) Transport=float3(V,Blend);
                     [branch] if (AgeActive>0.5 && Layers>0.5 && Ripple.z>.001)
                     {
                         float4 Info=float4(Domain,CellSize);
                         float Mass=McRippleReadLayer(Local,AgeMap,Info,Topology,Layers).x;
                         float Near=P1>.5 ? McWaterPixelNearWeight(Parameters) : 1.0;
                         Age=Mass*Near/max(.001,Ripple.z);
                     }
                 }
                 return McWaterP1Foam(Parameters, Lace, Micro, Flow, Strength, Impact, Mode,
                                       float4(WE, NS), Waves, FoamAndHeight, Clock, Transport, Age, Falls);
                 """, 1, -90, -810,
                 Lace=graph.texture("/Game/Bridge/T_WaterFoamLace", "FoamLace", -1100, 90, linear=True),
                 Micro=graph.texture("/Game/Bridge/T_WaterFoamMicro", "FoamMicro", -1100, 220, linear=True),
                 Depth=vertical_depth, FoamAndHeight=crest_data, Ready=ready, P1=p1, Debug=debug, Enabled=foam_enabled,
                 Flow=flow, Strength=strength, Drop=drop, Mode=face_mode, WE=west_east, NS=north_south,
                 Waves=waves, Clock=clock, Domain=ripple_info, Site=site, WaterOrigin=water_info,
                 AgeMap=age_map, AgeActive=age_active, CellSize=(ripple_info,"A"), Topology=ripple_topology,
                 Layers=ripple_layers, FlowField=flow_map, FlowMode=flow_mode, Ripple=local_ripple, Falls=falls)
    roughness = graph.custom("Filtered FFT slope variance and foam",
                             """
        float Base = Rough;
        if (Mask > 0.5) Base = max(Base, (((uint)round(Settings.x * 65535) >> 9) & 7) * 0.08);
        return lerp(Base, lerp(0.55, 0.75, Foam), Foam);
        """, 1, 155, -980, Rough=rough, Foam=foam, Mask=profile_mask, Settings=fluid_settings)
    graph.output(roughness, "ROUGHNESS")
    graph.material.set_editor_property("max_world_position_offset_displacement", 8.0)
    wpo = graph.custom("Vertical waves with strict geometric and shore clearance", """
        #if VERTEXSHADER
        return McWaterLayeredGeometryOffset(Parameters, Grid, Field, float4(GridInfo, GridValid), Displacement, Ripple, Domain,
            LoadedSections, HandoffInfo, Mask, Wind, Enabled, Ready, Topology, Layers);
        #else
        return 0.0;
        #endif
        """, 3, 125, -2380, include_paths=(WATER_P3_INCLUDE,), Grid=water_grid, Field=water_field,
        GridInfo=water_info, GridValid=(water_info, "A"), Displacement=displacement, Ripple=ripple, Domain=(ripple_info, "RGBA"),
        Topology=ripple_topology, Layers=ripple_layers,
        LoadedSections=loaded_sections, HandoffInfo=(handoff_info, "RGBA"),
        Mask=(tint, "A"), Wind=wind, Enabled=wpo_enabled, Ready=ready)
    graph.output(wpo, "WORLD_POSITION_OFFSET")
    return_light = graph.vector_param("WaterReturnLight", unreal.LinearColor(0, 0, 0, 0), -750, -2220)
    base_color = graph.custom("Foam reflectance or attenuated reflection and in-scattering under water", """
        ReturnScatter = 0.0;
        #if PIXELSHADER
        [branch] if (ExitFace > 0.5)
        {
            if (P2 < 0.5) return McWaterReflectionF0(Parameters, Roughness, Optics.www);
            return McWaterReturn(Parameters, Roughness, Optics.w, Tint.rgb, Flat, OpticalScale.rg,
                ProfileMask, Settings.x, Grid, Origin, Valid, ReturnLight, ReturnScatter);
        }
        #endif
        return Foam * float3(0.36, 0.41, 0.43);
        """, 3, 155, -880, include_paths=(WATER_P3_INCLUDE, WATER_INTERFACE_INCLUDE),
        extra_outputs=(("ReturnScatter", 3),), Foam=foam, ExitFace=exit_face, Optics=exit_optics,
        Roughness=roughness, Tint=tint, P2=p2, Flat=flat, OpticalScale=optical_scale, ProfileMask=profile_mask,
        Settings=fluid_settings, Grid=water_grid, Origin=water_info, Valid=(water_info, "A"),
        ReturnLight=(return_light, "RGBA"))
    graph.output(base_color, "BASE_COLOR")
    graph.output(exit_face, "METALLIC")
    opacity = graph.custom("Foam coverage or replacement of the air-to-water volume path",
                           "return ExitFace > 0.5 ? 1.0 : lerp(0.012, 0.84, Foam);",
                           1, 155, -770, Foam=foam, ExitFace=exit_face)
    graph.output(opacity, "OPACITY")
    reflection_transmission = pixel("Air-path transmission of grazing reflections",
                                    "return McWaterReflectionTransmission(Parameters, Mode.x, Haze);",
                                    1, -100, -690, fallback="1.0", Mode=face_mode,
                                    Haze=graph.scalar_param("WaterReflectionHaze", 0.0, -620, -690))
    specular = graph.custom("Foam and air-path attenuation", """
        float Weight = Mask > 0.5 ? (((uint)round(Settings.x * 65535) >> 12) & 7) / 7.0 : 1.0;
        return lerp(0.255 * Weight, 0.055, Foam) * Transmission;
        """, 1, 155, -660, Foam=foam, Transmission=reflection_transmission, Mask=profile_mask, Settings=fluid_settings)
    graph.output(specular, "SPECULAR")

    graph.material.set_editor_property("refraction_method", unreal.RefractionMode.RM_PIXEL_NORMAL_OFFSET)
    refraction = pixel("Pixel-normal refraction at a shore or across an open stream",
                       "return McWaterRefraction(Parameters, Depth, SceneD, PixelD, P1, Mode, Drop.x, Smoothing);",
                       1, 155, -420, fallback="1.0", Depth=vertical_depth, SceneD=scene_depth,
                       PixelD=pixel_depth, P1=p1, Mode=face_mode, Drop=drop, Smoothing=smoothing)
    graph.output(refraction, "REFRACTION")

    density = pixel("Optical path through connected water before the ray exits into air",
                    "return McWaterP1Density(Parameters, Grid, Field, Origin, Valid, SceneD, PixelD, Refraction, Mode, Drop.x, Site, Coverage, P1, EyeInWater);",
                    1, -260, -40, fallback="1.0", Grid=water_grid, Field=water_field, Origin=water_info, Valid=(water_info, "A"),
                    SceneD=scene_depth, PixelD=pixel_depth, Refraction=refraction, Mode=face_mode, Drop=drop,
                    Site=site, Coverage=coverage, P1=p1, EyeInWater=eye_in_water)
    coefficients = """
        float3 Abs, Scat;
        [branch] if (ProfileMask > 0.5)
        {
            // RGB holds transmission through one metre. All four vertices of a face agree.
            uint Pack = (uint)round(Settings.x * 65535);
            float3 Scatter = float3(Pack & 7, (Pack >> 3) & 7, (Pack >> 6) & 7) / 7.0;
            Abs = -log(max(Tint.rgb, 1.0 / 255.0)) * 0.01;
            Scat = Scatter * Scatter * 0.002;
            McWaterApplyOpticalScale(OpticalScale.rg, Abs, Scat);
        }
        else McWaterVolumeCoefficients(Tint.rgb, P2, Storm, Site, Coverage, Ice, OpticalScale.rg, Abs, Scat);
    """
    coefficients += mc_fluid_habitat.COEFFICIENTS
    scatter = graph.custom("Biome and wave-crest scattering", coefficients +
                           "return (Scat + Crest * float3(0.0000017, 0.000011, 0.000008) + Air * float3(0.00025, 0.00028, 0.00030)) * Density;",
                           3, 155, -240, include_paths=(WATER_INCLUDE,), Tint=tint, Crest=crest, Density=density,
                           ProfileMask=profile_mask, Settings=fluid_settings,
                           P2=p2, Ice=ice, Habitat=habitat, OpticalScale=optical_scale, Storm=turbidity, Site=site, Coverage=coverage,
                           Air=pixel("Air entrainment", "return P1 * McWaterP1Air(Parameters, Strength, Drop, Mode, Clock, Falls);",
                                     1, -220, -120, P1=p1, Strength=strength, Drop=drop, Mode=face_mode, Clock=clock, Falls=falls))
    absorb = graph.custom("Biome absorption per centimetre", coefficients + "return Abs * Density;",
                           3, 155, -110, include_paths=(WATER_INCLUDE,), Tint=tint, Density=density,
                           ProfileMask=profile_mask, Settings=fluid_settings,
                           P2=p2, Ice=ice, Habitat=habitat, OpticalScale=optical_scale, Storm=turbidity, Site=site, Coverage=coverage)
    link(scatter, volume, scattering)
    link(absorb, volume, absorption)
    scene_caustics = graph.scalar_param("UseSceneCaustics", 0.0, -610, 188)
    focus = pixel("Refracted lake-bed caustics with dispersion and VSM transmission",
                  "return UseSceneCaustics > 0.5 ? 1.0 : McWaterCausticColor(Parameters, Caustics, SceneD, PixelD, Refraction, SunDir.xyz, SunPower, Ready, Waves.y);",
                  3, 140, 190, fallback="1.0", Caustics=caustics, SceneD=scene_depth, PixelD=pixel_depth,
                  Refraction=refraction, SunDir=sun_dir, SunPower=sun_power, Ready=ready, Waves=waves, UseSceneCaustics=scene_caustics)
    link(focus, volume, color_scale)
    exit_transmission = pixel("Screen-depth intersection for the refracted ray in air",
                              """
                              [branch] if (EyeInWater < 0.5 && Mode.x < 0.5 && P2 > 0.5 && Debug < 0.5 && Profile < 0.5)
                                  return McWaterSurfaceScatter(Parameters, SceneD, PixelD, Absorb, Scatter, Site,
                                      Coverage, Foam, Light.rgb);
                              return McWaterExitTransmission(Parameters, ExitFace, Optics, Site, Horizon,
                                   HorizonOrigin, HorizonValid) + ReturnScatter;
                              """, 3, 125, -1980, ExitFace=exit_face, Optics=exit_optics, Site=site,
                              ReturnScatter=(base_color, "ReturnScatter"), EyeInWater=eye_in_water, Mode=face_mode,
                              P2=p2, Debug=debug, Profile=profile_mask, SceneD=scene_depth, PixelD=pixel_depth,
                              Absorb=absorb, Scatter=scatter, Coverage=coverage, Foam=foam, Light=return_light,
                              Horizon=precip_grid, HorizonOrigin=grid_origin, HorizonValid=grid_valid)
    strike = graph.vector_param("WaterStrike", unreal.LinearColor(0, 0, 0, 0), -620, 270)
    water_moon = graph.vector_param("WaterNightMoon", unreal.LinearColor(0, 0, 0, 0), -1320, 600)
    sky_reflection = pixel("Atmosphere, moon, directional night sky and lightning reflection", """
                      return McWaterP3Reflection(Parameters, float4(Strike, Power), SkyFlash.xy, Site, Coverage, Mode.x,
                          Roughness, Foam, Transmission, Enabled, SkyFallback, NightEnabled, Projection, ProjectionSampler,
                          NightMoon, MoonGain, MoonDiameter, LunarAlbedo, LunarAlbedoSampler, LunarRelief, LunarReliefSampler);
                      """, 3, 140, 370, Site=site, Coverage=coverage, Mode=face_mode, Roughness=roughness, Foam=foam,
                      Transmission=reflection_transmission, Enabled=p3,
                      Strike=strike, Power=(strike, "A"),
                      SkyFlash=graph.vector_param("WaterSkyFlash", unreal.LinearColor(0, 0, 0, 0), -620, 380),
                      SkyFallback=graph.scalar_param("WaterSkyFallback", 0.0, -620, 465),
                      NightEnabled=graph.scalar_param("WaterNightReflectionEnabled", 0.0, -620, 625),
                      MoonGain=graph.scalar_param("WaterNightMoonGlintScale", 0.0, -620, 780),
                      NightMoon=(water_moon, "RGBA"),
                      Projection=graph.texture("/Engine/EngineResources/Black", "WaterNightProjection", -1320, 415, linear=True),
                      **lunar_surface_inputs(graph, -1320, 750))
    return foam, debug_color, exit_transmission, sky_reflection


def build_sun_caustics(*, glass=False):
    name = "M_McGlassLightFunction" if glass else "M_McSunCausticsLF"
    graph = MaterialGraph(name, unreal.MaterialShadingModel.MSM_UNLIT, unreal.BlendMode.BLEND_OPAQUE,
                          recreate=not glass)
    graph.material.set_editor_property("material_domain", unreal.MaterialDomain.MD_LIGHT_FUNCTION)
    # This world-space projection uses renderer-supplied shadow textures and can't be baked to an atlas tile.
    fallback = "/Engine/EngineResources/DefaultTexture"
    grid = graph.texture(fallback, "P2WaterGrid", -760, -280, linear=True)
    air = graph.texture(fallback, "P2AirShadow", -760, -140, linear=True)
    wet = graph.texture(fallback, "P2WaterShadow", -760, 0, linear=True)
    pattern = graph.texture(WATER_FALLBACK, "CausticsTex", -760, 140, linear=True)
    zero = unreal.LinearColor(0, 0, 0, 0)
    origin = graph.vector_param("P2GridOriginCm", zero, -760, 260)
    center = graph.vector_param("P2ShadowCenterM", zero, -760, 360)
    sun = graph.vector_param("P2SunAir", unreal.LinearColor(0, 0, 1, 0), -760, 460)
    refracted = graph.vector_param("P2SunWater", unreal.LinearColor(0, 0, 1, 0), -760, 560)
    phase = graph.vector_param("P2PatternPhaseM", zero, -760, 660)
    radius = graph.scalar_param("P2ShadowRadiusM", 56.0, -760, 760)
    strength = graph.scalar_param("P2CausticStrength", 0.0, -760, 860)
    position = graph.node("WorldPosition", -760, 970,
                          world_position_shader_offset=unreal.WorldPositionIncludedOffsets.WPT_CAMERA_RELATIVE_NO_OFFSETS)
    output = graph.custom("World-space solar redistribution after water entry", """
        if (Strength <= 0.0) return 1.0;
        float3 ToCamera = CameraRelative.xyz - ResolvedView.TranslatedWorldCameraOrigin;
        if (dot(ToCamera, ToCamera) > 8200.0 * 8200.0) return 1.0;
        FDFVector3 World = WSToDF(GetWorldPosition_NoMaterialOffsets(Parameters));
        float3 P = ((World.High - GridOrigin.xyz) + World.Low) * 0.01;
        return McWaterCausticFactor(Grid, AirShadow, WetShadow, Pattern, PatternSampler,
            P, Center.xyz, SunAir.xyz, SunWater.xyz, Radius, Strength, Phase.xy);
    """, 1, -80, 60, include_paths=("/MinecraftUEViewer/Private/McWaterSun.ush",),
        Grid=grid, AirShadow=air, WetShadow=wet, Pattern=pattern, GridOrigin=origin, Center=center, SunAir=sun,
        SunWater=refracted, Radius=radius, Strength=strength, Phase=phase, CameraRelative=position)
    if glass:
        # The legacy light function writes one attenuation channel, so the viewer supplies one emitter per RGB channel.
        ray = graph.vector_param("GlassRay", zero, -600, 1240)
        output = graph.custom("Transmission through world-space glass between the receiver and this emitter", """
            const FDFVector3 World = WSToDF(GetWorldPosition_NoMaterialOffsets(Parameters));
            const FDFVector3 Anchor = MakeDFVector3(GlassHigh, GlassLow);
            const float3 Origin = DFSubtractDemote(World, Anchor) * 0.01;
            const float SkyVisibility = Directional > 0.5 ? McDirectionalTerrainVisibility(Parameters) : 1.0;
            return SkyVisibility * WaterFactor *
                McGlassTransmission(Volumes, uint(Count), Origin, float4(Ray, Directional), Channel);
        """, 1, 390, 600,
            include_paths=("/MinecraftUEViewer/Private/McGlassLightFunction.ush", TERRAIN_SKY_LIGHT_INCLUDE),
            Volumes=graph.texture(fallback, "GlassVolumes", -600, 1040, linear=True),
            Count=graph.scalar_param("GlassNodeCount", 0.0, -600, 1140), Ray=ray, Directional=(ray, "A"),
            GlassHigh=graph.vector_param("GlassAnchorHigh", zero, -600, 1340),
            GlassLow=graph.vector_param("GlassAnchorLow", zero, -600, 1440),
            Channel=graph.vector_param("GlassChannel", unreal.LinearColor(1.0, 0.0, 0.0, 0.0), -600, 1540),
            WaterFactor=output)
    else:
        output = graph.custom("Minecraft sky shadow and local water caustics", """
            const float SkyVisibility = McDirectionalTerrainVisibility(Parameters);
            if (Strength <= 0.0) return SkyVisibility;
            const float Distance = length(CameraRelative.xyz - ResolvedView.TranslatedWorldCameraOrigin);
            const float CausticFade = saturate((8200.0 - Distance) / 1640.0);
            return SkyVisibility * lerp(1.0, WaterFactor, CausticFade);
        """, 1, 390, 600, include_paths=(TERRAIN_SKY_LIGHT_INCLUDE,),
            Strength=strength, CameraRelative=position, WaterFactor=output)
    graph.output(output, "EMISSIVE_COLOR")
    graph.save()


def build_water_particle(name, bubble):
    graph = MaterialGraph(name, unreal.MaterialShadingModel.MSM_UNLIT, unreal.BlendMode.BLEND_ADDITIVE, recreate=False)
    graph.material.set_editor_property("used_with_niagara_sprites", True)
    graph.material.set_editor_property("translucency_pass", unreal.MaterialTranslucencyPass.MTP_AFTER_DOF)
    uv = graph.node("TextureCoordinate", -580, 0)
    particle = graph.node("ParticleColor", -580, 160)
    bounds = graph.node("DepthFade", -580, 310, fade_distance_default=6.0)
    rgb = graph.custom("Attenuate the particle by the water distance to its world position", """
        float3 A, S;
        float G;
        McWaterOpticalPreset(float3(0.05, 0.183, 0.955), A, S, G);
        McWaterApplyOpticalScale(OpticalScale.rg, A, S);
        float Len = length(GetTranslatedWorldPosition(Parameters) - ResolvedView.TranslatedWorldCameraOrigin) * 0.01;
        return Color.rgb * McWaterTransmittance(A + S, Len) * Gain;
    """, 3, 50, 0, include_paths=("/MinecraftUEViewer/Private/McWaterOptics.ush",),
        Color=particle, Gain=graph.scalar(18.0 if bubble else 11.0, -560, -120),
        OpticalScale=water_optical_scale(graph, -560, -230))
    shape = ("""
        float d = length(UV * 2.0 - 1.0);
        float Ring = exp(-pow((d - 0.69) * 10.0, 2.0));
        return Alpha * Fade * (Ring * (0.3 + 0.7 * UV.y) + 0.065 * exp(-d * d * 6.0));
    """ if bubble else """
        float r2 = dot(UV * 2.0 - 1.0, UV * 2.0 - 1.0);
        return Alpha * Fade * exp(-r2 * 5.5) * (1.0 - smoothstep(0.75, 1.0, r2));
    """)
    opacity = graph.custom("Depth-faded bubble ring or plankton particle", shape, 1, 50, 260,
                          UV=uv, Alpha=(particle, "A"), Fade=bounds)
    graph.output(rgb, "EMISSIVE_COLOR")
    graph.output(opacity, "OPACITY")
    graph.save()


def build_surface_water_particles():
    mist = MaterialGraph("M_McWaterfallVolume", unreal.MaterialShadingModel.MSM_DEFAULT_LIT, unreal.BlendMode.BLEND_ADDITIVE)
    mist.material.set_editor_property("material_domain", unreal.MaterialDomain.MD_VOLUME)
    mist.material.set_editor_property("used_with_niagara_sprites", True)
    density = mist.custom("Soft ascending water mist density", """
        #if PIXELSHADER && USE_PARTICLE_POSITION
        float3 Q = (GetTranslatedWorldPosition(Parameters) - Parameters.Particle.TranslatedWorldPositionAndSize.xyz) / max(1.0, Radius);
        Q.z *= 1.20;
        float R2 = dot(Q, Q);
        float Fine = 0.75 + 0.25 * sin(dot(Q, float3(6.0, -3.5, 5.0)) + 2.3 * sin(4.0 * Q.z));
        float Envelope = smoothstep(0.0, 0.12, Age) * (1.0 - smoothstep(0.56, 1.0, Age));
        return exp(-3.2 * R2) * (1.0 - smoothstep(0.52, 0.95, R2)) * Fine * Envelope * 2.6;
        #else
        return 0.0;
        #endif
    """, 1, -90, 20, Radius=mist.node("ParticleRadius", -430, 50),
        Age=mist.node("ParticleRelativeTime", -430, 150))
    albedo = mist.custom("Water-droplet primary rainbow angular scattering", """
        #if PIXELSHADER
        float3 ViewToMist = normalize(GetTranslatedWorldPosition(Parameters) - ResolvedView.TranslatedWorldCameraOrigin);
        float CosTheta = dot(ViewToMist, -Sun);
        float3 Lines = (CosTheta - float3(0.739, 0.752, 0.764)) / 0.009;
        float3 Rainbow = exp(-Lines * Lines) * smoothstep(0.01, 0.14, Sun.z);
        return float3(0.69, 0.75, 0.78) + Rainbow * float3(0.20, 0.16, 0.17);
        #else
        return float3(0.69, 0.75, 0.78);
        #endif
    """, 3, -90, -175, Sun=mist.node("SkyAtmosphereLightDirection", -430, -175))
    mist.output(density, "SUBSURFACE_COLOR")
    mist.output(albedo, "BASE_COLOR")
    mist.save()

    spray = MaterialGraph("M_McWaterSpray", unreal.MaterialShadingModel.MSM_DEFAULT_LIT, unreal.BlendMode.BLEND_TRANSLUCENT)
    spray.material.set_editor_property("used_with_niagara_sprites", True)
    spray.material.set_editor_property("translucency_lighting_mode", unreal.TranslucencyLightingMode.TLM_VOLUMETRIC_DIRECTIONAL)
    spray.material.set_editor_property("translucency_pass", unreal.MaterialTranslucencyPass.MTP_AFTER_DOF)
    uv = spray.node("TextureCoordinate", -550, 0)
    age = spray.node("ParticleRelativeTime", -550, 140)
    color = spray.node("ParticleColor", -550, 260)
    depth = spray.node("DepthFade", -550, 425, fade_distance_default=4.0)
    shape = spray.custom("Soft, short-lived droplet and thin specular rim", """
        float2 Q = UV * 2.0 - 1.0;
        float R = length(Q * float2(1.0, 0.86));
        float Body = 1.0 - smoothstep(0.42, 0.94, R);
        float Rim = exp(-pow((R - 0.67) * 9.0, 2.0)) * saturate(0.67 + Q.y * 0.55);
        return (0.55 * Body + 0.45 * Rim) * (1.0 - smoothstep(0.46, 1.0, Age)) * Alpha * Depth;
    """, 1, -100, 90, UV=uv, Age=age, Depth=depth, Alpha=(color, "A"))
    spray.output(spray.mask(color, "rgb", -165, -190), "BASE_COLOR")
    spray.output(shape, "OPACITY")
    spray.output(spray.scalar(0.13, -170, 240), "ROUGHNESS")
    spray.output(spray.custom("Forward-scattered light inside droplets", "return Color.rgb * 1.8;",
                              3, -100, 400, Color=color), "EMISSIVE_COLOR")
    spray.save()

    veil = MaterialGraph("M_McWaterfallVeil", unreal.MaterialShadingModel.MSM_DEFAULT_LIT, unreal.BlendMode.BLEND_TRANSLUCENT)
    veil.material.set_editor_property("used_with_niagara_sprites", True)
    veil.material.set_editor_property("translucency_lighting_mode", unreal.TranslucencyLightingMode.TLM_VOLUMETRIC_DIRECTIONAL)
    uv = veil.node("TextureCoordinate", -570, 0)
    age = veil.node("ParticleRelativeTime", -570, 145)
    depth = veil.node("DepthFade", -570, 290, fade_distance_default=55.0)
    mist_opacity = veil.custom("Soft droplets in the rising mist", """
        float2 P = (UV * 2.0 - 1.0) * float2(0.91, 1.20);
        float R2 = dot(P, P);
        float Erosion = 0.75 + 0.25 * sin(dot(P, float2(8.1, 5.2)) + 1.4 * sin(6.4 * P.y + Age * 3.0));
        float Life = smoothstep(0.0, 0.20, Age) * (1.0 - smoothstep(0.50, 1.0, Age));
        return 0.42 * exp(-3.0 * R2) * (1.0 - smoothstep(0.54, 1.0, R2)) * Depth * Life * Erosion;
    """, 1, -100, 90, UV=uv, Age=age, Depth=depth)
    mist_light = veil.custom("Diffuse skylight and rainbow scattering in the fine spray", """
        #if PIXELSHADER
        float3 Ray = normalize(GetTranslatedWorldPosition(Parameters) - ResolvedView.TranslatedWorldCameraOrigin);
        float CosTheta = dot(Ray, -Sun);
        float3 Lines = (CosTheta - float3(0.739, 0.752, 0.764)) / 0.010;
        float Day = smoothstep(0.0, 0.23, Sun.z);
        return Day * (float3(11.0, 15.0, 18.0) + exp(-Lines * Lines) * float3(3.4, 2.7, 3.0));
        #else
        return 0.0;
        #endif
    """, 3, -100, 280, Sun=veil.node("SkyAtmosphereLightDirection", -570, 420))
    veil.output(veil.vector_param("MistAlbedo", unreal.LinearColor(0.62, 0.74, 0.78, 1), -400, -150), "BASE_COLOR")
    veil.output(mist_opacity, "OPACITY")
    veil.output(mist_light, "EMISSIVE_COLOR")
    veil.save()


def write_foam_texture(path, cells, seed, pore_width):
    """Generate a periodic field of bubble films with jittered cell centres."""
    size = 128
    rng = random.Random(seed)
    points = [(rng.uniform(0.17, 0.83), rng.uniform(0.17, 0.83)) for _ in range(cells * cells)]
    pixels = bytearray()
    for y in range(size):
        for x in range(size):
            u, v = (x + 0.5) * cells / size, (y + 0.5) * cells / size
            i, j = math.floor(u), math.floor(v)
            distances = []
            for cy in range(j - 1, j + 2):
                for cx in range(i - 1, i + 2):
                    ox, oy = points[(cy % cells) * cells + cx % cells]
                    distances.append((cx + ox - u) ** 2 + (cy + oy - v) ** 2)
            a, b = sorted(distances)[:2]
            edge = (math.sqrt(b) - math.sqrt(a)) / pore_width
            film = math.exp(-edge * edge)
            amplitude = 0.8 + 0.2 * math.sin(2.0 * math.pi * (x + 2 * y) / size)
            value = round(255 * film * amplitude)
            pixels.extend((value, value, value, 255))
    header = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, size, size, 32, 0x28)
    path.write_bytes(header + pixels)


def build_water_textures():
    if not assets.does_asset_exist(WATER_FALLBACK):
        factory = unreal.Texture2DArrayFactory()
        fallback = tools.create_asset("T_WaterArrayFallback", "/Game/Bridge", unreal.Texture2DArray, factory)
        if not fallback:
            raise RuntimeError("Could not create the FFT texture array fallback")
        fallback.set_editor_property("source_textures", [unreal.load_asset("/Engine/EngineResources/Black")])
        fallback.set_editor_property("srgb", False)
        if not assets.save_loaded_asset(fallback, False):
            raise RuntimeError("Could not save the FFT texture array fallback")

    with tempfile.TemporaryDirectory(prefix="mcue-water-") as scratch:
        for name, cells, seed, pore_width in (("T_WaterFoamLace", 12, 42, 0.18), ("T_WaterFoamMicro", 26, 918, 0.27)):
            source = Path(scratch) / (name + ".tga")
            write_foam_texture(source, cells, seed, pore_width)
            task = unreal.AssetImportTask()
            task.set_editor_properties(dict(filename=str(source), destination_path="/Game/Bridge",
                                            destination_name=name, automated=True, replace_existing=True))
            tools.import_asset_tasks([task])
            texture = assets.load_asset("/Game/Bridge/" + name)
            if not texture:
                raise RuntimeError(f"Could not import {name}")
            texture.set_editor_property("srgb", False)
            texture.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_GRAYSCALE)
            texture.set_editor_property("mip_gen_settings", unreal.TextureMipGenSettings.TMGS_SIMPLE_AVERAGE)
            if not assets.save_loaded_asset(texture, False):
                raise RuntimeError(f"Could not save {name}")




NIGHT_GALAXY_PATH = "/Game/Bridge/NightSky/T_McNightGalaxy"
SPACE_CLOUD_FADE_OUTPUTS = {
    unreal.MaterialProperty.MP_SUBSURFACE_COLOR: "Cloud altitude extinction",
    unreal.MaterialProperty.MP_EMISSIVE_COLOR: "Cloud altitude emission",
}


def build_space_instance(parent, name, *switches):
    folder = parent.get_path_name().split(".", 1)[0].rsplit("/", 1)[0]
    path = f"{folder}/{name}"
    instance = assets.load_asset(path) if assets.does_asset_exist(path) else tools.create_asset(
        name, folder, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew()
    )
    if not instance:
        raise RuntimeError(f"Could not create {path}")
    library.set_material_instance_parent(instance, parent)
    for switch in switches:
        library.set_material_instance_static_switch_parameter_value(instance, switch, True)
        if not library.get_material_instance_static_switch_parameter_value(instance, switch):
            raise RuntimeError(f"Could not enable {switch} on {path}")
    if not assets.save_loaded_asset(instance, False):
        raise RuntimeError(f"Could not save {path}")
    unreal.log(f"MCUE_SPACE_INSTANCE {path}")


def build_space_cloud_materials(volume_only=False, *, material_paths=None, update_instances=True):
    paths = [
        ("/Game/CloudStudy/M_CloudStudy", "/Game/CloudStudy/M_CloudStudy", "MI_McSpaceCloudStudy"),
        ("/Game/Bridge/M_EpicCloudLayers", "/Game/Bridge/MI_EpicCloudLayers", "MI_McSpaceEpicCloudLayers"),
    ]
    if not volume_only:
        paths.append(("/Game/Bridge/M_McStockCloudVolume", "/Game/Bridge/MI_McStockCloudVolume",
                      "MI_McSpaceStockCloudVolume"))
    for base_path, parent_path, name in paths:
        if material_paths is not None and base_path not in material_paths:
            continue
        material = assets.load_asset(base_path)
        parent = assets.load_asset(parent_path)
        if not material or not parent:
            raise RuntimeError(f"Missing volume parent for {name}")
        nodes = library.get_material_expressions(material)
        switch = next((node for node in nodes if isinstance(node, unreal.MaterialExpressionStaticSwitchParameter)
                       and str(node.get_editor_property("parameter_name")) == "UseSpaceCloudFade"), None)
        if switch is None:
            switch = library.create_material_expression(material, unreal.MaterialExpressionStaticSwitchParameter, 1080, 2230)
            switch.set_editor_properties(dict(parameter_name="UseSpaceCloudFade", default_value=False))
            scalar = library.create_material_expression(material, unreal.MaterialExpressionScalarParameter, 810, 2210)
            scalar.set_editor_properties(dict(parameter_name="SpaceCloudFade", default_value=1.0))
            one = library.create_material_expression(material, unreal.MaterialExpressionConstant, 810, 2340)
            one.set_editor_property("r", 1.0)
            link(scalar, switch, "True")
            link(one, switch, "False")
        existing = {str(node.get_editor_property("description")): node for node in nodes
                    if isinstance(node, unreal.MaterialExpressionCustom)}
        for index, (prop, label) in enumerate(SPACE_CLOUD_FADE_OUTPUTS.items()):
            original = library.get_material_property_input_node(material, prop)
            if original is None:
                continue
            faded = existing.get(label)
            output = library.get_material_property_input_node_output_name(material, prop)
            if original == faded:
                original, output = cloud_input(material, faded, "Original")
            if faded is None:
                faded = library.create_material_expression(material, unreal.MaterialExpressionCustom, 1390, 2110 + 150 * index)
            faded.set_editor_properties(dict(description=label, code="return Original * Fade;",
                inputs=custom_inputs("Original", "Fade"), output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3))
            link(original, faded, "Original", output)
            link(switch, faded, "Fade")
            if not library.connect_material_property(faded, "", prop):
                raise RuntimeError(f"Could not connect {label} in {base_path}")
        library.recompile_material(material)
        if not assets.save_loaded_asset(material, False):
            raise RuntimeError(f"Could not save {base_path}")
        if update_instances:
            build_space_instance(parent, name, "UseSpaceCloudFade")


def live_cumulus_extinction(material, nodes):
    for node in nodes:
        if not isinstance(node, unreal.MaterialExpressionCustom):
            continue
        if str(node.get_editor_property("description")) != "Cumulus extinction":
            continue
        if cloud_input(material, node, "Height"):
            return node
    return None


def build_local_cloud():
    """Bounded boxes feed the native fog grid on every renderer backend."""
    path = "/Game/CloudStudy/M_LocalCloud"
    include = "/MinecraftUEViewer/Private/McLocalCloud.ush"
    code = "return McLocalMedium(Lattice, LatticeSampler, Position, LocalBox, LocalExtent, LocalFlow, LocalLight);"
    if assets.does_asset_exist(path):
        nodes = library.get_material_expressions(assets.load_asset(path))
        if any(isinstance(node, unreal.MaterialExpressionCustom) and node.get_editor_property("code") == code
               and list(node.get_editor_property("include_file_paths")) == [include] for node in nodes):
            return
    graph = MaterialGraph("M_LocalCloud", unreal.MaterialShadingModel.MSM_DEFAULT_LIT,
                          unreal.BlendMode.BLEND_ADDITIVE, folder="/Game/CloudStudy", recreate=False)
    graph.material.set_editor_property("material_domain", unreal.MaterialDomain.MD_VOLUME)
    study = assets.load_asset("/Game/CloudStudy/M_CloudStudy")
    source = live_cumulus_extinction(study, list(library.get_material_expressions(study)))
    lattice = cloud_input(study, source, "Lattice")[0]
    texture = graph.node("TextureObjectParameter", -770, 160, parameter_name="LocalLattice",
                         texture=unreal.load_asset("/Game/CloudStudy/T_CloudValueLattice"),
                         sampler_type=lattice.get_editor_property("sampler_type"))
    medium = graph.custom("Local diffuse source and extinction per metre", code, 4, -420, 200, include_paths=(include,),
                           Position=graph.node("WorldPosition", -770, 30), Lattice=texture,
                           LocalBox=(graph.vector_param("LocalBox", unreal.LinearColor(0, 0, 0, 0), -770, 500), "RGBA"),
                           LocalExtent=(graph.vector_param("LocalExtent", unreal.LinearColor(1, 1, 1, 0), -770, 675), "RGBA"),
                           LocalFlow=(graph.vector_param("LocalFlow", unreal.LinearColor(0, 0, 0, 2), -770, 850), "RGBA"),
                           LocalLight=(graph.vector_param("LocalLight", unreal.LinearColor(0, 0, 1, 0), -770, 1025), "RGBA"))
    graph.output(graph.mask(medium, "a", -175, 330), "SUBSURFACE_COLOR")
    graph.output(graph.mask(medium, "rgb", -175, 160), "EMISSIVE_COLOR")
    graph.output(graph.node("Constant3Vector", -220, 0, constant=unreal.LinearColor(.96, .975, .99, 1)), "BASE_COLOR")
    graph.save(check_compile=True)


def bind_cirrus_seed():
    # Upgrade only the three existing sky permutations. Keep the solar, lunar,
    # atmospheric and orbit wiring intact and share the same simulation seed.
    material = assets.load_asset("/Game/CloudStudy/M_CirrusSky")
    if not material:
        raise RuntimeError("M_CirrusSky is missing")
    nodes = list(library.get_material_expressions(material))
    skies = [node for node in nodes if isinstance(node, unreal.MaterialExpressionCustom)
             and "#define MCUE_CIRRUS_SKY 1" in node.get_editor_property("code")]
    if len(skies) != 3:
        raise RuntimeError("Expected ground, space and orbit cirrus expressions")
    changed = False
    scalar = unreal.MaterialExpressionScalarParameter
    vector = unreal.MaterialExpressionVectorParameter
    for name, cls, default, y in (("CirrusSeed", scalar, 0.0, 490), ("CirrusHeightKm", scalar, 9.0, 615),
                                  ("CirrusStorm", vector, unreal.LinearColor(0, 0, 0, 0), 740)):
        param = next((node for node in nodes if isinstance(node, cls)
                      and str(node.get_editor_property("parameter_name")) == name), None)
        if param is None:
            param = library.create_material_expression(material, cls, -2500, y)
            param.set_editor_properties(dict(parameter_name=name, default_value=default))
            changed = True
        for sky in skies:
            inputs = list(sky.get_editor_property("inputs"))
            if not any(str(arg.get_editor_property("input_name")) == name for arg in inputs):
                sky.set_editor_property("inputs", inputs + custom_inputs(name))
                changed = True
            current = cloud_input(material, sky, name)
            if not current or current[0] != param or (cls == vector and current[1] != "RGBA"):
                link(param, sky, name, "RGBA" if cls == vector else "")
                changed = True
    for sky in skies:
        code = sky.get_editor_property("code")
        begin = code.index("float3 viewDir = normalize(-CameraVector);")
        end = code.index("#undef MCUE_CIRRUS_SKY", begin)
        new_code = code[:begin] + SKYDOME_NIGHT_AND_FALLBACK.strip() + "\n\n" + code[end:]
        if new_code != code:
            sky.set_editor_property("code", new_code)
            changed = True
    if changed:
        library.recompile_material(material)
        if not assets.save_loaded_asset(material, False):
            raise RuntimeError("Could not save M_CirrusSky")
    unreal.log("MCUE_REGIONAL_CLOUD /Game/CloudStudy/M_CirrusSky " + ("updated" if changed else "unchanged"))


def bind_regional_cloud_inputs(material, nodes, extinction):
    # Preserve the original Position, Height, Lattice and two offset connections.
    # Keep the preview/legacy path until the game supplies its first regional frame.
    controls = {
        "RegionalWeather": unreal.LinearColor(-1, 0.5, 1, 3),
        "RegionalShape": unreal.LinearColor(0, 0, 0, 2),
        "RegionalFlow": unreal.LinearColor(0, 0, 0, 0),
        "RegionalDetail": unreal.LinearColor(8, 1, 1, 0),
        "RegionalSampling": unreal.LinearColor(0, 0, 0, 0),
        "RegionalGeometry": unreal.LinearColor(0, 0, 1, 1.6),
        "RegionalCyclone": unreal.LinearColor(0, 0, 0, 0),
        "RegionalLight": unreal.LinearColor(0, 0, 1, 0),
    }
    inputs = list(extinction.get_editor_property("inputs"))
    present = {str(arg.get_editor_property("input_name")) for arg in inputs}
    missing = [name for name in (*controls, "StormAtlas") if name not in present]
    if missing:
        extinction.set_editor_property("inputs", inputs + custom_inputs(*missing))
    changed = bool(missing)
    for index, (name, default) in enumerate(controls.items()):
        vector = next((node for node in nodes if isinstance(node, unreal.MaterialExpressionVectorParameter)
                       and str(node.get_editor_property("parameter_name")) == name), None)
        if vector is None:
            vector = library.create_material_expression(material, unreal.MaterialExpressionVectorParameter,
                                                        -900, 1180 + index * 180)
            vector.set_editor_properties(dict(parameter_name=name, default_value=default))
            changed = True
        if cloud_input(material, extinction, name) != (vector, "RGBA"):
            link(vector, extinction, name, "RGBA")
            changed = True
    storm = next((node for node in nodes if isinstance(node, unreal.MaterialExpressionTextureObjectParameter)
                  and str(node.get_editor_property("parameter_name")) == "StormAtlas"), None)
    if storm is None:
        storm = library.create_material_expression(material, unreal.MaterialExpressionTextureObjectParameter, -900, 2480)
        storm.set_editor_properties(dict(parameter_name="StormAtlas",
            texture=unreal.load_asset("/Engine/EngineResources/Gray"),
            sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR))
        changed = True
    existing = cloud_input(material, extinction, "StormAtlas")
    if not existing or existing[0] != storm:
        link(storm, extinction, "StormAtlas")
        changed = True
    return changed


def build_cloud_shadow_variant():
    # UE compiles secondary shadow rays vs Beer shadow maps as a static
    # material option. Keep the full material for manual/cinematic presets.
    path = "/Game/CloudStudy/M_CloudShadowMap"
    material = (assets.load_asset(path) if assets.does_asset_exist(path)
                else assets.duplicate_asset("/Game/CloudStudy/M_CloudStudy", path))
    if not material:
        raise RuntimeError("Could not prepare the regional shadow map material")
    bind_cumulus_occupancy(material, cached=True)


def bind_cumulus_occupancy(material=None, *, cached=False):
    material = material or assets.load_asset("/Game/CloudStudy/M_CloudStudy")
    if not material:
        raise RuntimeError("Missing volume material /Game/CloudStudy/M_CloudStudy")
    nodes = list(library.get_material_expressions(material))
    extinction = live_cumulus_extinction(material, nodes)
    occupancy = next((n for n in nodes if isinstance(n, unreal.MaterialExpressionCustom)
                      and str(n.get_editor_property("description")) == "Cumulus shell bounds"), None)
    advanced = next((n for n in nodes if isinstance(n, unreal.MaterialExpressionVolumetricAdvancedMaterialOutput)), None)
    if not extinction or not occupancy or not advanced:
        raise RuntimeError("M_CloudStudy is missing cumulus extinction, shell bounds, or volumetric output")

    if not all(cloud_input(material, extinction, pin) for pin in
               ("Position", "Height", "Lattice", "WeatherOffset", "ShapeOffset")):
        raise RuntimeError("M_CloudStudy cumulus extinction is missing occupancy inputs")

    # One live expression feeds empty-space rejection and shading, including in space instances.
    # Put the regional branch after the conservative-density reuse guard. The stock
    # weather graph still embeds the unmodified McCloudStudy expression.
    changed = bind_regional_cloud_inputs(material, nodes, extinction)
    if cached:
        for key, value in (("ray_march_volume_shadow", False), ("ground_contribution", False),
                           ("gray_scale_material", True)):
            if advanced.get_editor_property(key) != value:
                advanced.set_editor_property(key, value)
                changed = True
    reuse, start, legacy = CUMULUS_SHADER.read_text(encoding="utf-8").partition("struct FCloudValueNoise")
    if not start or "VolumeSampleConservativeDensity.yz" not in reuse:
        raise RuntimeError("McCloudStudy reuse guard is missing before legacy density")
    # UE 5.8 UpdateMaterialCloudParam evaluates the conservative pin before
    # assigning ShadowSampleDistance. On a tracing material that field can
    # describe the previous step. Compare the current sample with the view
    # ray that CalcMaterialParameters built for this pixel instead. The Beer
    # variant doesn't trace secondary rays, so it needs no classification.
    classify_ray = "" if cached else """
    #if SHADER_RENDERVIEW_PS || SHADER_RENDERVIEW_CS
    float3 primaryRay = normalize(SvPositionToResolvedTranslatedWorld(Parameters.SvPosition));
    float3 angularDelta = primaryRay + Parameters.CameraVector;
    // Compare vector residuals (not dot of unit vectors near 1). The 20
    // microradian tolerance covers floating point normalization noise.
    if (dot(angularDelta, angularDelta) > 4e-10 || IsOrthoProjection(ResolvedView))
        viewKm = 0.0;
    #endif"""
    code = "#define MC_CUMULUS_REUSE 1\n" + reuse + """#undef MC_CUMULUS_REUSE
[branch] if (RegionalWeather.x >= 0.0)
{
    float coneKm = 0;
    #if SHADER_RENDERVIEW_PS || SHADER_RENDERVIEW_CS
    coneKm = max(length(Parameters.WorldPosition_DDX), length(Parameters.WorldPosition_DDY)) * .00001;
    #endif
    float viewKm = McCloudViewDistanceKm(Parameters);
""" + classify_ray + """
    return McRegionalCloud(Lattice, LatticeSampler, Position, Height, viewKm,
                           RegionalWeather, RegionalShape, RegionalFlow, RegionalDetail, RegionalSampling,
                           RegionalGeometry, float4(-Parameters.CameraVector, coneKm), RegionalCyclone,
                           McStormColumn(StormAtlas, StormAtlasSampler, Position, RegionalCyclone, RegionalDetail.x),
                           RegionalLight);
}
""" + start + legacy
    if cached:
        # Forced or natural deep storms have their own camera-independent
        # cache and always use the full material. Compile them out here.
        code = code.replace("coneKm), RegionalCyclone,", "coneKm), float4(0,0,0,0),").replace(
            "McStormColumn(StormAtlas, StormAtlasSampler, Position, RegionalCyclone, RegionalDetail.x)",
            "float4(0,0,0,0)")
    else:
        # A tracing pass already estimates self-shadowing through the volume.
        code = code.replace("RegionalLight);", "float4(0,0,1,0));")
    includes = [VOLUME_CLOUD_INCLUDE, REGIONAL_CLOUD_INCLUDE]
    occupancy_code = CLOUD_OCCUPANCY_SHADER.read_text(encoding="utf-8")
    density_input = cloud_input(material, occupancy, "Cumulus")
    bound_input = cloud_input(material, advanced, "ConservativeDensity")
    if (not changed and extinction.get_editor_property("code") == code
            and list(extinction.get_editor_property("include_file_paths")) == includes
            and occupancy.get_editor_property("code") == occupancy_code
            and occupancy.get_editor_property("output_type") == unreal.CustomMaterialOutputType.CMOT_FLOAT4
            and density_input and density_input[0] == extinction
            and bound_input and bound_input[0] == occupancy):
        unreal.log(f"MCUE_REGIONAL_CLOUD {material.get_path_name()} unchanged")
        return
    extinction.set_editor_properties(dict(code=code, include_file_paths=includes))
    occupancy.set_editor_properties(dict(
        code=occupancy_code,
        inputs=custom_inputs("Cumulus"),
        include_file_paths=[],
        output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT4,
    ))
    link(extinction, occupancy, "Cumulus")
    link(occupancy, advanced, "ConservativeDensity")
    library.recompile_material(material)
    if not assets.save_loaded_asset(material, False):
        raise RuntimeError("Could not save M_CloudStudy occupancy")
    unreal.log(f"MCUE_CLOUD_OCCUPANCY {material.get_path_name()}")
    unreal.log(f"MCUE_REGIONAL_CLOUD {material.get_path_name()} updated")


def build_night_cloud_ambient(volume_only=False, *, material_paths=None):
    paths = ["/Game/Bridge/M_EpicCloudLayers", "/Game/CloudStudy/M_CloudStudy"]
    if not volume_only:
        paths.append("/Game/Bridge/M_McStockCloudVolume")
    for path in paths:
        if material_paths is not None and path not in material_paths:
            continue
        production_volume = path != "/Game/Bridge/M_McStockCloudVolume"
        material = assets.load_asset(path)
        if not material:
            raise RuntimeError(f"Missing volume material {path}")
        nodes = list(library.get_material_expressions(material))
        custom_nodes = {str(n.get_editor_property("description")): n for n in nodes
                        if isinstance(n, unreal.MaterialExpressionCustom)}
        if path == "/Game/CloudStudy/M_CloudStudy":
            bind_cumulus_occupancy(material)
        elif cumulus := custom_nodes.get("Cumulus extinction"):
            cumulus.set_editor_properties(dict(code=CUMULUS_SHADER.read_text(encoding="utf-8"),
                                               include_file_paths=[VOLUME_CLOUD_INCLUDE]))

        def named_parameter(name, default, x, y):
            cls = unreal.MaterialExpressionVectorParameter if isinstance(default, unreal.LinearColor) else unreal.MaterialExpressionScalarParameter
            expr = next((n for n in nodes if isinstance(n, cls) and
                         str(n.get_editor_property("parameter_name")) == name), None)
            if expr is None:
                expr = library.create_material_expression(material, cls, x, y)
                expr.set_editor_properties(dict(parameter_name=name, default_value=default))
                nodes.append(expr)
            return expr

        def source(expr, pin):
            return cloud_input(material, expr, pin)

        def property_input(prop):
            expr = library.get_material_property_input_node(material, prop)
            altitude_fade = custom_nodes.get(SPACE_CLOUD_FADE_OUTPUTS.get(prop))
            if expr and expr == altitude_fade:
                return source(expr, "Original")
            return (expr, library.get_material_property_input_node_output_name(material, prop)) if expr else None

        def custom(desc, code, x, y, channels=3, **inputs):
            expr = custom_nodes.get(desc) or library.create_material_expression(material, unreal.MaterialExpressionCustom, x, y)
            expr.set_editor_properties(dict(description=desc, code=code, inputs=custom_inputs(*inputs),
                include_file_paths=[VOLUME_CLOUD_INCLUDE if production_volume else NIGHT_CLOUD_INCLUDE],
                output_type=getattr(unreal.CustomMaterialOutputType, f"CMOT_FLOAT{channels}")))
            for pin, value in inputs.items():
                node, output_name = value if isinstance(value, tuple) else (value, "")
                link(node, expr, pin, output_name)
            return expr

        emissive = unreal.MaterialProperty.MP_EMISSIVE_COLOR
        extinction_property = unreal.MaterialProperty.MP_SUBSURFACE_COLOR
        extinction = property_input(extinction_property)
        faded_extinction = custom_nodes.get("Cloud distance extinction")
        if extinction and extinction[0] == faded_extinction:
            extinction = source(faded_extinction, "Extinction")
        base_color = unreal.MaterialProperty.MP_BASE_COLOR
        old_ambient = custom_nodes.get("Diffuse night-sky light")
        base_emission = source(old_ambient, "BaseEmission") if old_ambient else property_input(emissive)
        old_pearl = custom_nodes.get("Moonlit cloud pearl albedo")
        albedo = source(old_pearl, "Albedo") if old_pearl else property_input(base_color)
        weather_albedo = custom_nodes.get("Weather transition scattering")
        if weather_albedo:
            albedo = source(weather_albedo, "WeatherAlbedo")
        if not extinction or not albedo:
            raise RuntimeError(f"Missing volume extinction or albedo in {path}")

        position = next((n for n in nodes if isinstance(n, unreal.MaterialExpressionWorldPosition)), None)
        if position is None:
            position = library.create_material_expression(material, unreal.MaterialExpressionWorldPosition, 600, 850)
        height = next((n for n in nodes if isinstance(n, unreal.MaterialExpressionCloudSampleAttribute)), None)
        if height is None:
            height = library.create_material_expression(material, unreal.MaterialExpressionCloudSampleAttribute, 600, 700)
        band = custom_nodes.get("Epic cloud altitude bands")
        if band:
            weather_mix = named_parameter("WeatherVolumeMix", 1.0, 440, 660)
            albedo = custom("Weather transition scattering", """
[branch] if (Mix >= 1.0 || !McNightCloudMainView())
    return WeatherAlbedo;
float3 sigmaS = lerp(0.97 * Fair.x.xxx, WeatherAlbedo * WeatherExtinction, Mix);
return sigmaS / max(0.000001, Extinction);
""", 960, 1030, WeatherAlbedo=albedo, Mix=weather_mix,
                Fair=custom_nodes["Fair cumulus at weather transition"],
                WeatherExtinction=custom_nodes["Epic layer optical density"], Extinction=extinction)
            cloud_height = custom("Weather lighting height", """
return lerp(PhysicalHeight * (6.4 / 1.5), Band.x, Mix);
""", 825, 660, Band=band, Mix=weather_mix,
                PhysicalHeight=custom_nodes["Weather height in reference shell"])
        else:
            cloud_height = (height, "NormAltitudeInLayer")

        ambient = named_parameter("NightCloudAmbient", 0.0, 620, 760)
        sh = {f"SH{band}": named_parameter(f"CloudSH{band}", unreal.LinearColor(0, 0, 0, 0), 620, 920 + i * 120)
              for i, band in enumerate(("0", "X", "Y", "Z"))}
        strength = named_parameter("CloudSHStrength", 0.0, 620, 1410)
        ceiling = named_parameter("CloudSHCeiling", 0.7, 620, 1520)
        anchor = named_parameter("CloudSHAnchor", unreal.LinearColor(0, 0, 2.0e5, 0), 620, 1630)
        args = {"BaseEmission": base_emission} if base_emission else {}
        tint = "float3(0.28, 0.38, 1.0)" if production_volume else "float3(0.57, 0.73, 1.0)"
        setup = "float contrast = 1.0;\n"
        finish = "return radiance;"
        if production_volume:
            trace_distance = named_parameter("CloudTraceDistanceKm", 50.0, 620, 1890)
            fade = custom("Cloud tracing fade", "return McCloudTerminalFade(McCloudViewDistanceKm(Parameters), MaxKm);",
                          840, 1900, channels=1, MaxKm=trace_distance)
            faded = custom("Cloud distance extinction", "return Extinction * Fade;",
                           1110, 1860, Extinction=extinction, Fade=fade)
            if not library.connect_material_property(faded, "", extinction_property):
                raise RuntimeError(f"Could not connect volume distance fade in {path}")
            args["Fade"] = fade
            setup = "float contrast = McCloudFarContrast(McCloudViewDistanceKm(Parameters));\n"
            finish = "return Fade * radiance;"
        moon = named_parameter("CloudMoon", unreal.LinearColor(0, 0, 1, 0), 660, 1770)
        lighting = custom("Diffuse night-sky light",
            setup + "float3 radiance = " + ("BaseEmission + " if base_emission else "") +
            "McCloudDiffuseEmission(max(0.0, Extinction), saturate(Albedo), saturate(Height.r), Ambient, "
            "Position - Anchor, SH0, SHX, SHY, SHZ, Strength * contrast, Ceiling, " + tint + ") + "
            "McCloudPearlEmission(max(0.0, Extinction), saturate(Height.r), -Parameters.CameraVector, "
            "float4(Moon.xyz, Moon.w * contrast));\n" + finish,
            1180, 700, Extinction=extinction, Albedo=albedo, Height=cloud_height, Ambient=ambient,
            Position=(position, "XYZ"), Anchor=anchor, Strength=strength, Ceiling=ceiling,
            Moon=(moon, "RGBA"), **sh, **args)
        advanced = next(n for n in nodes if isinstance(n, unreal.MaterialExpressionVolumetricAdvancedMaterialOutput))
        advanced.set_editor_property("gray_scale_material", False)
        albedo_node, albedo_pin = albedo if isinstance(albedo, tuple) else (albedo, "")
        if not library.connect_material_property(lighting, "", emissive) or not library.connect_material_property(albedo_node, albedo_pin, base_color):
            raise RuntimeError(f"Could not connect night-cloud optical outputs in {path}")
        if old_pearl:
            library.delete_material_expression(material, old_pearl)
        library.recompile_material(material)
        if not assets.save_loaded_asset(material, False):
            raise RuntimeError(f"Could not save night cloud material {path}")
        unreal.log(f"MCUE_NIGHT_CLOUD_LIGHT {path}")


def import_night_galaxy():
    source = os.environ.get("MCUE_NIGHT_GALAXY_EXR")
    if not source:
        return
    task = unreal.AssetImportTask()
    task.set_editor_properties({
        "filename": str(Path(source).resolve(strict=True)),
        "destination_path": "/Game/Bridge/NightSky",
        "destination_name": "T_McNightGalaxy",
        "automated": True,
        "replace_existing": True,
    })
    tools.import_asset_tasks([task])
    texture = next((item for item in task.get_objects() if isinstance(item, unreal.Texture2D)), None)
    if not texture:
        raise RuntimeError(f"Could not import night galaxy texture {source}")
    texture.set_editor_properties({
        "compression_settings": unreal.TextureCompressionSettings.TC_HDR_COMPRESSED,
        "compression_no_alpha": True,
        "srgb": False,
        "address_x": unreal.TextureAddress.TA_WRAP,
        "address_y": unreal.TextureAddress.TA_CLAMP,
        # The Skybox group's anisotropic filter preserves detail along latitude near the poles.
        "filter": unreal.TextureFilter.TF_DEFAULT,
        "lod_group": unreal.TextureGroup.TEXTUREGROUP_SKYBOX,
        "lod_bias": 0,
        "mip_gen_settings": unreal.TextureMipGenSettings.TMGS_SIMPLE_AVERAGE,
        "never_stream": True,
        "virtual_texture_streaming": False,
    })
    width, height = texture.blueprint_get_size_x(), texture.blueprint_get_size_y()
    if width not in (4096, 8192) or width != 2 * height:
        raise RuntimeError(f"Expected a 4K or 8K 2:1 night sky texture, imported {width}x{height}")
    if not assets.save_loaded_asset(texture, False):
        raise RuntimeError(f"Could not save {texture.get_path_name()}")
    unreal.log(f"MCUE_NIGHT_GALAXY {texture.get_path_name()} {width}x{height} TC_HDR_COMPRESSED linear RGB")


AURORA_FIELD_PATH = "/Game/Bridge/NightSky/T_McAuroraField"


def import_aurora_field():
    source = os.environ.get("MCUE_AURORA_FIELD_PNG")
    if not source:
        if not assets.does_asset_exist(AURORA_FIELD_PATH):
            raise RuntimeError("Generate the aurora field with create_aurora_field.py and set MCUE_AURORA_FIELD_PNG")
        return

    task = unreal.AssetImportTask()
    task.set_editor_properties({
        "filename": str(Path(source).resolve(strict=True)),
        "destination_path": "/Game/Bridge/NightSky",
        "destination_name": "T_McAuroraField",
        "automated": True,
        "replace_existing": True,
    })
    tools.import_asset_tasks([task])
    texture = next((item for item in task.get_objects() if isinstance(item, unreal.Texture2D)), None)
    if not texture or (texture.blueprint_get_size_x(), texture.blueprint_get_size_y()) != (512, 512):
        raise RuntimeError(f"Expected a 512x512 aurora RGB field, got {source}")
    texture.set_editor_properties({
        "compression_settings": unreal.TextureCompressionSettings.TC_VECTOR_DISPLACEMENTMAP,
        "compression_no_alpha": True,
        "srgb": False,
        "address_x": unreal.TextureAddress.TA_WRAP,
        "address_y": unreal.TextureAddress.TA_WRAP,
        "filter": unreal.TextureFilter.TF_TRILINEAR,
        "lod_group": unreal.TextureGroup.TEXTUREGROUP_EFFECTS,
        "lod_bias": 0,
        "mip_gen_settings": unreal.TextureMipGenSettings.TMGS_SIMPLE_AVERAGE,
        "never_stream": True,
        "virtual_texture_streaming": False,
    })
    if not assets.save_loaded_asset(texture, False):
        raise RuntimeError(f"Could not save {texture.get_path_name()}")
    unreal.log(f"MCUE_AURORA_FIELD {texture.get_path_name()} 512x512 linear RGB, wrap XY, trilinear mips")


def prepare_earth_textures():
    source = os.environ.get("MCUE_EARTH_TEXTURES")
    for name, extension, srgb, compression in (
        ("T_Earth_Albedo", "png", True, unreal.TextureCompressionSettings.TC_BC7),
        ("T_Earth_DataPack", "tga", False, unreal.TextureCompressionSettings.TC_VECTOR_DISPLACEMENTMAP),
    ):
        path = f"{EARTH_FOLDER}/{name}"
        if source:
            filename = Path(source) / f"{name}.{extension}"
            if not filename.is_file():
                raise RuntimeError(f"Missing prepared Earth source art {filename}")
            task = unreal.AssetImportTask()
            task.set_editor_properties(dict(filename=str(filename), destination_path=EARTH_FOLDER,
                                            destination_name=name, automated=True, replace_existing=True))
            tools.import_asset_tasks([task])
        texture = assets.load_asset(path)
        if not isinstance(texture, unreal.Texture2D):
            raise RuntimeError(f"Missing {path}; bake Earth textures and set MCUE_EARTH_TEXTURES")
        x, y = texture.blueprint_get_size_x(), texture.blueprint_get_size_y()
        if x not in (4096, 8192) or y * 2 != x:
            raise RuntimeError(f"Unexpected Earth texture dimensions at {path}: {x} x {y}")
        if source:
            texture.set_editor_properties(dict(
                srgb=srgb, compression_settings=compression, compression_no_alpha=srgb,
                lod_group=unreal.TextureGroup.TEXTUREGROUP_SKYBOX,
                mip_gen_settings=unreal.TextureMipGenSettings.TMGS_SIMPLE_AVERAGE,
                address_x=unreal.TextureAddress.TA_WRAP, address_y=unreal.TextureAddress.TA_CLAMP,
                filter=unreal.TextureFilter.TF_TRILINEAR, never_stream=True, virtual_texture_streaming=False,
            ))
            if not assets.save_loaded_asset(texture, False):
                raise RuntimeError(f"Could not save {path}")
        if (texture.get_editor_property("srgb") != srgb or
                texture.get_editor_property("compression_settings") != compression or
                texture.get_editor_property("address_x") != unreal.TextureAddress.TA_WRAP or
                texture.get_editor_property("address_y") != unreal.TextureAddress.TA_CLAMP):
            raise RuntimeError(f"Unexpected channel encoding or addressing at {path}")
        unreal.log(f"MCUE_EARTH_TEXTURE {path} {x}x{y} {compression.name} sRGB={srgb}")


def build_solar_disk():
    function = assets.load_asset(SOLAR_DISK_PATH)
    photo = assets.load_asset("/Game/SolarSky/T_SolarPhotosphere_4K")
    grain = assets.load_asset("/Game/SolarSky/T_SolarGranulation")
    if (not isinstance(function, unreal.MaterialFunction) or
            not isinstance(photo, unreal.Texture2D) or not isinstance(grain, unreal.Texture2D)):
        raise RuntimeError("Copy MF_SolarDisk and its two textures from dist/SolarDisk-UE5.8.4/Content/SolarSky")

    def node(kind, x, y, **properties):
        expression = library.create_material_expression_in_function(
            function, getattr(unreal, f"MaterialExpression{kind}"), x, y)
        expression.set_editor_properties(properties)
        return expression

    def scalar_input(name, default, y):
        socket = node("FunctionInput", -420, y, input_name=name,
                      input_type=unreal.FunctionInputType.FUNCTION_INPUT_SCALAR, use_preview_value_as_default=True)
        link(node("Constant", -660, y, r=default), socket)
        return socket

    library.delete_all_material_expressions_in_function(function)
    function.set_editor_property("description", "NASA SDO/HMI photosphere with UE atmosphere transmittance")
    inputs = {
        "Diameter": scalar_input("DiameterOverride", 0.5357, -160),
        "Space": scalar_input("SpaceBlend", 0.0, 0),
        "Clock": node("Time", -420, 180),
        "Photo": node("TextureObject", -420, 300, texture=photo,
                      sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_GRAYSCALE),
        "Grain": node("TextureObject", -420, 460, texture=grain,
                      sampler_type=unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_GRAYSCALE),
    }
    disk = node("Custom", -70, 0, description="SDO/HMI photosphere",
                output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3, inputs=custom_inputs(*inputs),
                include_file_paths=[SOLAR_DISK_INCLUDE], code=r"""
        #if PIXELSHADER && MATERIAL_SKY_ATMOSPHERE && PROJECT_SUPPORT_SKY_ATMOSPHERE
        return McSolarPhotosphere(Parameters, Photo, PhotoSampler, Grain, GrainSampler, Diameter, Space, Clock);
        #else
        return 0.0;
        #endif
        """)
    for name, expression in inputs.items():
        link(expression, disk, name)
    link(disk, node("FunctionOutput", 240, 0, output_name="SolarLuminance"))
    library.update_material_function(function)
    if not assets.save_loaded_asset(function, False):
        raise RuntimeError(f"Could not save {SOLAR_DISK_PATH}")
    unreal.log(f"MCUE_SOLAR_FUNCTION {SOLAR_DISK_PATH}")
    return function


def build_skydome(solar, *, cirrus=False):
    name = "M_CirrusSky" if cirrus else "M_McSkyDome"
    folder = "/Game/CloudStudy" if cirrus else "/Game/Bridge"
    graph = MaterialGraph(name, unreal.MaterialShadingModel.MSM_UNLIT, unreal.BlendMode.BLEND_OPAQUE,
                          recreate=False, folder=folder)
    graph.material.set_editor_property("is_sky", True)
    graph.material.set_editor_property("two_sided", True)

    atmo = graph.node("SkyAtmosphereViewLuminance", -860, -320)
    sun_diameter = graph.scalar_param("SunAngularDiameterDegrees", 0.5357, -1360, -180)
    sun_diameter_clamp = graph.node("Clamp", -1110, -180, min_default=0.1, max_default=15.0)
    link(sun_diameter, sun_diameter_clamp)
    solar_scale = graph.scalar_param("SunDiskLuminanceScale", 1.0, -860, -250)

    def solar_disk(y, space=None):
        call = graph.node("MaterialFunctionCall", -700, y)
        if not call.set_material_function(solar):
            raise RuntimeError(f"Could not connect {SOLAR_DISK_PATH} to {name}")
        link(sun_diameter_clamp, call, "DiameterOverride")
        if space is not None:
            link(space, call, "SpaceBlend")
        return call, "SolarLuminance"

    camera_vector = graph.node("CameraVectorWS", -860, -40)
    sun_dir = graph.vector_param("SunDirection", unreal.LinearColor(0, 0, 1, 1), -860, 200)
    moon_dir = graph.vector_param("MoonDirection", unreal.LinearColor(0, 0, -1, 0), -860, 340)
    moon_phase = graph.scalar_param("MoonPhase", 0.0, -860, 480)
    overcast = graph.scalar_param("CloudWeather", 0.0, -860, 580)
    sky_flash = graph.scalar_param("SkyFlash", 0.0, -860, 680)
    clock = graph.scalar_param("EnvClock", 0.0, -860, 780)
    tier = graph.scalar_param("CloudQualityTier", 2.0, -860, 880)
    wind_vec = graph.vector_param("WindVector", unreal.LinearColor(0.022, 0.009, 0.0, 0.0), -860, 980)
    cloud_fallback_lum = graph.scalar_param("CloudFallbackLum", 120.0, -860, 1360)
    sky_flash_lum = graph.scalar_param("SkyFlashLum", 120.0, -860, 1460)
    weather_tex = graph.texture("/Engine/EngineSky/VolumetricClouds/CloudWeatherTexture", "WeatherTex", -860, 1120)
    moon_luminance = graph.scalar_param("MoonLuminance", 1.0, -860, 1980)

    night_scalars = {
        "NightAirglowIntensity": 0.014,
        "NightMilkyWayIntensity": 78.0,
        "NightGalaxyVeilMipBias": 3.65,
        "NightGalaxyVeilMix": 0.47,
        "NightGalaxyVeilFlowStrength": 0.19,
        "NightDimStarIntensity": 1.7,
        "NightHeroStarIntensity": 38.0,
        "NightStarScintillation": 0.055,
        "NightDustContrast": 1.35,
        "NightStarClusterStrength": 0.92,
        "NightHeroStarDensity": 1.0,
        "NightHeroStarRadiusDeg": 0.045,
        "NightHeroStarSaturation": 1.0,
        "NightHeroStarHalo": 0.09,
        "NightSkyQualityTier": 2.0,
        "NightAuroraIntensity": 0.0,
        "NightAuroraPalette": 0.0,
        "NightAuroraFilamentStrength": 0.63,
        "NightAuroraHorizonSin": 0.04361939,
        "NightAuroraColorShiftStrength": 0.86,
        "NightAuroraColorShiftSpeed": 0.010,
        "NightAuroraClock": 0.0,
        "NightAuroraSkyLightCapture": 0.0,
        "NightAuroraSkyLightScale": 0.15,
        "NightGemStars": 1.0,
        "NightCirrusCapture": 0.0,
        "NightMoonShaftSeed": 0.0,
    }
    night_inputs = {
        name: graph.scalar_param(name, value, -1550, 120 + index * 150)
        for index, (name, value) in enumerate(night_scalars.items())
    }
    night_inputs["NightSkyRotation"] = graph.vector_param(
        "NightSkyRotation", unreal.LinearColor(1.0, 0.0, 0.0, 0.0), -2110, 120
    )
    night_inputs["NightAuroraGeometry"] = (graph.vector_param(
        "NightAuroraGeometry", unreal.LinearColor(65.0, 125.0, 1620.0, 25.0), -2110, 280
    ), "RGBA")
    night_inputs["NightAuroraMotion"] = (graph.vector_param(
        "NightAuroraMotion", unreal.LinearColor(0.57357644, 0.81915204, 0.78, 0.0), -2110, 440
    ), "RGBA")
    night_inputs["NightAuroraTwilight"] = graph.vector_param(
        "NightAuroraTwilight", unreal.LinearColor(0.0, 0.0, 0.0, 0.0), -2110, 600
    )
    night_inputs["NightAuroraMoonrise"] = graph.vector_param(
        "NightAuroraMoonrise", unreal.LinearColor(0.0, 0.0, 0.0, 0.0), -2110, 760
    )
    night_inputs["NightAuroraField"] = graph.texture(AURORA_FIELD_PATH, "NightAuroraField", -2110, 1120, linear=True)
    night_inputs["NightGalaxyMap"] = graph.texture(NIGHT_GALAXY_PATH, "NightGalaxyMap", -2110, 980, linear=True)
    for i, band in enumerate(("0", "X", "Y", "Z")):
        key = f"CloudSH{band}"
        night_inputs[key] = graph.vector_param(key, unreal.LinearColor(0, 0, 0, 0), -2400, 1400 + 130*i)
    night_inputs["CloudSHStrength"] = graph.scalar_param("CloudSHStrength", 0.0, -2400, 1960)
    night_inputs["CloudSHCeiling"] = graph.scalar_param("CloudSHCeiling", 0.7, -2400, 2100)
    include_paths = ("/MinecraftUEViewer/Private/McNightSkyCommon.ush", "/MinecraftUEViewer/Private/McAurora.ush",
                     LUNAR_DISK_INCLUDE, NIGHT_CLOUD_INCLUDE)
    if cirrus:
        include_paths += (CIRRUS_INCLUDE,)
        night_inputs.update(
            CameraPosition=graph.node("CameraPositionWS", -2500, -480),
            PlanetGroundOriginKm=graph.vector_param("PlanetGroundOriginKm", unreal.LinearColor(0, 0, 0, 0), -2500, -350),
            PlanetRadiusKm=graph.scalar_param("PlanetRadiusKm", 6360.0, -2500, -210),
            CirrusControls=(graph.vector_param("CirrusControls", unreal.LinearColor(0, 0, 0, 0), -2500, -60), "RGBA"),
            CirrusMoon=(graph.vector_param("CirrusMoon", unreal.LinearColor(0, 0, 1, 0), -2500, 72), "RGBA"),
            NightMoonHalo22Intensity=graph.scalar_param("NightMoonHalo22Intensity", 0.16, -2500, 225),
            CirrusSeed=graph.scalar_param("CirrusSeed", 0.0, -2500, 490),
            CirrusHeightKm=graph.scalar_param("CirrusHeightKm", 9.0, -2500, 615),
            CirrusStorm=(graph.vector_param("CirrusStorm", unreal.LinearColor(0, 0, 0, 0), -2500, 740), "RGBA"),
            NightCirrusSHStrength=graph.scalar_param("NightCirrusSHStrength", 0.0, -2500, 360),
        )

    sky_inputs = dict(AtmoLuminance=atmo, SunDiskLuminanceScale=solar_scale, CameraVector=camera_vector,
                      SunDir=sun_dir, MoonDir=moon_dir, MoonPhase=moon_phase, Overcast=overcast, SkyFlash=sky_flash,
                      Clock=clock, QualityTier=tier, WindVec=wind_vec, WeatherTex=weather_tex,
                      CloudFallbackLum=cloud_fallback_lum, SkyFlashLum=sky_flash_lum, MoonLuminance=moon_luminance,
                      **lunar_surface_inputs(graph, -860, 1580), **night_inputs)
    cirrus_define = f"#define MCUE_CIRRUS_SKY {int(cirrus)}\n"
    end_defines = "\n#undef MCUE_CIRRUS_SKY\n#undef MCUE_SPACE_SKY\n#undef MCUE_FULL_ORBIT\n"
    ground = graph.custom("Physical atmosphere, deep sky, moon and fallback clouds",
                          cirrus_define + "#define MCUE_SPACE_SKY 0\n#define MCUE_FULL_ORBIT 0\n"
                          + SKYDOME_NIGHT_AND_FALLBACK + end_defines,
                          3, -180, 180, include_paths=include_paths, SunDisk=solar_disk(-180), **sky_inputs)
    space_params = graph.vector_param("SpaceParams", unreal.LinearColor(0, 0, 0, 0), -860, 2200)
    planet_center = graph.vector_param("PlanetCenterRelKm", unreal.LinearColor(0, 0, -6360, 6360), -860, 2370)
    planet_scroll = graph.vector_param("PlanetScrollRad", unreal.LinearColor(0, 0, 0, 0), -860, 2540)
    space_cloud = graph.scalar_param("SpaceCloudFade", 1.0, -860, 2710)
    space_optics = graph.vector_param("SpaceOptics", unreal.LinearColor(1.0, 1.0, 2.8, 1.0), -860, 2880)
    earth_albedo = graph.texture(f"{EARTH_FOLDER}/T_Earth_Albedo", "EarthAlbedo", -860, 3050)
    earth_data = graph.texture(f"{EARTH_FOLDER}/T_Earth_DataPack", "EarthData", -860, 3220, linear=True)
    orbit_inputs = dict(
        **sky_inputs, SunDisk=solar_disk(2120, graph.mask(space_params, "r", -720, 2280)),
        SunDiameter=sun_diameter_clamp, SpaceOptics=(space_optics, "RGBA"),
        EarthAlbedo=earth_albedo, EarthData=earth_data,
        SpaceParams=(space_params, "RGBA"), PlanetCenterRelKm=(planet_center, "RGBA"),
        PlanetScrollRad=planet_scroll, SpaceCloudFade=space_cloud,
    )
    full_orbit = graph.node("StaticSwitchParameter", 90, 710, parameter_name="UseFullOrbitSky", default_value=False)
    for full in (False, True):
        orbit_defines = cirrus_define + (
            "#define MCUE_SPACE_SKY (MATERIAL_SKY_ATMOSPHERE && PROJECT_SUPPORT_SKY_ATMOSPHERE)\n"
            f"#define MCUE_FULL_ORBIT (MCUE_SPACE_SKY && {int(full)})\n"
        )
        orbit = graph.custom(
            "Vacuum sky and orbital planet" if full else "Blended atmosphere and orbital planet",
            orbit_defines + SKYDOME_NIGHT_AND_FALLBACK + end_defines, 3, -180, 1350 if full else 800,
            include_paths=include_paths + (SPACE_SKY_INCLUDE,), **orbit_inputs,
        )
        link(orbit, full_orbit, "True" if full else "False")
    switch = graph.node("StaticSwitchParameter", 120, 160, parameter_name="UseSpaceSky", default_value=False)
    link(ground, switch, "False")
    link(full_orbit, switch, "True")
    graph.output(switch, "EMISSIVE_COLOR")
    graph.save(check_compile=True)
    build_space_instance(graph.material, "MI_McSpaceCirrusSky" if cirrus else "MI_McSpaceSkyDome", "UseSpaceSky")
    build_space_instance(graph.material, "MI_McOrbitCirrusSky" if cirrus else "MI_McOrbitSkyDome",
                         "UseSpaceSky", "UseFullOrbitSky")


def build_end_skydome():
    graph = MaterialGraph("M_McEndSkyDome", unreal.MaterialShadingModel.MSM_UNLIT,
                          unreal.BlendMode.BLEND_OPAQUE, recreate=False)
    graph.material.set_editor_properties({"is_sky": True, "two_sided": True})
    end_shell_mpc = assets.load_asset("/Game/Bridge/MPC_McEndShell")
    if not end_shell_mpc:
        raise RuntimeError("Missing /Game/Bridge/MPC_McEndShell; run create_end_lod_material.py first.")
    # Match BridgeEndSky's default main-island observer for the standalone material.
    inputs = {
        "CameraVector": graph.node("CameraVectorWS", -800, -380),
        "Galaxy": graph.texture(NIGHT_GALAXY_PATH, "EndGalaxy", -800, -220, linear=True),
        "Field": graph.texture(AURORA_FIELD_PATH, "EndDiskField", -800, -60, linear=True),
        "GalacticCore": graph.vector_param("EndGalaxyCore", unreal.LinearColor(0.50019593, 0.17651318, 0.84773058, 0), -800, 760),
        "GalacticPole": graph.vector_param("EndGalaxyPole", unreal.LinearColor(0.50964005, 0.73146807, -0.45301378, 0), -800, 910),
        "WorldToLogical": (graph.vector_param("EndBlackHoleWorldToLogical", unreal.LinearColor(0, 0, 0, 1),
                                               -800, 1050), "RGBA"),
        "OrbitTable": graph.texture(AURORA_FIELD_PATH, "EndBlackHoleOrbitTable",
                                    -800, 1230, linear=True),
        "OrbitReady": graph.scalar_param("EndBlackHoleOrbitReady", 0.0, -450, 1230),
        "SupernovaEnvelope": graph.node("CollectionParameter", -450, 1380, collection=end_shell_mpc,
                                        parameter_name="EndSupernovaEnvelope"),
        "SupernovaDynamics": graph.node("CollectionParameter", -450, 1520, collection=end_shell_mpc,
                                        parameter_name="EndSupernovaDynamics"),
        "SupernovaScale": graph.node("CollectionParameter", -450, 1660, collection=end_shell_mpc,
                                     parameter_name="EndSupernovaScale"),
    }
    for index, (name, value) in enumerate((
        ("CenterRs", (0.0, 0.0, 3000.0 / 52.0)),
        ("DiskNormal", (-0.49276446, 0.69019473, 0.52991926)),
        ("DiskAxis", (-0.81386272, -0.58105720, 0.0)),
        ("OutflowAxis", (0.05735940, 0.63342824, -0.77167257)),
    )):
        inputs[name] = graph.vector_param("EndBlackHole" + name, unreal.LinearColor(*value, 0),
                                          -800, 140 + index * 150)
    for index, (name, default) in enumerate((
        ("Brightness", 1.0), ("Clock", 0.0), ("Palette", 0.0), ("Steps", 56.0), ("Enabled", 1.0),
        ("ScreenLens", 0.0),
    )):
        inputs[name] = graph.scalar_param("EndBlackHole" + name, default, -450, 140 + index * 150)
    sky = graph.custom("End deep sky", """
float3 ray = normalize(-CameraVector);
float3 dx, dy;
McEndSkyFootprint(ray, dx, dy);
bool capture = McEndIsSkyCapture();
FMcEndSkyParams sky;
sky.GalacticCore = GalacticCore.xyz;
sky.GalacticPole = GalacticPole.xyz;
FMcEndBlackHoleParams p;
p.CenterRs = CenterRs.xyz;
p.DiskNormal = DiskNormal.xyz;
p.DiskAxis = DiskAxis.xyz;
p.OutflowAxis = OutflowAxis.xyz;
p.WorldToLogical = WorldToLogical;
p.SupernovaEnvelope = SupernovaEnvelope;
p.SupernovaDynamics = SupernovaDynamics;
p.SupernovaScale = SupernovaScale;
p.Brightness = Brightness;
p.Clock = Clock;
p.Palette = Palette;
p.Steps = Steps;
p.OrbitReady = OrbitReady;
p.ScreenLens = ScreenLens;
float3 radiance;
[branch] if (Enabled > 0.5)
    radiance = McEvaluateEndBlackHoleSky(ray, dx, dy, capture, sky, p, Galaxy, GalaxySampler, Field, FieldSampler,
                                         OrbitTable, OrbitTableSampler);
else
    radiance = McEndBackground(Galaxy, GalaxySampler, McEndRotateIntoShell(ray, WorldToLogical),
        McEndRotateIntoShell(dx, WorldToLogical), McEndRotateIntoShell(dy, WorldToLogical), capture, sky);
return radiance;
""", 3, -60, 0, include_paths=(END_BLACK_HOLE_INCLUDE,), **inputs)
    graph.output(sky, "EMISSIVE_COLOR")
    graph.save(check_compile=True)


def build_cloud_materials(volume_only=False):
    build_cloud()
    if not volume_only:
        build_stock_cloud_volume()
    build_night_cloud_ambient(volume_only)
    build_cloud_shadow_variant()
    build_local_cloud()
    build_space_cloud_materials(volume_only)


def build_sky_materials():
    prepare_earth_textures()
    solar = build_solar_disk()
    build_skydome(solar)
    build_skydome(solar, cirrus=True)


def build_precipitation_material():
    # Lightweight translucent unlit/soft-lit material for roof-occluded rain streaks and snowflakes.
    graph = MaterialGraph("M_McPrecipitation", unreal.MaterialShadingModel.MSM_UNLIT, unreal.BlendMode.BLEND_TRANSLUCENT)
    graph.material.set_editor_property("two_sided", True)
    uv = graph.node("TextureCoordinate", -640, -120)
    vcol = graph.node("VertexColor", -640, 40)
    tint = graph.vector_param("PrecipTint", unreal.LinearColor(0.76, 0.84, 0.94, 0.55), -640, 200)
    mode = graph.scalar_param("PrecipMode", 0.0, -640, 340)  # 0=Rain streak, 1=Snowflake
    precip_lum = graph.scalar_param("PrecipLuminance", 16.0, -640, 440)

    shape = graph.custom(
        "Rain streak / snowflake alpha mask",
        r"""
        float2 p = UV * 2.0 - 1.0;
        // Rain: crisp elongated streak with tapered tips
        float rainA = smoothstep(1.0, 0.05, abs(p.x)) * smoothstep(1.0, 0.25, abs(p.y));
        // Snow: soft radial crystal flake
        float r = length(p);
        float snowA = smoothstep(1.0, 0.18, r);
        return lerp(rainA, snowA, saturate(Mode)) * TintAlpha * VAlpha;
        """,
        1, -180, 120, UV=uv, Mode=mode, TintAlpha=(tint, "A"), VAlpha=(vcol, "A")
    )
    color = graph.custom(
        "Precipitation lit tint",
        "return TintRGB * VColor * max(0.05, PrecipLum);",
        3, -180, -80, TintRGB=tint, VColor=vcol, PrecipLum=precip_lum
    )
    graph.output(color, "EMISSIVE_COLOR")
    graph.output(shape, "OPACITY")
    graph.save()


def build_lightning_material():
    graph = MaterialGraph("M_McLightning", unreal.MaterialShadingModel.MSM_UNLIT, unreal.BlendMode.BLEND_ADDITIVE)
    graph.material.set_editor_property("two_sided", True)
    uv = graph.node("TextureCoordinate", -520, -80)
    vcol = graph.node("VertexColor", -520, 80)
    intensity = graph.scalar_param("LightningIntensity", 1.0, -520, 220)
    em = graph.custom(
        "High-energy lightning core + plasma glow",
        r"""
        float d = abs(UV.x * 2.0 - 1.0);
        float core = exp(-d * d * 18.0);
        float glow = exp(-d * 3.2);
        float3 col = lerp(float3(0.48, 0.74, 1.0), float3(1.0, 0.99, 1.0), core);
        return col * (core * 420.0 + glow * 55.0) * Intensity * VColor.rgb * VAlpha;
        """,
        3, -120, 40, UV=uv, VColor=vcol, VAlpha=(vcol, "A"), Intensity=intensity
    )
    graph.output(em, "EMISSIVE_COLOR")
    graph.save()


def build_solid():
    build_terrain("M_McSolid", unreal.BlendMode.BLEND_OPAQUE, unreal.MaterialShadingModel.MSM_CLEAR_COAT)


def build_small_emitter():
    build_terrain("M_McSmallEmitter", unreal.BlendMode.BLEND_MASKED, unreal.MaterialShadingModel.MSM_UNLIT)


LAVA_INCLUDE = "/MinecraftUEViewer/Private/McLava.ush"
LAVA_FIELD = "/Game/Bridge/T_McLavaField"


def prepare_lava_field():
    if assets.does_asset_exist(LAVA_FIELD) and os.environ.get("MCUE_IMPORT_LAVA") != "1":
        return
    source = Path(__file__).resolve().parents[1] / "Saved" / "T_McLavaField.tga"
    if not source.is_file():
        raise RuntimeError("Run Scripts/bake_lava.py before importing T_McLavaField")
    task = unreal.AssetImportTask()
    task.set_editor_properties(dict(filename=str(source), destination_path="/Game/Bridge",
                                    destination_name="T_McLavaField", automated=True, replace_existing=True))
    tools.import_asset_tasks([task])
    texture = assets.load_asset(LAVA_FIELD)
    if not texture or not task.get_editor_property("imported_object_paths"):
        raise RuntimeError("Could not import T_McLavaField")
    texture.set_editor_properties(dict(srgb=False, compression_settings=unreal.TextureCompressionSettings.TC_BC7,
                                       mip_gen_settings=unreal.TextureMipGenSettings.TMGS_SIMPLE_AVERAGE))
    if not assets.save_loaded_asset(texture, False):
        raise RuntimeError("Could not save T_McLavaField")


def build_lava_fountain():
    graph = MaterialGraph("M_McLavaFountain", unreal.MaterialShadingModel.MSM_UNLIT,
                          unreal.BlendMode.BLEND_OPAQUE)
    include = ("/MinecraftUEViewer/Private/McLavaFountain.ush",)
    inputs = {name: graph.node("TextureCoordinate", -810, i * 130, coordinate_index=i)
              for i, name in enumerate(("Radial", "Profile", "Seed", "Timing"))}

    def animated(name, y):
        switch = graph.node("PreviousFrameSwitch", -740, y)
        for prefix, pin, dy in (("", "Current Frame", 0), ("Previous", "Previous Frame", 145)):
            value = graph.vector_param(prefix + name, unreal.LinearColor(0, 0, 0, 0), -1100, y + dy)
            link(value, switch, pin, "RGBA")
        return switch

    inputs["Vent"] = animated("Fountain", 560)
    inputs["Impulse"] = animated("Impulse", 900)
    offset = graph.custom("Ballistic transport and stretching of closed lava meshes", """
        return McJetPosition(Radial, Profile, Seed, Timing, Vent, Impulse);
        """, 3, -350, 440, include_paths=include, **inputs)
    color = graph.custom("Cooling skin on molten ejecta", """
        float3 Delta = GetTranslatedWorldPosition(Parameters) - ResolvedView.TranslatedWorldCameraOrigin;
        return McJetColor(Radial, Profile, Seed, Timing, Vent, Impulse, Gain, Field, FieldSampler, Delta);
        """, 3, -350, 0, include_paths=include,
        Gain=graph.scalar_param("VisibleGain", 1, -810, -120),
        Field=graph.texture(LAVA_FIELD, "LavaField", -810, -265, linear=True), **inputs)
    graph.output(offset, "WORLD_POSITION_OFFSET")
    graph.output(color, "EMISSIVE_COLOR")
    graph.save(check_compile=True)


def build_lava_surface(name):
    options = "(uint)round(LightUV.x * 65535)" if name == "M_McFluidLava" else "0u"
    graph = MaterialGraph(name, unreal.MaterialShadingModel.MSM_UNLIT, unreal.BlendMode.BLEND_OPAQUE,
                          recreate=False)
    visible = graph.scalar_param("LavaVisibleGain", 36.0, -1250, 0)
    reflection = graph.scalar_param("LavaReflectionGain", 44.0, -1250, 110)
    day = graph.scalar_param("LavaDayResponse", .85, -1250, 220)
    primary = graph.custom("Adapt to bright exteriors without raising GI or reflection energy", """
        if (ResolvedView.RenderingReflectionCaptureMask > 0.0) return Reflected;
        float Compensation = clamp(ResolvedView.OneOverPreExposure * .11, .34, 12.0);
        return Visible * Compensation;
        """, 1, -950, 0, Visible=visible, Reflected=reflection)
    gain = lighting_ray_switch(graph, primary, reflection, -670, 0)
    uv = graph.node("TextureCoordinate", -1250, 410)
    atlas = graph.texture("/Engine/EngineResources/WhiteSquareTexture", "VoxelAtlas", -1250, 550)
    pbr = graph.texture("/Engine/EngineResources/Gray", "PbrAtlas", -1250, 730, linear=True)
    vertex = graph.node("VertexColor", -660, 845)
    surface = graph.custom("Molten basalt, incandescent rifts and cooling skin", """
        float3 Pigment = Texture2DSampleLevel(Atlas, AtlasSampler, UV, 0).rgb;
        float Mask = Texture2DSampleLevel(Packed, PackedSampler, UV, 0).b;
        return McLavaSurface(Parameters, Field, FieldSampler, float4(Motion, Impact), normalize(Parameters.TangentToWorld[2]),
            Clock, Gain, Day, LightUV.y, Pigment, Mask, VentA, VentB, PROFILE_OPTIONS);
        """.replace("PROFILE_OPTIONS", options), 3, -310, 0, include_paths=(LAVA_INCLUDE,), Gain=gain, Day=day, UV=uv, Atlas=atlas, Packed=pbr,
        Field=graph.texture(LAVA_FIELD, "LavaField", -660, 380, linear=True),
        Clock=graph.scalar_param("EnvClock", 0, -660, 550),
        LightUV=graph.node("TextureCoordinate", -660, 690, coordinate_index=1),
        VentA=(graph.vector_param("VentA", unreal.LinearColor(0, 0, 0, 0), -660, 980), "RGBA"),
        VentB=(graph.vector_param("VentB", unreal.LinearColor(0, 0, 0, 0), -660, 1120), "RGBA"),
        Motion=vertex, Impact=(vertex, "A"))
    graph.output(surface, "EMISSIVE_COLOR")
    graph.save(check_compile=True)


def build_lava(surface_only=False):
    if not surface_only:
        prepare_lava_field()
        build_lava_fountain()
        build_lava_surface("M_McLava")
    build_lava_surface("M_McFluidLava")
    if surface_only:
        return
    graph = MaterialGraph("M_McLavaCard", unreal.MaterialShadingModel.MSM_DEFAULT_LIT,
                          unreal.BlendMode.BLEND_OPAQUE)
    radiance = graph.vector_param("Radiance", unreal.LinearColor(0, 0, 0, 1), -540, 0)
    normal = graph.node("PixelNormalWS", -540, 140)
    direction = graph.vector_param("Direction", unreal.LinearColor(0, 0, 1, 0), -540, 290)
    graph.output(graph.node("Constant3Vector", -200, -140, constant=unreal.LinearColor(0, 0, 0, 1)), "BASE_COLOR")
    graph.output(graph.scalar(1.0, -200, 240), "ROUGHNESS")
    graph.output(graph.scalar(0.0, -200, 160), "SPECULAR")
    graph.output(graph.custom("Directional low-frequency lava radiance", """
        float Facing = Direction.w > 0.5 ? 1.0 : saturate(dot(N, Direction.xyz));
        return Radiance.rgb * Facing * McLavaCard(Parameters, Field, FieldSampler, Clock);
        """, 3, -200, 0, include_paths=(LAVA_INCLUDE,), Radiance=radiance, N=(normal, ""),
        Direction=(direction, "RGBA"), Field=graph.texture(LAVA_FIELD, "LavaField", -540, 450, linear=True),
        Clock=graph.scalar_param("EnvClock", 0, -540, 620)), "EMISSIVE_COLOR")
    graph.save(check_compile=True)

    if os.environ.get("MCUE_LAVA_ONLY") == "1" and assets.does_asset_exist("/Game/Bridge/M_McTerrainLumenProxy"):
        return
    proxy = MaterialGraph("M_McTerrainLumenProxy", unreal.MaterialShadingModel.MSM_DEFAULT_LIT,
                          unreal.BlendMode.BLEND_OPAQUE)
    proxy.material.set_editor_property("used_with_instanced_static_meshes", True)
    r = proxy.node("PerInstanceCustomData", -520, -120, data_index=0, const_default_value=0.28)
    g = proxy.node("PerInstanceCustomData", -520, 0, data_index=1, const_default_value=0.25)
    b = proxy.node("PerInstanceCustomData", -520, 120, data_index=2, const_default_value=0.24)
    albedo = proxy.custom("Proxy instance linear albedo", "return float3(R, G, B);", 3, -220, 0, R=r, G=g, B=b)
    proxy.output(albedo, "BASE_COLOR")
    proxy.output(proxy.scalar(0.88, -220, 160), "ROUGHNESS")
    proxy.output(proxy.scalar(0.15, -220, 260), "SPECULAR")
    proxy.output(proxy.scalar(0.0, -220, 360), "METALLIC")
    proxy.save(check_compile=True)


def build_vegetation():
    blend = unreal.BlendMode.BLEND_MASKED
    shading = unreal.MaterialShadingModel.MSM_TWO_SIDED_FOLIAGE
    build_terrain("M_McFoliage", blend, shading)
    build_terrain("M_McVegetation", blend, shading,
                  two_sided=False, subsurface_scale=0.20, subsurface_opacity=0.42)


def build_non_water_terrain():
    build_lava()
    blend = unreal.BlendMode
    shading = unreal.MaterialShadingModel
    build_solid()
    build_small_emitter()
    build_terrain("M_McCutout", blend.BLEND_MASKED, shading.MSM_DEFAULT_LIT)
    build_vegetation()
    build_terrain("M_McTranslucent", blend.BLEND_TRANSLUCENT, shading.MSM_THIN_TRANSLUCENT)


def build_night_post():
    graph = MaterialGraph("M_McNightPost", unreal.MaterialShadingModel.MSM_UNLIT,
                          unreal.BlendMode.BLEND_OPAQUE, recreate=False)
    graph.material.set_editor_property("material_domain", unreal.MaterialDomain.MD_POST_PROCESS)
    graph.material.set_editor_property("blendable_location", unreal.BlendableLocation.BL_SCENE_COLOR_AFTER_TONEMAPPING)
    color = graph.node("SceneTexture", -700, 0, scene_texture_id=unreal.SceneTextureId.PPI_POST_PROCESS_INPUT0)
    hdr = graph.node("SceneTexture", -700, 200, scene_texture_id=unreal.SceneTextureId.PPI_POST_PROCESS_INPUT2)
    depth = graph.node("SceneTexture", -700, 400, scene_texture_id=unreal.SceneTextureId.PPI_SCENE_DEPTH)
    weights = graph.vector_param("NightPostWeights", unreal.LinearColor(0, 0, 0, 0), -700, 600)
    emission = graph.custom("Outdoor night sky post-process comparisons", r"""
        float3 result = Color.rgb;
        #if PIXELSHADER && POST_PROCESS_MATERIAL
        float sky = smoothstep(120000.0, 250000.0, Depth.r);
        [branch] if (sky > 0.0)
        {
            float luma = dot(result, McNightPostLuma);
            if (Weights.r > 0.0) result = McNightPostShadowTint(result, luma, sky * Weights.r);
            if (Weights.g > 0.0) result = McNightPostHighlightRolloff(result, Hdr.rgb, sky * Weights.g);
            [branch] if (Weights.b > 0.0)
                result += McNightPostWideBloom(Parameters, GetDefaultSceneTextureUV(Parameters, PPI_PostProcessInput0), sky * Weights.b);
        }
        #endif
        return result;
        """, 3, -90, 100, Color=(color, "Color"), Hdr=(hdr, "Color"),
        Depth=(depth, "Color"), Weights=weights, include_paths=("/MinecraftUEViewer/Private/McNightPostProcess.ush",))
    graph.output(emission, "EMISSIVE_COLOR")
    graph.save()


def main():
    if os.environ.get("MCUE_REGIONAL_CLOUD_ONLY") == "1":
        bind_cumulus_occupancy()
        build_cloud_shadow_variant()
        bind_cirrus_seed()
        build_local_cloud()
        return
    if os.environ.get("MCUE_FLUID_SURFACES_ONLY") == "1":
        build_terrain("M_McFluidWater", unreal.BlendMode.BLEND_OPAQUE, unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)
        build_lava(surface_only=True)
        return
    if os.environ.get("MCUE_LAVA_ONLY") == "1":
        build_lava()
        return
    if os.environ.get("MCUE_SOLID_ONLY") == "1":
        build_terrain("M_McSolid", unreal.BlendMode.BLEND_OPAQUE, unreal.MaterialShadingModel.MSM_CLEAR_COAT)
        return
    p3_assets = os.environ.get("MCUE_WATER_P3_ONLY")
    if os.environ.get("MCUE_LIGHTING_LOD_ONLY") == "1":
        build_non_water_terrain()
    elif os.environ.get("MCUE_END_SKY_ONLY") == "1":
        build_end_skydome()
    elif os.environ.get("MCUE_SPACE_ONLY") == "1":
        build_sky_materials()
        build_space_cloud_materials()
    elif os.environ.get("MCUE_GATE4_ONLY") == "1":
        build_sky_materials()
        build_terrain("M_McWater", unreal.BlendMode.BLEND_OPAQUE, unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)
        build_night_post()
    elif os.environ.get("MCUE_LUNAR_SHAFT_ONLY") == "1":
        build_sky_materials()
    elif os.environ.get("MCUE_CAVE_SKY_ONLY") == "1":
        solar = assets.load_asset(SOLAR_DISK_PATH)
        if not isinstance(solar, unreal.MaterialFunction):
            raise RuntimeError(f"Missing solar disk function at {SOLAR_DISK_PATH}")
        build_skydome(solar)
        build_skydome(solar, cirrus=True)
    elif os.environ.get("MCUE_NIGHT_POST_ONLY") == "1":
        build_night_post()
    elif os.environ.get("MCUE_SMALL_EMITTER_ONLY") == "1":
        build_small_emitter()
    elif os.environ.get("MCUE_WET_STONE_ONLY") == "1":
        build_solid()
    elif os.environ.get("MCUE_FOLIAGE_WIND_ONLY") == "1":
        build_vegetation()
    elif os.environ.get("MCUE_TRANSLUCENT_ONLY") == "1":
        build_terrain("M_McTranslucent", unreal.BlendMode.BLEND_TRANSLUCENT, unreal.MaterialShadingModel.MSM_THIN_TRANSLUCENT)
    elif os.environ.get("MCUE_TERRAIN_WEATHER_ONLY") == "1":
        build_solid()
        build_vegetation()
        build_terrain("M_McTranslucent", unreal.BlendMode.BLEND_TRANSLUCENT, unreal.MaterialShadingModel.MSM_THIN_TRANSLUCENT)
    elif os.environ.get("MCUE_AURORA_SKY_ONLY") == "1":
        import_aurora_field()
        build_sky_materials()
    elif os.environ.get("MCUE_SKY_ONLY") == "1":
        import_night_galaxy()
        import_aurora_field()
        build_sky_materials()
        build_cloud_materials()
    elif os.environ.get("MCUE_NIGHT_CLOUDS_ONLY") == "1":
        build_cloud_materials()
        build_sky_materials()
    elif os.environ.get("MCUE_VOLUME_CLOUDS_ONLY") == "1":
        build_cloud_materials(volume_only=True)
    elif os.environ.get("MCUE_CLOUD_OCCUPANCY_ONLY") == "1":
        bind_cumulus_occupancy()
        build_cloud_shadow_variant()
    elif os.environ.get("MCUE_GLASS_LIGHT_ONLY") == "1":
        build_sun_caustics(glass=True)
    elif os.environ.get("MCUE_TERRAIN_SKY_LIGHT_ONLY") == "1":
        build_non_water_terrain()
        build_sun_caustics()
        build_sun_caustics(glass=True)
    elif os.environ.get("MCUE_WATER_INTERFACE_ONLY") == "1":
        build_terrain("M_McWater", unreal.BlendMode.BLEND_OPAQUE, unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)
    elif os.environ.get("MCUE_WATER_OPTICS_ONLY") == "1":
        build_terrain("M_McWater", unreal.BlendMode.BLEND_OPAQUE, unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)
        build_water_particle("M_McPlankton", False)
        build_water_particle("M_McWaterBubble", True)
    elif p3_assets in ("1", "surface", "effects"):
        build_terrain("M_McWater", unreal.BlendMode.BLEND_OPAQUE, unreal.MaterialShadingModel.MSM_SINGLE_LAYER_WATER)
        mc_fluid_habitat.build(MaterialGraph)
        if p3_assets in ("1", "effects"):
            create_fluid_impact_material.build(MaterialGraph, link)
        if p3_assets == "1":
            build_surface_water_particles()
    elif os.environ.get("MCUE_P2_CAUSTICS_ONLY") == "1":
        build_sun_caustics()
    elif os.environ.get("MCUE_VEGETATION_ONLY") == "1":
        build_vegetation()
    elif "--cloud-only" in sys.argv:
        build_cloud_materials()
    else:
        blend = unreal.BlendMode
        shading = unreal.MaterialShadingModel
        if os.environ.get("MCUE_NON_WATER_TERRAIN_ONLY") != "1":
            if os.environ.get("MCUE_TERRAIN_MATERIALS_ONLY") != "1":
                build_water_textures()
            build_terrain("M_McWater", blend.BLEND_OPAQUE, shading.MSM_SINGLE_LAYER_WATER)
            mc_fluid_habitat.build(MaterialGraph)
            build_sun_caustics()
            build_sun_caustics(glass=True)
            build_water_particle("M_McPlankton", False)
            build_water_particle("M_McWaterBubble", True)
            create_fluid_impact_material.build(MaterialGraph, link)
            build_surface_water_particles()
        if os.environ.get("MCUE_WATER_MATERIALS_ONLY") != "1":
            build_non_water_terrain()
            if os.environ.get("MCUE_TERRAIN_MATERIALS_ONLY") != "1" and os.environ.get("MCUE_NON_WATER_TERRAIN_ONLY") != "1":
                import_night_galaxy()
                import_aurora_field()
                build_cloud_materials()
                build_sky_materials()
                build_end_skydome()
                build_precipitation_material()
                build_lightning_material()


if __name__ == "__main__":
    main()
