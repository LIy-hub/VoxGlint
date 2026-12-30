// Pure CPU policy. Inputs are completed GPU frames, not game-thread cadence.
#pragma once

namespace BridgeCloudBudget
{
    // Visual tier is normalized (including RasterHigh -> High) by the host.
    // 2 is an explicit, process-only preview over a saved manual pair. A
    // disabled volume, an external renderer or a cinematic tier always wins.
    constexpr bool Automatic(int Tier, bool RegionalVolume, bool HasManualMode, bool HasManualScale, int Policy)
    {
        return RegionalVolume && Tier >= 1 && Tier <= 3 &&
            (Policy == 2 || (Policy == 1 && !HasManualMode && !HasManualScale));
    }

    // A full-res VRT traces many more primary rays. In a real-scale deck on
    // Mac, reuse the native Beer map for their sunlight even when the player
    // has locked the primary resolution and step cap. Keep the cinematic path.
    constexpr bool CachedLighting(int Policy, bool Adaptive, bool Mac, bool Physical, int Tier, int Mode)
    {
        if (Policy >= 0) return Policy > 0;
        return Adaptive || (Mac && Physical && Tier >= 1 && Tier <= 3 && Mode == 2);
    }

    // At grazing angles a fixed step cap has to cover the entire trace.
    // Limit those steps to a shorter interval only while crossing the layer.
    // Preserve fixed cinema, full-resolution and compressed baselines.
    constexpr bool ShortNearTrace(bool Adaptive, bool Physical, int Tier, int Mode)
    {
        return Adaptive || (Physical && Tier >= 1 && Tier <= 3 && (Mode == 0 || Mode == 1));
    }

    // UE 5.8 ShouldVolumetricCloudsApplyFogDuringUpsampling only applies
    // late fog for these native VRT modes. The UI's last option is VRT 3.
    constexpr bool SupportsLateFog(int VrtMode)
    {
        return VrtMode == 0 || VrtMode == 2;
    }

    struct FTrace
    {
        int View;
        int Shadow;
        int DistanceTenthsKm;
    };

    struct FMaps
    {
        int ShadowMax;
        int SkyAOMax;
    };

    // The directional light normally uses 512 texels, the sky light 256.
    // Pin each pair for the entire automatic preset. Resizing it at every
    // budget transition invalidates native shadow history and shifts lighting.
    constexpr FMaps Maps(int VisualTier, bool AutomaticMaps)
    {
        if (AutomaticMaps && VisualTier >= 1 && VisualTier <= 3)
            return VisualTier == 1 ? FMaps{320, 160} : VisualTier == 2 ? FMaps{384, 192} : FMaps{448, 224};
        return {VisualTier >= 4 ? 1024 : 512, VisualTier >= 3 ? 2048 : VisualTier >= 2 ? 1024 : 256};
    }

