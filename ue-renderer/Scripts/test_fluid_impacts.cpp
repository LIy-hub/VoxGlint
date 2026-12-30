// Build with C++20. Tests exercise the production simulation, without UE or a GPU.
#include "../Source/MinecraftUEViewer/Private/BridgeFluidImpactModel.h"
#include <cassert>
#include <cstdio>
using namespace McImpact;

struct Pool
{
    double Depth = 3, Ceiling = 13;
    int Wall = 50;
    bool Unloaded = false, Wrong = false, Upper = false;
    mutable int Queries = 0;
    std::uint16_t History = 0;
    Surface operator()(int X, int, int Group, int LevelY) const
    {
        ++Queries;
        if (Unloaded || LevelY != 0 || Group != 1) return {};
        const int Edges = X == Wall ? 14 : X == Wall - 1 ? 13 : 15;
        return {.875, Depth, Ceiling, Wrong ? 2 : 1, Edges, Upper ? 0 : 1, History};
    }
};

Event Jump()
{
    return {933, {-.43, .875, .52}, {3., -9.9, .4}, {.36, 0., .31}, Source::Player, 1,
        .52, 6.1, 3., false, true, 1};
}

Frame At(double Time, double Dt)
{
    return {{2., 1., -4.}, {.32, 0., -.13}, Time, Dt, 2};
}

void Replay(int Hz, bool Shallow, bool Blocked)
{
    Pool G;
    if (Shallow) G.Depth = .29;
    if (Blocked) G.Wall = 0;
    Model M;
    Event E = Jump();
    E.Depth = G.Depth;
    std::vector<Event> Input{E, E};
    int Peak = 0, Contacts = 0, Returns = 0, Bubbles = 0, Late = 0, Clipped = 0;
    double Height = 0, LiftX = 0;
    for (int I = 0; I <= 3 * Hz; ++I)
    {
        const double Time = double(I) / Hz;
        M.Tick(G, At(Time, 1. / Hz), Input);
        if (!I) assert(M.Stats.Duplicate == 1);
        Input.clear();
        Contacts += M.Stats.Accepted;
        Returns += M.Stats.Waves;
        Clipped += M.Stats.Clipped;
        Peak = std::max(Peak, M.Stats.Bodies);
        Bubbles += M.Stats.Bubbles;
        if (Time > .50) Late += M.Stats.Sheets;
        for (const Quad& Q : M.Sheets)
        {
            for (Vec P : Q.P)
            {
                assert(!Blocked || P.X < 0.);
                Height = std::max(Height, P.Y - E.P.Y);
                LiftX += (P.Y - E.P.Y) * (P.X - E.P.X);
            }
        }
        for (const Sprite& R : M.Sprites)
        {
            assert(!Blocked || R.P.X < 0.);
            if (R.Type == Shape::Bubble) assert(R.P.Y < E.P.Y && R.P.Y > E.P.Y - G.Depth);
            if (R.Type == Shape::Drop) assert((R.P - Arc(R.Origin, R.Velocity, R.Age)).Squared() < 1.e-16);
        }
        for (const Return& W : M.Waves)
        {
            assert(W.Layer == 1 && W.Group == 1 && W.Power <= .23);
            assert(!Blocked || W.P.X < 0.);
        }
    }
    std::printf("V01 hz=%d shallow=%d wall=%d accepted=%d maxY=%.4f peakDrops=%d returns=%d clipped=%d\n",
        Hz, Shallow, Blocked, Contacts, Height, Peak, Returns, Clipped);
    assert(Contacts == 1 && Peak > 0 && Returns > 0 && Bubbles > 0 && !M.Active());
    assert(Shallow ? Late == 0 && Height < .39 : Late > 0 && Height > .48);
    assert(Blocked ? Clipped > 0 : LiftX > 0.);
}

