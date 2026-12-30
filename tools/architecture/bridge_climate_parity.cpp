// Standalone parity test. Both candidate and literal baseline use the same
// supplied FMath shim; this cannot establish native UE ABI/compiler behavior.
#include "BridgeClimateSimulation.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <initializer_list>

namespace
{
    struct FBaseline
    {
        bool bInitialized = false;
        bool bClockNeedsResumeSample = false;
        float Overcast = 0.0f;
        float Thunder = 0.0f;
        float LocalRain = 0.0f;
        float LocalSnow = 0.0f;
        float WindStrength = 0.16f;
        float SkyFlash = 0.0f;
        float Clock = 0.0f;
        // Retain the original float path to count intentional rounding
        // differences. The live clock now rounds only at the public read.
        long double Elapsed = 0.0L;
        float LastGameTimeSec = -1.0f;

        void Initialize(const BridgeClimate::FSample& State, bool bWeatherAllowed)
        {
            bInitialized = true;
            Overcast = bWeatherAllowed ? State.GlobalRain : 0.f;
            Thunder = bWeatherAllowed ? State.Thunder : 0.f;
            LocalRain = bWeatherAllowed ? State.LocalRain : 0.f;
            LocalSnow = bWeatherAllowed ? State.LocalSnow : 0.f;
            WindStrength = FMath::Lerp(0.16f, 0.85f, FMath::Max(Overcast, Thunder));
            SkyFlash = State.SkyFlash;
            Clock = State.GameTimeSec;
            Elapsed = Clock;
            LastGameTimeSec = State.GameTimeSec;
            bClockNeedsResumeSample = false;
        }
        void Present(const BridgeClimate::FSample& State)
        {
            if (State.SkyFlash > SkyFlash)
            {
                SkyFlash = State.SkyFlash;
            }
        }
        void AdvanceClock(const BridgeClimate::FSample& State, float Dt, bool bPaused)
        {
            const float AnimationDt = bPaused ? 0.0f : Dt;
            if (Dt > 0.0f)
            {
                if (bPaused)
                {
                    bClockNeedsResumeSample = true;
                }
                else
                {
                    if (State.GameTimeSec != LastGameTimeSec)
                    {
                        if (!bClockNeedsResumeSample && FMath::Abs(State.GameTimeSec - LastGameTimeSec) > 3.0f)
                        {
                            Clock = State.GameTimeSec;
                            Elapsed = Clock;
                        }
                        bClockNeedsResumeSample = false;
                    }
                    Clock += AnimationDt;
                    Elapsed += AnimationDt;
                }
                LastGameTimeSec = State.GameTimeSec;
            }
        }
        void AdvanceClimate(const BridgeClimate::FSample& State, bool bWeatherAllowed, float AnimationDt)
        {
            const float TargetOvercast = bWeatherAllowed ? State.GlobalRain : 0.0f;
            const float TargetThunder = bWeatherAllowed ? State.Thunder : 0.0f;
            const float TargetLocalRain = bWeatherAllowed ? State.LocalRain : 0.0f;
            const float TargetLocalSnow = bWeatherAllowed ? State.LocalSnow : 0.0f;
            if (AnimationDt > 0.0f)
            {
                Overcast = FMath::FInterpTo(Overcast, TargetOvercast, AnimationDt, 0.55f);
                Thunder = FMath::FInterpTo(Thunder, TargetThunder, AnimationDt, 0.55f);
                LocalRain = FMath::FInterpTo(LocalRain, TargetLocalRain, AnimationDt, 1.35f);
                LocalSnow = FMath::FInterpTo(LocalSnow, TargetLocalSnow, AnimationDt, 1.35f);
                const float TargetWind = FMath::Lerp(0.16f, 0.78f, Overcast) + Thunder * 0.22f;
                WindStrength = FMath::FInterpTo(WindStrength, FMath::Clamp(TargetWind, 0.0f, 1.0f), AnimationDt, 0.6f);
                SkyFlash = FMath::Max(State.SkyFlash, FMath::Max(0.0f, SkyFlash - AnimationDt * 4.5f));
            }
        }
    };