    // Keep UE's depth-aware Mode 0 history allocated. Moving close reassigns
    // samples to the viewing ray before spending more on lighting. No change
    // to cloud types, world scale, or scene resolution.
    constexpr FTrace Trace(int Tier, int Level, int Near, bool Physical = false, bool Deep = false)
    {
        constexpr FTrace Far[] = {{56, 4, 9}, {62, 5, 11}, {88, 6, 12},
                                  {96, 6, 11}, {128, 8, 15}, {192, 12, 19}, {256, 16, 22}};
        constexpr FTrace Close[] = {{96, 4, 9}, {128, 5, 10}, {160, 6, 12},
                                    {144, 6, 11}, {176, 8, 13}, {224, 12, 16}, {288, 16, 18}};
        const int Index = (Tier <= 1 ? 0 : Tier == 2 ? 3 : 4) + (Level <= 0 ? 0 : Level >= 2 ? 2 : 1);
        const int Weight = Near < 0 ? 0 : Near > 4 ? 4 : Near;
        const auto Mix = [Weight](int A, int B) { return (A * (4 - Weight) + B * Weight + 2) / 4; };
        // The 2.35 km fair-weather layer only fills about a third of the
        // 6.30 km storm shell. Aim for 40+ vertical steps under pressure.
        constexpr int RealFar[] = {32, 35, 42, 48, 56, 64, 76};
        constexpr int RealNear[] = {26, 29, 33, 34, 38, 44, 48};
        // Deep events switch from the cached light map to per-sample light
        // rays. Give the 16.2 km envelope its own spacing, keeping detail in
        // the wall when crossing it. No change to the normal storm budget.
        if (Deep)
        {
            constexpr int DeepShadow[] = {3, 4, 5, 3, 5, 8, 12};
            const int Distance = Mix(224, 96);
            return {Mix(Far[Index].View, Close[Index].View), DeepShadow[Index],
                Physical ? Distance : Distance / 8};
        }
        return {Mix(Far[Index].View, Close[Index].View), Far[Index].Shadow,
            Physical ? Mix(RealFar[Index], RealNear[Index]) :
                Mix(Far[Index].DistanceTenthsKm, Close[Index].DistanceTenthsKm)};
    }

    // Enter at 384 / 288 / 192 / 96 m in the physical deck. Leave each
    // band 32 m later. The compact regression uses 1/4 of these distances.
    constexpr int Proximity(int Previous, float OutsideMetres, bool Physical = false)
    {
        int Next = Previous;
        const float Step = Physical ? 96.f : 24.f;
        const float Hysteresis = Physical ? 32.f : 8.f;
        while (Next < 4 && OutsideMetres < (4 - Next) * Step) ++Next;
        while (Next > 0 && OutsideMetres > (5 - Next) * Step + Hysteresis) --Next;
        return Next;
    }

    struct FController
    {
        int Level = 1;
        double AverageMs = 0;
        double DurationMs = 0;
        int Frames = 0;

        void ClearWindow()
        {
            AverageMs = 0;
            DurationMs = 0;
            Frames = 0;
        }

        // A spike, a stalled capture or a disjoint batch must not switch
        // settings. Use different thresholds and delays for both directions.
        bool Sample(double Ms, double TargetMs)
        {
            if (!(Ms > 0 && Ms < 250 && TargetMs > 0)) return false;
            // A hitch must not contribute most of a reduction window. Cap the
            // contribution, not the measured time that drives the moving mean.
            const double Elapsed = Ms < 50.0 ? Ms : 50.0;
            const double Weight = Elapsed / (120.0 + Elapsed);
            AverageMs = AverageMs > 0 ? AverageMs + (Ms - AverageMs) * Weight : Ms;
            const bool Reduce = Level > 0 && AverageMs > TargetMs * 1.06 && Ms > TargetMs;
            const bool Raise = Level < 2 && AverageMs < TargetMs * .76 && Ms < TargetMs * .90;
            if (!Reduce && !Raise)
            {
                // Decay evidence on neutral frames. Resetting unconditionally
                // would let one fast frame in six defeat sustained pressure.
                if (DurationMs < -Elapsed) DurationMs += Elapsed;
                else if (DurationMs > Elapsed) DurationMs -= Elapsed;
                else DurationMs = 0;
                Frames = Frames > 1 && DurationMs != 0 ? Frames - 1 : 0;
                if (!Frames) DurationMs = 0;
                return false;
            }
            if ((DurationMs > 0 && Reduce) || (DurationMs < 0 && Raise))
            {
                DurationMs = 0;
                Frames = 0;
            }
            DurationMs += Reduce ? -Elapsed : Elapsed;
            ++Frames;
            if ((Frames >= 7 && DurationMs <= -300.0) || (Frames >= 24 && DurationMs >= 1600.0))
            {
                Level += Reduce ? -1 : 1;
                ClearWindow();
                return true;
            }
            return false;
        }
    };
}