int Falls(int Hz)
{
    Pool G;
    Model M;
    Event E = Jump();
    E.Kind = Source::Fall;
    E.Direct = false;
    E.Continuous = true;
    E.V = {0., -17., 0.};
    std::vector<Event> Input{E, E};
    int Events = 0, PeakMist = 0;
    for (int I = 1; I <= Hz * 3; ++I)
    {
        M.Tick(G, At(double(I) / Hz, 1. / Hz), Input);
        assert(M.Stats.Duplicate == 1);
        Events += M.Stats.Accepted;
        PeakMist = std::max(PeakMist, M.Stats.Mist);
    }
    Frame F = At(3., 0.);
    M.Tick(G, F, Input);
    assert(!M.Stats.Accepted && PeakMist > 0);
    const auto N = M.Sprites.size();
    M.Tick(G, F, Input);
    assert(M.Sprites.size() == N && !M.Stats.Accepted);
    F.Wet = true;
    M.Tick(G, F, Input);
    assert(!M.Stats.Mist);
    F.Dt = .02;
    F.Time += F.Dt;
    G.Unloaded = true;
    M.Tick(G, F, Input);
    assert(M.Sheets.empty() && M.Sprites.empty() && !M.Stats.Waves);
    std::printf("V04 hz=%d sourceBursts=%d peakMist=%d\n", Hz, Events, PeakMist);
    return Events;
}

void Domains()
{
    using WaterResponse::Accepts;
    assert(Accepts(1, 1, 14, 0, 0, 0, 14, false));  // non-fluid source
    assert(Accepts(1, 1, 14, 1, 0, 14, 14, true));  // upper source, lower receiver
    assert(!Accepts(1, 1, 14, 0, 0, 0, 14, true));  // incomplete waterfall source
    assert(!Accepts(1, 1, 13, 1, 0, 14, 14, true));
    assert(!Accepts(1, 1, 14, 1, 0, 13, 14, true));
    assert(!Accepts(2, 1, 14, 1, 0, 14, 14, true));
    assert(!Accepts(1, 1, 14, 2, 0, 14, 14, true));
    assert(!Accepts(1, 1, 14, 1, 2, 14, 14, true));

    Model M;
    Pool G;
    Event E = Jump();
    E.Revision = 14;
    std::vector<Event> Input{E};
    Frame F = At(0., .02);
    F.Revision = 14;
    M.Tick(G, F, Input);
    Input.clear();
    F.Time = .20;
    M.Tick(G, F, Input);
    assert(!M.Sheets.empty() && M.Active());
    G.Wrong = true;
    F.Revision = 15;
    F.Time = .22;
    M.Tick(G, F, Input);
    assert(!M.Active() && M.Sprites.empty() && M.Sheets.empty());
    G.Wrong = false;
    F.Time = .24;
    F.Revision = 16;
    E.Key++;
    Input.push_back(E);
    M.Tick(G, F, Input);
    assert(!M.Active() && M.Stats.Rejected == 1);
    F.Time = .26;
    Input[0].Revision = 16;
    // A delayed invalid publish must not consume the corrected event ID.
    M.Tick(G, F, Input);
    assert(M.Active() && M.Stats.Accepted == 1);
    F.Time = .29;
    G.Upper = true;
    M.Tick(G, F, Input);
    assert(!M.Active());
    G.Upper = false;
    F.Time = .30;
    Input[0].Key++;
    M.Tick(G, F, Input);
    assert(M.Active());
    F.Time = .32;
    F.Sheets = F.Drops = F.Mist = F.Bubbles = false;
    G.Queries = 0;
    M.Tick(G, F, Input);
    assert(!M.Active() && M.Sprites.empty() && M.Sheets.empty() && M.Waves.empty() && G.Queries == 0);
    std::puts("Domain switch, stale source/receiver, new revision, disabled zero queries passed");
}

void RecreatedSurface()
{
    Model M;
    Pool G;
    Event E = Jump();
    G.History = E.History = 37;
    std::vector<Event> Input{E};
    Frame F = At(0., .02);
    M.Tick(G, F, Input);
    assert(M.Active());
    Input.clear();
    // An unrelated edit must not restart a flight.
    ++F.Revision;
    F.Time = .20;
    M.Tick(G, F, Input);
    assert(M.Active() && !M.Sheets.empty());
    // Dry or replace and restore the same group, layer and height between ticks.
    ++G.History;
    ++F.Revision;
    for (int I = 1; I <= 100; ++I)
    {
        F.Time = .20 + I * .02;
        M.Tick(G, F, Input);
        assert(!M.Active() && M.Waves.empty() && M.Sprites.empty() && M.Sheets.empty());
    }
}

