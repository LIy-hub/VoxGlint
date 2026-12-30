#include "../Source/MinecraftUEViewer/Private/BridgeFluidFallsModel.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <vector>

using namespace BridgeFluidFalls;
using namespace BridgeFluidFalls::Water;

static std::vector<FInterval> CaptureSpan(int Low, int High)
{
    std::vector<FInterval> Result;
    for (int Y = Low; Y <= High; ++Y)
    {
        const int Base = Y & ~15;
        const int First = std::max(Base - 16, Low);
        const int Last = std::min(Base + 31, High);
        std::array<std::uint8_t,16> Face{};
        Face[0] = 41;
        Face[6] = First == Base - 16 || Last == Base + 31 ? 2 : 0;
        Face[12] = std::uint8_t(Last - First + 1);
        Face[14] = std::uint8_t(Last - Y);
        Face[15] = std::uint8_t(Y - First);
        FSegment Segment{};
        assert(Decode(15, Y - Base, 0, Face.data(), Segment));
        assert(Segment.Column == 15);
        Result.emplace_back(Base, Segment);
        Face[6] ^= 2;
        assert(!Decode(15, Y - Base, 0, Face.data(), Segment));
    }
    return Result;
}

static FInterval Stitch(const std::vector<FInterval>& Segments)
{
    FInterval Span = Segments.front();
    for (const auto& Part : Segments) assert(Span.Join(Part));
    assert(Span.Complete());
    return Span;
}

static void TestHeights()
{
    std::printf("width,drop,sections,velocity_mps,seconds,integrated_strength\n");
    for (int Width : {1,3,8})
    for (int Drop : {1,3,8,20,48})
    {
        const int Y = -2;
        const auto Segments = CaptureSpan(Y, Y + Drop - 1);
        FInterval Span = Stitch(Segments);
        assert(Span.Low == Y && Span.High - Span.Low + 1 == Drop);
        const int LipY = Y + Drop;
        FSurfaceSample Lip{LipY,LipY*64+56,1,std::min(31,Drop+1),0,{56,56,56,56},Drop+1>31};
        assert(ValidLip(Span,Lip,std::min(Drop,16+(LipY & 15))));
        FSurfaceSample Pool{Y,Y*64+60,1,4,0,{64,64,56,56},false};
        assert(Receives(Span,Lip,3,Pool));
        assert(!Receives(Span,Lip,2,Pool));
        const auto Flight = Fall(float(Drop));
        const auto Hit = Impact(float(Drop),1,4);
        float Total = 0;
        for (int X=0; X<Width; ++X) Total += Hit.Strength;
        std::printf("%d,%d,%d,%.4f,%.4f,%.4f\n",Width,Drop,(Span.High>>4)-(Span.Low>>4)+1,
            Flight.Speed,Flight.Seconds,Total);
        assert(std::abs(Total-Width*Hit.Strength) < 1.e-5f);
        assert(Impact(float(Drop),1,0.25f).Strength < Hit.Strength);
    }
    for (int Low = -32; Low < 0; ++Low)
    for (int Length=1; Length<=128; ++Length)
    {
        const auto Parts = CaptureSpan(Low, Low+Length-1);
        auto Span = Stitch(Parts);
        assert(Span.Low == Low && Span.High == Low+Length-1);
        if ((Low>>4) != (Span.High>>4))
            assert(!Parts.front().Complete() && !Parts.back().Complete());
    }
}

static void TestRemovals()
{
    const auto Parts = CaptureSpan(0,49);
    FInterval Cut = Parts.front();
    auto Foreign = Parts[16];
    Foreign.Group = 2;
    assert(!Cut.Join(Foreign));
    assert(!Cut.Join(Parts[32]));
    assert(!Cut.Complete());
    const auto Ledge = CaptureSpan(17, 49);
    assert(!Cut.Join(Ledge.front()));
    const auto Reopened = Stitch(Parts);
    const auto Upper = Stitch(Ledge);
    assert(Reopened.Low == 0 && Upper.Low == 17);
    FSurfaceSample Lip{50,3256,1,31,0,{56,56,56,56},true};
    FSurfaceSample Pool{0,60,1,4,0,{64,64,56,56},false};
    assert(!Receives(Upper,Lip,3,Pool));
    assert(Receives(Reopened,Lip,3,Pool));
    assert(!Allows(1,2) && !Allows(2,1) && !Allows(2,2));
    assert(!Allows(0,1) && !Allows(1,0));
    Pool.Group = 2;
    assert(!Receives(Reopened,Lip,3,Pool));
    Pool.Group = 1;
    Lip.Group = 2;
    assert(!Receives(Reopened,Lip,3,Pool));
    Pool.Group = 2;
    assert(!Receives(Reopened,Lip,3,Pool));
    Lip.Group = Pool.Group = 1;
    assert(Receives(Reopened,Lip,3,Pool));
    Pool.Blocked = 4;
    assert(!Receives(Reopened,Lip,3,Pool));
    Pool.Blocked = 0;
    Pool.Y = -1;
    assert(!Receives(Reopened,Lip,3,Pool));
    Pool.Y = 0;
    Pool.Corners[0] = 63;
    assert(!Receives(Reopened,Lip,3,Pool));
    Lip.Group = 2;
    assert(!ValidLip(Reopened,Lip,18));
    Lip.Group = 1;
    assert(!ValidLip(Reopened,Lip,17));
    Lip.bSaturated = false;
    assert(!ValidLip(Reopened,Lip,18));
}

