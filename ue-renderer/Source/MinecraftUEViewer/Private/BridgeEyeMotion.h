#pragma once

#include "CoreMinimal.h"

// Only the eye translation follows the simulation clock. Rotation stays on the input path.
class FBridgeEyeMotion
{
public:
    bool IsNewTick(uint64 Id) const { return Id && Id != Tick; }
    bool HasPose() const { return Tick != 0 || bCut; }

    FVector Sample(double Now) const
    {
        if (bCut) return To;
        const double Time = bPaused ? PauseAt : Now;
        if (Time < Start && Start > TailAt)
        {
            return FMath::Lerp(Tail, From, FMath::Clamp((Time - TailAt) / (Start - TailAt), 0.0, 1.0));
        }
        return FMath::Lerp(From, To, FMath::Clamp((Time - Start) / Period, 0.0, 1.0));
    }

    void Observe(uint64 Id, uint64 SourceNs, double Now, FVector Prev, FVector Curr, bool bPause, bool bSnap)
    {
        if (bSnap)
        {
            *this = {};
            Tick = Id;
            From = To = Curr;
            bCut = true;
            return;
        }
        if (bPaused != bPause)
        {
            if (bPause) PauseAt = Now;
            else
            {
                Start += Now - PauseAt;
                TailAt += Now - PauseAt;
            }
            bPaused = bPause;
            EpochNs = 0;
        }
        if (!IsNewTick(Id)) return;

        const bool bRecent = Tick && !bCut && !bPause && Now - TailAt < 0.2;
        const bool bNext = bRecent && Id == Tick + 1 && To.Equals(Prev, 1.e-4);
        // A latest-only read can skip ticks during a brief game-thread stall.
        // Bridge at most two missed steps, and only if the surrounding steps agree.
        const uint64 Missed = Id > Tick ? Id - Tick - 1 : 0;
        const FVector Step = To - From;
        const bool bStraightGap = bRecent && (Missed == 1 || Missed == 2) && Step.SizeSquared() <= 1.0 &&
            !Step.IsNearlyZero(0.01) && (Prev - To).Equals(Step * double(Missed), 0.01) &&
            Step.Equals(Curr - Prev, 0.01);
        double NextStart = Now;
        if (bNext)
        {
            // Advance by simulation time, not by the spacing of two seqlock reads.
            // Keep the remaining part of the old tick when the new one arrives early.
            const double Boundary = Start + Period;
            Tail = Sample(Now);
            const double PhaseError = Now + 0.004 - Boundary;
            NextStart = Boundary + FMath::Clamp(0.125 * PhaseError, -0.005, 0.002);
            NextStart = FMath::Clamp(NextStart, Now - 0.005, Now + Period);
            // The first moving tick after an idle period must respond immediately.
            if (From == To && Prev != Curr) NextStart = FMath::Min(NextStart, Now);
        }
        else if (bStraightGap)
        {
            Tail = Sample(Now);
            NextStart = Now + Period * (Missed == 1 ? 0.75 : 1.0);
        }
        else
        {
            // Never connect unrelated positions across cuts or extended gaps.
            EpochNs = 0;
            Period = 0.05;
        }
        // nanoTime and UE time have unrelated origins. Measure only differences over
        // several ticks so one slow frame doesn't change the speed of the next tick.
        if (!EpochNs || SourceNs < EpochNs || Id - EpochTick >= 8)
        {
            if (EpochNs && SourceNs > EpochNs && Id > EpochTick)
            {
                const double Mean = double(SourceNs - EpochNs) * 1.e-9 / double(Id - EpochTick);
                const double Target = FMath::Abs(Mean - 0.05) < 0.003 ? 0.05 : FMath::Clamp(Mean, 0.035, 0.075);
                Period += FMath::Clamp(Target - Period, -0.002, 0.002);
            }
            EpochTick = Id;
            EpochNs = SourceNs;
        }
        Tick = Id;
        TailAt = Now;
        Start = NextStart;
        From = Prev;
        To = Curr;
        bCut = false;
    }

private:
    uint64 Tick = 0;
    uint64 EpochTick = 0;
    uint64 EpochNs = 0;
    double Period = 0.05;
    double Start = 0;
    double TailAt = 0;
    double PauseAt = 0;
    FVector Tail = FVector::ZeroVector;
    FVector From = FVector::ZeroVector;
    FVector To = FVector::ZeroVector;
    bool bPaused = false;
    bool bCut = false;
};