void ConnectedFilm()
{
    Event E = Jump();
    Pool G;
    // A clear, windless entry must have a continuous waterline, a flaring
    // upper edge, and consistent frame history through the 2pi seam.
    E.V.X = E.V.Z = 0.;
    for (int Tier : {1, 2, 3, 4})
    {
        Model M;
        std::vector<Event> Input{E};
        auto Step = [&](double Time)
        {
            Frame F = At(Time, .016);
            F.Tier = Tier;
            M.Tick(G, F, Input);
            Input.clear();
        };
        const Id Seed = Mix(E.Key + 391u * unsigned(E.Kind));
        const auto C = MakeCrown(E, Seed, 0., Tier, false);
        Step(0.);
        Step(.14);
        auto Earlier = M.Sheets;
        Step(.156);
        assert(M.Sheets.size() == std::size_t(C.Sides * C.Bands) && M.Sheets.size() == Earlier.size());
        double Smallest = 100., Largest = 0.;
        for (int I = 0; I < C.Sides; ++I)
        {
            const double R = (C.Base(I,.156) - E.P).Length();
            Smallest = std::min(Smallest, R);
            Largest = std::max(Largest, R);
            assert(R < (C.Rim(I,.156) - E.P).Horizontal().Length());
            constexpr double H = .000001;
            const Vec Approx = (C.Rim(I,.156+H) - C.Rim(I,.156-H)) * (.5/H);
            assert((C.Rim(I,.156,true) - Approx).Length() < 1.e-7);
            for (int B = 0; B < C.Bands; ++B)
            {
                const int K = I * C.Bands + B;
                const Quad& Q = M.Sheets[K];
                const Quad& Next = M.Sheets[((I+1)%C.Sides)*C.Bands+B];
                assert((Q.P[1]-Next.P[0]).Length()<1.e-8 && (Q.P[2]-Next.P[3]).Length()<1.e-8);
                assert(std::abs(Q.U1-Next.U0-(I+1==C.Sides ? 1. : 0.))<1.e-8);
                assert(Q.V1>Q.V0 && Q.P[2].Y>Q.P[1].Y);
                if (B) assert((Q.P[0]-M.Sheets[K-1].P[3]).Length()<1.e-8 && Q.V0==M.Sheets[K-1].V1);
                for (int J=0; J<4; ++J) assert((Earlier[K].P[J]-Q.Previous[J]).Length()<1.e-8);
            }
        }
        assert(Largest - Smallest > .04 * C.Span);
        Step(C.Life * .42);
        Vec Jets[3]{};
        for (const Sprite& R : M.Sprites)
        {
            if (R.Type != Shape::Drop) continue;
            for (int I = 0; I < 3; ++I)
                if (R.Seed == Seed + I * 73 + 909)
                    Jets[I] = (R.Origin - E.P).Horizontal().Unit();
        }
        for (int I=0; I<3; ++I)
        {
            assert(Jets[I].Squared() > .99);
            assert(Dot(Jets[I], Jets[(I+1)%3]) < .65);
        }
    }
    std::puts("V05 curved sheet, variable runout, separate jets, rim velocity and motion history passed");
}

void FallFootprint()
{
    Pool G;
    Event E = Jump();
    E.P = {.25, .875, .5};
    E.Kind = Source::Fall;
    E.HalfSpan = {0., 0., .5};
    E.Direct = false;
    E.Continuous = true;
    E.V = {0., -10., 0.};
    Model M;
    std::vector<Event> Input{E};
    bool Left = false, Right = false;
    for (int I = 1; I <= 180; ++I)
    {
        M.Tick(G, At(I/60., 1./60.), Input);
        for (const Sprite& R : M.Sprites)
        {
            if (R.Type != Shape::Bubble) continue;
            assert(Cell(R.Origin.X)==0 && Cell(R.Origin.Z)==0 && R.P.Y < E.P.Y);
            Left |= R.Origin.Z < .19;
            Right |= R.Origin.Z > .81;
        }
    }
    assert(Left && Right);
    std::puts("V06 width-stratified entrainment in the verified receiver passed");
}