static void TestPropagatingFront()
{
    // The source placed at y=162 first reached 159, then continued to
    // y=152. The section at 160 still has its original three-block drop.
    for (int Boundary : {-16, 0, 160})
    for (int Tail = 1; Tail <= 16; ++Tail)
    {
        const int LipY = Boundary + 2;
        const int Bottom = Boundary - 8;
        const int Observed = Boundary - Tail;
        auto Lower = CaptureSpan(Bottom,LipY - 1).front();
        const auto Upper = CaptureSpan(Observed,LipY - 1).back();
        Lower.ToeMask = 1;
        assert(!Lower.Complete() && !Upper.Complete());
        assert(Lower.Join(Upper) && Lower.Join(Upper) && Lower.Complete());
        assert(Lower.Low == Bottom && Lower.High == LipY - 1 && Lower.ToeMask == 1);
        FSurfaceSample Lip{LipY,LipY*64+56,1,15,0,{56,56,56,56},false};
        FSurfaceSample Pool{Bottom-1,Bottom*64-4,1,4,0,{64,56,64,56},false};
        assert(ValidLip(Lower,Lip,LipY - Observed));
        assert(!ValidLip(Lower,Lip,LipY - Observed - 1));
        assert(Receives(Lower,Lip,1,Pool));
        Lip.Depth = 11;
        assert(!Receives(Lower,Lip,1,Pool));
        Lip.Depth = 10;
        assert(!ValidLip(Lower,Lip,LipY - Observed));

        auto MissingAbove = CaptureSpan(Bottom,Boundary - 1).front();
        assert(!MissingAbove.Join(Upper));
        auto MissingBelow = CaptureSpan(Bottom,LipY - 1).front();
        assert(!MissingBelow.Join(CaptureSpan(Boundary,LipY - 1).front()));
        assert(!MissingBelow.Join(CaptureSpan(Boundary + 1,LipY - 1).front()));
    }
    const auto Boundary = Stitch(CaptureSpan(152,159));
    FSurfaceSample Lip{160,160*64+56,1,12,0,{56,56,56,56},false};
    assert(ValidLip(Boundary,Lip,1));
    assert(!ValidLip(Boundary,Lip,0) && !ValidLip(Boundary,Lip,17));
}

static void TestBubbles()
{
    FSurfaceSample Pool{4,312,1,5,0,{56,56,56,56},false};
    FBubblePulse Pulse{};
    assert(BubblePulse(Pool,0,5,false,false,Pulse) && Pulse.VelocityY > 0);
    assert(BubblePulse(Pool,0,5,true,false,Pulse) && Pulse.VelocityY < 0);
    assert(!BubblePulse(Pool,0,5,true,true,Pulse)); // cap
    assert(!BubblePulse(Pool,0,4,true,false,Pulse)); // ends under the interface
    assert(!BubblePulse(Pool,-1,6,false,false,Pulse)); // stale bottom
    Pool.Group = 2;
    assert(!BubblePulse(Pool,0,5,false,false,Pulse));
}

static void TestPhase()
{
    float Last = -1;
    for (int I = 0; I <= 5000; ++I)
    {
        const float S = float(I) / 100.f;
        const auto Full = Fall(S);
        assert(Full.Seconds > Last && Full.Speed <= 15 && Full.Area >= 0.50f);
        Last = Full.Seconds;
        const float Truncated = std::min(S,16.f);
        const auto Halo = Fall(Truncated);
        assert(std::abs((Full.Seconds-S/15) - (Halo.Seconds-Truncated/15)) < 1.e-6f);
    }
}

int main()
{
    TestHeights();
    TestRemovals();
    TestPropagatingFront();
    TestBubbles();
    TestPhase();
}
