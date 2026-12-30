// Climate/clock state has no Viewer, Socket, UWorld, component or asset dependency.
#pragma once

#include "Math/UnrealMathUtility.h"

namespace BridgeClimate
{
    // The host still decides scene/climate changes and calls the two advancement
    // methods at their original frame stages. No callbacks or hidden time source.
    struct FSample
    {
        float GlobalRain;
        float Thunder;
        float LocalRain;
        float LocalSnow;
        float SkyFlash;
        float GameTimeSec;
    };

    class FSimulation
    {
    public:
        bool IsInitialized() const { return bInitialized; }
        float Overcast() const { return OvercastValue; }
        float Thunder() const { return ThunderValue; }
        float LocalRain() const { return LocalRainValue; }
        float LocalSnow() const { return LocalSnowValue; }
        float WindStrength() const { return WindStrengthValue; }
        float SkyFlash() const { return SkyFlashValue; }
        float Clock() const { return float(ClockValue); }

        void Initialize(const FSample& State, bool bWeatherAllowed)
        {
            bInitialized = true;
            OvercastValue = bWeatherAllowed ? State.GlobalRain : 0.f;
            ThunderValue = bWeatherAllowed ? State.Thunder : 0.f;
            LocalRainValue = bWeatherAllowed ? State.LocalRain : 0.f;
            LocalSnowValue = bWeatherAllowed ? State.LocalSnow : 0.f;
            WindStrengthValue = FMath::Lerp(0.16f, 0.85f, FMath::Max(OvercastValue, ThunderValue));
            SkyFlashValue = State.SkyFlash;
            ClockValue = State.GameTimeSec;
            LastGameTimeSec = State.GameTimeSec;
            bClockNeedsResumeSample = false;
        }

        void ObserveSkyFlash(float Value)
        {
            if (Value > SkyFlashValue)
            {
                SkyFlashValue = Value;
            }
        }

        void ApplyLightningFlash()
        {
            SkyFlashValue = FMath::Max(SkyFlashValue, 0.95f);
        }

        // TCP snapshots may arrive before the frame polls SHM. Only a normal,
        // nonzero tick accepts a clock sample; pause/resume keeps original
        // first changed sample semantics.
        void AdvanceClock(float Dt, bool bPaused, float GameTimeSec)
        {
            if (Dt > 0.0f)
            {
                if (bPaused)
                {
                    bClockNeedsResumeSample = true;
                }
                else
                {
                    if (GameTimeSec != LastGameTimeSec)
                    {
                        if (!bClockNeedsResumeSample && FMath::Abs(GameTimeSec - LastGameTimeSec) > 3.0f)
                        {
                            ClockValue = GameTimeSec;
                        }
                        bClockNeedsResumeSample = false;
                    }
                    ClockValue += Dt;
                }
                LastGameTimeSec = GameTimeSec;
            }
        }

        // Existing capture override semantics intentionally unchanged: explicit
        // clock write, never changes the last sampled game time/resume state.
        void OverrideClock(float Value)
        {
            ClockValue = Value;
        }

        void AdvanceClimate(const FSample& State, bool bWeatherAllowed, float AnimationDt)
        {
            const float TargetOvercast = bWeatherAllowed ? State.GlobalRain : 0.0f;
            const float TargetThunder = bWeatherAllowed ? State.Thunder : 0.0f;
            const float TargetLocalRain = bWeatherAllowed ? State.LocalRain : 0.0f;
            const float TargetLocalSnow = bWeatherAllowed ? State.LocalSnow : 0.0f;

            if (AnimationDt > 0.0f)
            {
                OvercastValue = FMath::FInterpTo(OvercastValue, TargetOvercast, AnimationDt, 0.55f);
                ThunderValue = FMath::FInterpTo(ThunderValue, TargetThunder, AnimationDt, 0.55f);
                LocalRainValue = FMath::FInterpTo(LocalRainValue, TargetLocalRain, AnimationDt, 1.35f);
                LocalSnowValue = FMath::FInterpTo(LocalSnowValue, TargetLocalSnow, AnimationDt, 1.35f);

                const float TargetWind = FMath::Lerp(0.16f, 0.78f, OvercastValue) + ThunderValue * 0.22f;
                WindStrengthValue = FMath::FInterpTo(WindStrengthValue, FMath::Clamp(TargetWind, 0.0f, 1.0f), AnimationDt, 0.6f);

                SkyFlashValue = FMath::Max(State.SkyFlash, FMath::Max(0.0f, SkyFlashValue - AnimationDt * 4.5f));
            }
        }

        void SuppressSkyFlash()
        {
            SkyFlashValue = 0.0f;
        }

    private:
        bool bInitialized = false;
        bool bClockNeedsResumeSample = false;
        float OvercastValue = 0.0f;
        float ThunderValue = 0.0f;
        float LocalRainValue = 0.0f;
        float LocalSnowValue = 0.0f;
        float WindStrengthValue = 0.16f;
        float SkyFlashValue = 0.0f;
        // Accumulate before rounding to the wire/material float. Late in
        // the 86400 s cycle, a float tick at 90 Hz rounds to only 1/128 s.
        double ClockValue = 0.0;
        float LastGameTimeSec = -1.0f;
    };
}