void VisibleReplacements()
{
    for (const Source Kind : {Source::Player, Source::Body, Source::Fall, Source::Wake})
    {
        Pool G;
        Model M;
        Event E = Jump();
        E.Kind = Kind;
        std::vector<Event> Input{E};
        const bool Entry = Kind == Source::Player || Kind == Source::Body;
        assert(!M.Replaces(E.P, false) && !M.Replaces(E.P, true));
        M.Tick(G, At(.01, .01), Input);
        Input.clear();
        M.Tick(G, At(.18, .17), Input);
        assert(M.Replaces(E.P, false) == Entry && M.Replaces(E.P, true) == Entry);
        assert(!M.Replaces(E.P + Vec{2., 0., 0.}, false));
        assert(!M.Replaces(E.P + Vec{0., -.7, 0.}, false));
        assert(!M.Replaces(E.P + Vec{0., .5, 0.}, true));
        Frame F = At(.19, .01);
        F.Bubbles = false;
        M.Tick(G, F, Input);
        assert(!M.Replaces(E.P, true) && M.Replaces(E.P, false) == Entry);
        G.Unloaded = true;
        M.Tick(G, At(.20, .01), Input);
        assert(!M.Replaces(E.P, false) && !M.Replaces(E.P, true));
    }
    std::puts("V07 local, visible, kind-specific particle replacement passed");
}

void SubmergedEntry()
{
    Model M;
    Pool G;
    Event E = Jump();
    std::vector<Event> Input{E};
    auto Step = [&](int FrameIndex, bool Wet)
    {
        Frame F = At(FrameIndex / 60., 1./60.);
        F.Wet = Wet;
        if (Wet) F.Eye.Y = -.45;
        M.Tick(G, F, Input);
        Input.clear();
    };
    Step(0, false);
    for (int I = 1; I <= 12; ++I) Step(I, true);
    assert(M.Sheets.empty() && M.Stats.Bubbles > 0 && M.Replaces(E.P, true) && !M.Replaces(E.P, false));
    for (const Sprite& R : M.Sprites) assert(R.Type == Shape::Bubble);
    Step(13, false);
    assert(!M.Sheets.empty() && M.Replaces(E.P, false));
    int Returned = 0;
    for (int I=14; I<120; ++I)
    {
        Step(I, true);
        Returned += M.Stats.Returned;
        assert(M.Sheets.empty());
    }
    assert(Returned > 0);
    std::puts("V09 no dry air sheets through water, bubbles, resurfacing and return impulses passed");
}

void PlungeRoller()
{
    for (const Vec Along : {Vec{0,0,1}, Vec{0,0,-1}, Vec{1,0,0}, Vec{-1,0,0}})
    {
        const Vec Out{Along.Z, 0., -Along.X};
        const Vec Junction = Vec{.5, .875, .5} - Vec{.5 * std::abs(Along.X), 0., .5 * std::abs(Along.Z)}
            + Along * 25000000.;
        std::vector<Event> Input;
        for (int I = 0; I < 2; ++I)
        {
            Event E = Jump();
            E.Key += I;
            E.Kind = Source::Fall;
            E.Direct = false;
            E.Continuous = true;
            E.HalfSpan = Along * .5;
            E.V = {0., -12., 0.};
            E.P = Junction + Along * (I - .5) - Out * .25;
            Input.push_back(E);
        }
        Model M;
        Pool G;
        const auto Step = [&](double Time, double Dt, bool Wet = false)
        {
            Frame F = At(Time, Dt);
            F.Eye = Junction + Out * 2.;
            F.Wet = Wet;
            M.Tick(G, F, Input);
            std::vector<Quad> R;
            for (const Quad& Q : M.Sheets)
                if (Q.Type == Shape::Roller) R.push_back(Q);
            return R;
        };
        const auto A = Step(122.3, .02);
        const auto B = Step(122.32, .02);
        const auto C = Step(122.32, 0.);
        constexpr int PerCell = 12 * 3;
        assert(A.size() == 2 * PerCell && B.size() == A.size() && C.size() == A.size());
        double Moved = 0.;
        for (int I=0; I<2*PerCell; ++I)
        {
            for (int K=0; K<4; ++K)
            {
                Vec P = B[I].P[K];
                assert((P-C[I].P[K]).Length() < 1.e-8);
                assert((A[I].P[K]-B[I].Previous[K]).Length() < 1.e-8);
                assert(P.Y > Junction.Y && P.Y < Junction.Y + .26);
                assert(std::abs(Dot(P - Junction, Out)) < .5);
                assert(std::abs(Dot(P - Junction, Along) - (I/PerCell - .5)) <= .5);
                Moved += (P-A[I].P[K]).Length();
            }
            if (I >= 2*PerCell - 3) continue;
            const auto& L=B[I]; const auto& R=B[I+3];
            assert((L.P[1]-R.P[0]).Length() < 1.e-8 && (L.P[2]-R.P[3]).Length() < 1.e-8);
            assert(std::abs(std::remainder(L.U1-R.U0, 1.)) < 1.e-8);
        }
        assert(Moved > .01);
        assert(Step(122.34, .02, true).empty());
        G.Ceiling = 1.;
        assert(Step(122.36, .02).empty());
        G.Ceiling = 13.;
        for (auto& E : Input) E.HalfSpan = {};
        assert(Step(122.38, .02).empty());
    }
    std::puts("V08 roller seam, 25M coordinates, moving history, pause, clearance and fountain exclusion passed");
}

