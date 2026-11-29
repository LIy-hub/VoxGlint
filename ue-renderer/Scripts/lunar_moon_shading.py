"""Compose the lunar surface and atmospheric halo in the Minecraft sky material."""

LUNAR_SKY_RENDER = r"""
    // Coverage belongs to the whole projected sphere, including the unlit side.
    float moonCoverage = 0.0;
    float3 moonRadiance = 0.0;
    float3 moonHalo = 0.0;
    float3 mDir = normalize(MoonDir.xyz);
    float phaseVisibility = McLunarPhaseVisibility(MoonPhase);
#if MCUE_SPACE_SKY
    float moonElevationGate = mDir.z > -0.05 ? 1.0 : spaceNightUnlock;
    float lunarOvercast = overcast * (1.0 - spaceNightUnlock);
    #if MCUE_FULL_ORBIT
    float maxAngle = 0.038 + lunarPixelAngle; // Includes the widest supported orbital diameter.
    [branch] if (phaseVisibility > 0.0 && dot(viewDir, mDir) > 1.0 - 0.5 * maxAngle * maxAngle) {
    #else
    [branch] if (phaseVisibility > 0.0 && moonElevationGate > 0.001) {
    #endif
#else
    float lunarOvercast = overcast;
    [branch] if (phaseVisibility > 0.0 && mDir.z > -0.05) {
#endif
        float cosTheta = dot(viewDir, mDir);
        float angle = acos(clamp(cosTheta, -1.0, 1.0));
        float halo = exp(-angle * 16.0) * 0.032 + exp(-angle * 5.0) * 0.008;
        moonHalo = float3(0.58, 0.72, 1.0) * halo * phaseVisibility *
               12.6 * (1.0 - lunarOvercast * 0.75) * horizonMask;

        float diameter = clamp(MoonDiameter, 0.1, 15.0);
#if MCUE_SPACE_SKY
        diameter = lerp(diameter, 0.518 * SpaceOptics.w, spaceFactor);
#endif
        float sinRadius = sin(radians(diameter * 0.5));
        if (cosTheta > 0.0 && angle < asin(sinRadius) + lunarPixelAngle) {
            FMcLunarSurface moon = McSampleLunarSurface(LunarAlbedo, LunarAlbedoSampler, LunarRelief, LunarReliefSampler,
                viewDir, lunarViewDx, lunarViewDy, mDir, sinRadius, lunarPixelAngle);
            moonCoverage = moon.Coverage;
            float phaseBackscatter = lerp(0.68, 1.0, sqrt(phaseVisibility));
            moonRadiance = McGroundMoonRadiance(moon, MoonPhase, phaseBackscatter) * MoonLuminance *
                           (1.0 - lunarOvercast * 0.85);
#if MCUE_SPACE_SKY
            moonCoverage *= moonElevationGate;
            LunarLighting lunar;
            float lunarGray = dot(moon.Albedo, McNightLuma);
            float3 silver = lerp(moon.Albedo, lunarGray * float3(0.98, 1.0, 1.045), 0.83);
            float orbitalLight = lunar.OrbitIntensity(moon.Radial, moon.NormalTS, MoonPhase);
            float3 earthshine = lunarGray * float3(0.47, 0.67, 1.0) *
                (0.0013 * smoothstep(0.0, 0.45, moon.Radial.z) * (1.0 - saturate(orbitalLight)));
            float3 orbital = (silver * orbitalLight * SpaceOptics.z + earthshine) *
                (280.0 * MoonLuminance * phaseBackscatter);
            moonRadiance = lerp(moonRadiance, orbital, spaceFactor);
#endif
        }

        // Center the light shaft seed on the lit crescent. Its foreground halo has no hard lunar edge.
        [branch] if (!reflectionCapture && NightMoonShaftSeed > 0.0 && phaseVisibility < 0.35 &&
                     angle < 3.0 * sinRadius) {
            float3 right = McLunarRight(mDir);
            float3 up = cross(mDir, right);
            float2 disk = float2(dot(viewDir, right), dot(viewDir, up)) / sinRadius;
            float2 offset = disk - float2(MoonPhase < 4.0 ? -0.78 : 0.78, 0.0);
            float innerHalo = exp2(-dot(offset * offset, float2(4.5, 1.25)));
            float crescent = smoothstep(0.0, 0.12, phaseVisibility) * (1.0 - smoothstep(0.20, 0.35, phaseVisibility));
            moonHalo += float3(0.64, 0.79, 1.0) * (3.0 * innerHalo * crescent * NightMoonShaftSeed *
                MoonLuminance * (1.0 - lunarOvercast * 0.85) * horizonMask);
        }
    }
#if MCUE_SPACE_SKY
    moonHalo *= 1.0 - spaceNightUnlock;
#endif
"""
