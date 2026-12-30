// Standalone correctness regression. No Unreal, rendering, or wall-clock timing.
#include "../Source/MinecraftUEViewer/Private/BridgeFluidLease.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

using namespace BridgeFluid::Lease;

static FRequest Request()
{
    FRequest R;
    R.Scene = 5;
    R.Group = 1;
    R.Shape = {512, 1, true, true, true};
    R.Seconds = .05f;
    R.bConsumer = true;
    return R;
}

static void CheckTail()
{
    auto R = Request();
    FPolicy Policy;
    FQuietWindow Window;
    assert(!Policy.Step(R, 0).Owns());
    R.bImpulse = true;
    const auto First = Policy.Step(R, 0);
    assert(First.Runs() && First.bReset && First.Epoch);
    R.bImpulse = false;
    const auto Tail = Policy.Step(R, First.Epoch);
    assert(Tail.Phase == EPhase::Draining && !Tail.bReset);
    for (int I = 0; I < 60; ++I) assert(!Window.Due(Tail.Epoch, 0));
    for (int I = 0; I < 15; ++I) assert(Window.Due(Tail.Epoch, .05f) == (I % 5 == 4));
    for (uint32_t Bit : {1u, 2u, 4u, 8u})
    {
        assert(!Window.Complete(Tail.Epoch, 0));
        assert(!Window.Complete(Tail.Epoch, 0));
        assert(!Window.Complete(Tail.Epoch, Bit));
    }
    assert(!Window.Complete(Tail.Epoch, 0));
    assert(!Window.Complete(Tail.Epoch, 0));
    assert(Window.Complete(Tail.Epoch, 0));
    R.bImpulse = true;
    const auto Reentered = Policy.Step(R, Tail.Epoch);
    assert(Reentered.Runs() && !Reentered.bReset);
    R.bImpulse = false;
    const auto Next = Policy.Step(R, Tail.Epoch);
    assert(Next.Runs() && Next.Epoch != Tail.Epoch);
    assert(!Window.Due(Next.Epoch, .05f) && !Window.Complete(Tail.Epoch, 0));
    assert(Policy.Step(R, Tail.Epoch).Runs());
    const auto Sleep = Policy.Step(R, Next.Epoch);
    assert(Sleep.Owns() && !Sleep.Runs());
    R.Seconds = 0;
    for (int I = 0; I < 100; ++I) assert(Policy.Step(R, Next.Epoch).Owns());
    R.Seconds = .05f;
    R.bImpulse = true;
    const auto Woke = Policy.Step(R, Next.Epoch);
    assert(Woke.Runs() && Woke.bReset);
    R.bImpulse = false;
    const auto LastTail = Policy.Step(R, 0);
    assert(Policy.Step(R, LastTail.Epoch).Phase == EPhase::Sleeping);
    for (int I = 0; I < 17; ++I) assert(!Policy.Step(R, 0).Runs());
    assert(!Policy.Current().Owns() && !Policy.Current().WorkingSet());
}

static void CheckOwnership()
{
    FPolicy P;
    auto R = Request();
    R.bContinuous = true;
    assert(P.Step(R, 0).Runs());
    R.Shape.Layers = 2;
    auto Growth = P.Step(R, 0);
    assert(Growth.bGrow && !Growth.bReset);
    for (int I = 0; I < 200; ++I)
    {
        R.Shape.Layers = 1 + (I & 1);
        auto Plan = P.Step(R, Growth.Epoch);
        assert(Plan.Shape.Layers == 2 && !Plan.bGrow && !Plan.bChange && !Plan.bReset);
    }
    R.Group = 2;
    assert(P.Step(R, Growth.Epoch).bReset);
    R.Scene++;
    assert(P.Step(R, 0).bReset);
    R.bCut = true;
    assert(P.Step(R, 0).bReset);
    R.bCut = false;
    P.Reset();
    assert(P.Step(R, Growth.Epoch).bReset);
    R.bConsumer = false;
    assert(!P.Step(R, 0).Owns());
    R.bConsumer = true;
    R.Shape = {1024, 1, true, true, true};
    assert(P.Step(R, 0).bReset);
    R.Shape.Layers = 2;
    auto Peak = P.Step(R, 0);
    assert(Peak.bGrow && Peak.WorkingSet() == (82ull << 20) + 96 * 192 * 16 + 4);
    auto Trim = P.Step(R, 0, 64ull << 20);
    assert(Trim.bTrimmed && Trim.Runs() && !Trim.Shape.bAge);
    assert(P.Step(R, 0, 16ull << 20).Phase == EPhase::Denied);
    R.Group = 0;
    assert(P.Step(R, 0).Phase == EPhase::Denied);
    R.Group = 1;
    R.Shape.Layers = 3;
    assert(P.Step(R, 0).Phase == EPhase::Denied);
    R.Shape = {256, 1, false, false, false};
    assert(P.Step(R, 0).bReset);
}

// Deterministic event trace with simulated delayed reports and resets.
// Never use these counts as measured frame times or driver memory.
static void Replay(int Size)
{
    FPolicy P;
    auto R = Request();
    R.Shape.Size = Size;
    int Active = 0, Sleeping = 0, Free = 0, Growths = 0, Pulses = 0, Resets = 0, Closed = 0;
    uint64_t Peak = 0, Pending = 0;
    for (int Frame = 0; Frame < 12000; ++Frame)
    {
        int Tick = Frame % 240;
        if (Tick == 165) ++R.Scene;
        R.bConsumer = Tick < 196;
        R.bCut = Tick == 184;
        R.Shape.Layers = 1 + int((Tick > 4 && Tick < 74) && (Tick & 1));
        R.bImpulse = Tick == 0 || Tick == 64 || Tick == 121 || Tick == 165 || Tick == 184;
        R.bContinuous = Tick >= 5 && Tick < 58;
        if (Tick == 63 || Tick == 70 || Tick == 118) Pending = P.Current().Epoch;
        const bool WasOwned = P.Current().Owns();
        auto Plan = P.Step(R, Pending);
        if (R.bImpulse) { assert(Plan.Runs()); ++Pulses; }
        if (Tick == 165 || Tick == 184) assert(Plan.bReset);
        if (Tick == 64 || R.bContinuous) assert(Plan.Runs());
        if (!R.bConsumer) assert(!Plan.Owns());
        if (Plan.WorkingSet() > Peak) Peak = Plan.WorkingSet();
        Active += int(Plan.Runs());
        Sleeping += int(Plan.Phase == EPhase::Sleeping);
        Free += int(Plan.Phase == EPhase::Free);
        Closed += int(WasOwned && !Plan.Owns());
        Resets += int(Plan.bReset);
        Growths += int(Plan.bGrow);
        assert(Plan.WorkingSet() <= FPolicy::MaxBytes);
    }
    assert(Pulses == 250 && Growths == 50 && Sleeping > 0 && Free > 0);
    assert(Active + Sleeping + Free == 12000);
    std::printf("%d,%d,%d,%d,%d,%d,%d,%d,%llu\n", Size, Active, Sleeping, Free, Pulses, Growths,
        Resets, Closed, static_cast<unsigned long long>(Peak));
}

int main()
{
    CheckTail();
    CheckOwnership();
    std::puts("size,scheduled,sleeping,free,pulses,grows,resets,releases,max_logical_bytes");
    for (int Size : {256, 512, 1024}) Replay(Size);
}