void ReboundJet()
{
    for (int Case : {0, 1, 2, 3, 4})
    {
        Pool G;
        Event E = Jump();
        if (Case == 1) G.Depth = E.Depth = .32;
        if (Case == 2) G.Ceiling = 1.;
        const int Tier = Case == 3 ? 1 : 2;
        Model M;
        std::vector<Event> Input{E};
        const Id Seed = Mix(E.Key + 391u * unsigned(E.Kind));
        const Crown C = MakeCrown(E, Seed, 0., Tier, false);
        const Crown J = MakeCrown(E, Seed + 678, .83 * C.Life, Tier, true);
        double Height = 0., Bead = 0.;
        for (int I = 0; I < 120; ++I)
        {
            Frame F = At(I / 120., 1. / 120.);
            F.Tier = Tier;
            F.Drops = Case != 4;
            M.Tick(G, F, Input);
            Input.clear();
            int Count = 0;
            for (const auto& Q : M.Sheets)
            {
                if (Q.Type != Shape::Jet) continue;
                ++Count;
                for (const Vec P : Q.P)
                {
                    assert(P.Y + .01 < G.Ceiling);
                    Height = std::max(Height, P.Y - E.P.Y);
                }
                // The cap closes at a subpixel radius. Its top edge
                // cannot flare like the outgoing primary film.
                assert(Q.P[2].Y > Q.P[1].Y && Q.P[3].Y > Q.P[0].Y);
                if (Q.V1 == 1.) assert((Q.P[2] - Q.P[3]).Length() < .001);
            }
            if (Count) assert(Count == J.Sides * J.Bands);
            for (const Sprite& R : M.Sprites)
                if (R.Type == Shape::Drop && R.Seed == Seed + 679)
                {
                    assert(std::abs(F.Time - R.Age - J.Born - .338 * J.Life) < 1.e-7);
                    assert((R.Velocity - J.Rim(0, .338 * J.Life, true)).Squared() < 1.e-12);
                    Bead = std::max(Bead, R.P.Y - E.P.Y);
                }
        }
        if (Case == 0 || Case == 4) assert(Height > .24 && Height < .30);
        else if (Case == 2) assert(Height < .115);
        else assert(!Height);
        if (!Case) assert(Bead > Height);
        else assert(!Bead);
    }
    std::puts("V10 rounded rebound, release velocity, shallow water, ceiling and feature gates passed");
}

int main()
{
    ReboundJet();
    VisibleReplacements();
    RecreatedSurface();
    ConnectedFilm();
    PlungeRoller();
    SubmergedEntry();
    FallFootprint();
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Domains();
    for (int Hz : {20, 30, 60, 120})
        Replay(Hz, false, false);
    Replay(60, true, false);
    Replay(60, false, true);
    assert(Falls(20) == Falls(120));
    Model M;
    Pool G;
    std::vector<Event> Input;
    for (unsigned I = 1; I <= 256; ++I)
    {
        Event E = Jump();
        E.Key = I;
        E.Kind = Source::Rain;
        E.Direct = false;
        Input.push_back(E);
    }
    Input.push_back(Jump());
    M.Tick(G, At(.01, .01), Input);
    assert(M.Stats.Started[0] == 1 && M.Stats.Limited > 0);
    Input.clear();
    M.Tick(G, At(.17, .16), Input);
    assert(M.Stats.Sheets > 0);
    G.Wrong = true;
    M.Tick(G, At(.20, .03), Input);
    assert(M.Sprites.empty() && M.Sheets.empty() && M.Waves.empty());
    G.Wrong = false;
    G.Ceiling = .90;
    Input.push_back(Jump());
    M.Tick(G, At(.001, .001), Input);
    Input.clear();
    M.Tick(G, At(.22, .219), Input);
    assert(M.Sprites.empty() && M.Sheets.empty());
    std::puts("V02 overload, topology loss, ceiling, reset passed");
}