    uint32_t Bits = 0xA1234B67u;
    uint32_t RandomBits()
    {
        Bits ^= Bits << 13;
        Bits ^= Bits >> 17;
        Bits ^= Bits << 5;
        return Bits;
    }
    float Unit()
    {
        return float(RandomBits() % 4097u) / 4096.f;
    }
    int CheckCount = 0;
    int ClockCorrections = 0;
    void CompareFloat(float Reference, float Candidate, const char* Field)
    {
        ++CheckCount;
        if (std::memcmp(&Reference, &Candidate, sizeof(float)) != 0)
        {
            std::fprintf(stderr, "%s: expected %a, actual %a, check %d\n",
                Field, double(Reference), double(Candidate), CheckCount);
            std::abort();
        }
    }
    void Compare(const FBaseline& A, const BridgeClimate::FSimulation& B)
    {
        if (A.bInitialized != B.IsInitialized()) std::abort();
        CompareFloat(A.Overcast, B.Overcast(), "Overcast");
        CompareFloat(A.Thunder, B.Thunder(), "Thunder");
        CompareFloat(A.LocalRain, B.LocalRain(), "LocalRain");
        CompareFloat(A.LocalSnow, B.LocalSnow(), "LocalSnow");
        CompareFloat(A.WindStrength, B.WindStrength(), "WindStrength");
        CompareFloat(A.SkyFlash, B.SkyFlash(), "SkyFlash");
        CompareFloat(float(A.Elapsed), B.Clock(), "Clock");
        if (A.Clock != B.Clock()) ++ClockCorrections;
    }
}

int main()
{
    FBaseline Old;
    BridgeClimate::FSimulation New;
    Compare(Old, New);
    BridgeClimate::FSample State{};
    const float Dts[] = {0.f, 0.001f, 0.0166f, 0.0625f, 0.1f, -0.f};
    const float GameDeltas[] = {0.f, 0.05f, 0.125f, 3.f, 3.0001f, 50.f, -17.25f};
    for (int I = 0; I < 16000; ++I)
    {
        const bool bAllowWeather = (RandomBits() % 3u) != 0;
        State = {Unit(), Unit(), Unit(), Unit(), Unit(),
            FMath::Max(0.f, State.GameTimeSec + GameDeltas[RandomBits() % 7u])};
        if ((I % 97) == 0)
        {
            Old = {};
            New = {};
            Compare(Old, New);
        }
        if (!Old.bInitialized || (I % 31) == 0)
        {
            Old.Initialize(State, bAllowWeather);
            New.Initialize(State, bAllowWeather);
        }
        else
        {
            Old.Present(State);
            New.ObserveSkyFlash(State.SkyFlash);
        }
        Compare(Old, New);

        if ((I % 23) == 0)
        {
            Old.SkyFlash = FMath::Max(Old.SkyFlash, 0.95f);
            New.ApplyLightningFlash();
            Compare(Old, New);
        }
        const float Dt = Dts[RandomBits() % 6u];
        const bool bPaused = (RandomBits() % 5u) < 2u;
        Old.AdvanceClock(State, Dt, bPaused);
        New.AdvanceClock(Dt, bPaused, State.GameTimeSec);
        Compare(Old, New);
        if ((I % 17) == 0)
        {
            Old.Clock = Unit() * 100.f - 50.f;
            Old.Elapsed = Old.Clock;
            New.OverrideClock(Old.Clock);
            Compare(Old, New);
        }
        const float AnimationDt = bPaused ? 0.f : Dt;
        Old.AdvanceClimate(State, bAllowWeather, AnimationDt);
        New.AdvanceClimate(State, bAllowWeather, AnimationDt);
        Compare(Old, New);
        if ((I % 13) == 0)
        {
            Old.SkyFlash = 0.f;
            New.SuppressSkyFlash();
            Compare(Old, New);
        }
    }
    for (const int Hz : {6, 30, 60, 90, 120, 144})
    {
        State.GameTimeSec = 79000.f;
        New.Initialize(State, true);
        for (int Frame = 0; Frame < 60 * Hz; ++Frame)
            New.AdvanceClock(1.f / Hz, false, State.GameTimeSec + float(Frame) / Hz);
        CompareFloat(79060.f, New.Clock(), "One minute elapsed");
    }
    std::printf("%d exact weather / elapsed-time checks (shared FMath shim), %d clock reads corrected vs float accumulation\n",
        CheckCount, ClockCorrections);
}
