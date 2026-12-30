#pragma once

// Deterministic game-thread simulation. Deliberately engine independent so the
// same equations, budgets and collision code run in the standalone replay.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>
#include "BridgeFluidFallsModel.h"

namespace McImpact
{
using Id = std::uint64_t;
constexpr double Gravity = 9.81;
constexpr double Tau = 6.283185307179586;
constexpr double BinSeconds = .055;

inline double Sat(double X) { return std::clamp(X, 0., 1.); }
inline double Smooth(double X) { X = Sat(X); return X * X * (3. - 2. * X); }
inline unsigned Mix(Id N)
{
    unsigned V = unsigned(N) ^ (unsigned(N >> 32) * 0x9e3779b9u);
    V = (V ^ (V >> 16)) * 0x7feb352du;
    V = (V ^ (V >> 15)) * 0x846ca68bu;
    return V ^ (V >> 16);
}
inline double Noise(Id N) { return double(Mix(N) >> 8) / 16777216.; }

struct Vec
{
    double X = 0, Y = 0, Z = 0;
    Vec operator+(Vec B) const { return {X + B.X, Y + B.Y, Z + B.Z}; }
    Vec operator-(Vec B) const { return {X - B.X, Y - B.Y, Z - B.Z}; }
    Vec operator*(double F) const { return {X * F, Y * F, Z * F}; }
    Vec Horizontal() const { return {X, 0., Z}; }
    double Squared() const { return X * X + Y * Y + Z * Z; }
    double Length() const { return std::sqrt(Squared()); }
    Vec Unit() const { return *this * (1. / std::max(Length(), .0001)); }
};
inline double Dot(Vec A, Vec B) { return A.X * B.X + A.Y * B.Y + A.Z * B.Z; }
inline int Cell(double P) { return int(std::floor(P)); }
inline int Level(double P) { return int(std::ceil(P)) - 1; }
inline Vec Arc(Vec P, Vec V, double T) { return P + V * T - Vec{0, .5 * Gravity * T * T, 0}; }

// Response policy for the message-37 adapter, never part of the shared
// contact contract. A non-fluid source (e.g. player) has no wet domain.
namespace WaterResponse
{
    constexpr int Group = 1;
    inline bool Accepts(int Receiver, int Layer, Id Revision, int From, int FromLayer,
        Id SourceRevision, Id SnapshotRevision, bool NeedsFluidSource)
    {
        if (Receiver != Group || Layer < 0 || Layer > 1 || Revision != SnapshotRevision) return false;
        if (!From) return !NeedsFluidSource;
        return From == Group && FromLayer >= 0 && FromLayer <= 1 && SourceRevision == SnapshotRevision;
    }
}

enum class Source : unsigned char { Player, Body, Fall, Hull, Wake, Item, Rain };
enum class Shape : unsigned char { Sheet, Drop, Pixel, Bubble, Mist, Roller, Jet };
struct Event
{
    Id Key = 0;
    Vec P, V, Drift;
    Source Kind = Source::Player;
    int Group = 0;
    double Radius = 0, Power = 0, Depth = 0;
    bool Continuous = false;
    bool Direct = false;
    int Layer = 0;
    Id Revision = 0;
    // Water surface that launched this effect, independent of unrelated chunk edits.
    std::uint16_t History = 0;
    Vec HalfSpan{};
    double EntryAge = 0.;
    int Priority() const { return Direct ? 0 : int(Kind); }
};
struct Surface
{
    double Y = 0, Depth = 0, Ceiling = 0;
    int Group = 0, Open = 0, Layer = 0;
    std::uint16_t History = 0;
};
struct Frame
{
    Vec Eye, Wind;
    double Time = 0, Dt = 0;
    int Tier = 0;
    bool Wet = false, Sheets = true, Drops = true, Bubbles = true, Mist = true, Feedback = true;
    Id Revision = 0;
    bool AnyVisual() const { return Drops || (Tier > 0 && Sheets) || (Tier >= 2 && (Bubbles || (!Wet && Mist))); }
};
struct Counts
{
    int Requested = 0, Accepted = 0, Duplicate = 0, Rejected = 0, Evicted = 0, Limited = 0;
    int Sheets = 0, Bodies = 0, Pixels = 0, Bubbles = 0, Mist = 0;
    int Queries = 0, Clipped = 0, Returned = 0, Merged = 0, Waves = 0;
    std::array<int, 7> Offered{}, Started{}, Removed{};
#if defined(UE_BUILD_SHIPPING) && !UE_BUILD_SHIPPING
    // Geometry emitted after clipping and lifetime checks, before RT visibility.
    std::array<int, 7> Drawn{};
#endif
};

// A sweep is accepted only across a rectangle of mutually connected columns.
// The conservative supercover also closes diagonal cracks, narrow gaps and
// overhanging edges. Unknown cells and a different water surface are opaque.
// The sampler returns a single validated surface for the requested group/level.
template <class Grid>
bool Clear(Grid& G, const Event& E, Vec A, Vec B, double Margin, Surface& End, bool Submerged = false)
{
    const int X0 = Cell(std::min(A.X, B.X) - Margin), X1 = Cell(std::max(A.X, B.X) + Margin);
    const int Z0 = Cell(std::min(A.Z, B.Z) - Margin), Z1 = Cell(std::max(A.Z, B.Z) + Margin);
    if (X1 - X0 > 4 || Z1 - Z0 > 4) return false;
    for (int Z = Z0; Z <= Z1; ++Z)
    for (int X = X0; X <= X1; ++X)
    {
        const Surface S = G(X, Z, E.Group, Level(E.P.Y));
        const int Mask = (X > X0) | ((X < X1) << 1) | ((Z > Z0) << 2) | ((Z < Z1) << 3);
        if (!S.Group || S.Group != E.Group || std::abs(S.Y - E.P.Y) > .125 || (S.Open & Mask) != Mask)
            return false;
        if (Submerged)
        {
            if (std::min(A.Y, B.Y) - Margin < S.Y - S.Depth || std::max(A.Y, B.Y) + Margin >= S.Y)
                return false;
        }
        else if (std::max(A.Y, B.Y) + Margin >= S.Ceiling) return false;
        if (X == Cell(B.X) && Z == Cell(B.Z)) End = S;
    }
    return true;
}

struct Lobe
{
    Vec Axis;
    double Height, Spread, Ruffle, Shear;
};
struct Crown
{
    Event Hit;
    Id Seed;
    double Born, Life, Power, Span;
    int Sides;
    static constexpr int MaxSides = 64;
    Lobe Lobes[MaxSides];
    Id Hidden = 0;
    bool Rebound = false;
    double Phase = 0.;
    int Bands = 1;

    // The same rim and derivative are used for both the rendered sheet and
    // birth of each projectile. Before separation H(t) is a quadratic lift.
    Vec Rim(int I, double Age, bool Derivative = false) const
    {
        const Lobe& L = Lobes[I];
        const double T = Sat(Age / Life);
        // Disturbances grow as the sheet stretches. Keep the velocity used by
        // separating drops equal to the time derivative of the *moving* lip.
        const double F = Rebound ? .003 : .62 + T * (1.80 - .50 * T);
        const double S = Derivative ? (Rebound ? 0. : 1.80 - T) / Life : F;
        const double H = 4. * T * (1. - T);
        const double Growth = 1. + T * L.Ruffle;
        const double Lift = Derivative ? (4. * (1. - 2. * T) * Growth + H * L.Ruffle) / Life : H * Growth;
        // Neighboring sectors accelerate sideways together as they stretch.
        // Both position and analytic velocity include this shear, so a bead
        // leaving the lip does not jump to a different trajectory.
        const Vec Side{-L.Axis.Z, 0., L.Axis.X};
        const double Slide = L.Shear * Span * (Derivative ? 4. * (1. - 2. * T) / Life : H);
        const Vec Drift = Hit.V.Horizontal() * (.27 / std::max(3., Hit.V.Horizontal().Length()));
        return (Derivative ? Vec{} : Hit.P) + L.Axis * (L.Spread * S)
            + Side * Slide + Drift * (Derivative ? Span / Life : Span * T) + Vec{0., Lift * L.Height, 0.};
    }

    Vec Base(int I, double Age) const
    {
        const double T = Sat(Age / Life);
        // The upwelling follows the local runout. Ease from a compact contact
        // patch into a lobed footprint as the displaced water spreads.
        const Lobe& L = Lobes[I];
        const double Scale = Span + (.42 + .58 * T) * (L.Spread - Span);
        return Hit.P + L.Axis * ((Rebound ? .51 : .48 + .73 * T) * Scale);
    }
};

inline Crown MakeCrown(const Event& E, Id Seed, double Born, int Tier, bool Rebound)
{
    const bool Rain = E.Kind == Source::Rain;
    const bool Small = E.Kind == Source::Wake || E.Kind == Source::Item;
    const bool Hull = E.Kind == Source::Hull;
    const bool Fall = E.Kind == Source::Fall;
    const bool Low = Hull || Fall;
    const double Power = Sat(.055 * std::max(0., -E.V.Y) + .09 * E.Power + .045 * E.V.Horizontal().Length());
    const double Depth = Smooth(E.Depth / 1.35);
    // A sustained jet sheds short forward fans, not a complete entry crater
    // every time a column sheds spray. Keep its footprint inside the pool.
    const double Span = Fall ? std::clamp(.39 * E.Radius, .11, .26) * (.73 + .54 * Noise(Seed + 57)) :
        std::clamp(E.Radius, .075, 1.12) * (Rebound ? .56 : Low ? .65 : .91 + .82 * Power);
    const double Height = (Rain ? .045 : Small ? .06 + .14 * Power :
        Fall ? (.055 + .204 * Power) * (.68 + .69 * Noise(Seed + 58)) : Hull ? .11 + .19 * Power :
        (.094 + .343 * Power) * (.20 + .80 * Depth)) * (Rebound ? .64 : 1.);
    const double Life = Rain ? .12 : Small ? .21 : Rebound ? .32 : Fall ? .255 : Low ? .25 : .28 + .18 * Power;
    const int Sides = Rain ? 6 : Small ? 8 : Low ? 12 : Rebound ? 16 : Tier >= 2 ? Crown::MaxSides : 24;
    Crown C{E, Seed, Born, Life, Power, Span, Sides, {}, 0, Rebound};
    const Vec Heading = E.V.Horizontal().Unit();
    const Vec Forward = E.HalfSpan.Squared() > .01 ? Vec{E.HalfSpan.Z, 0., -E.HalfSpan.X}.Unit() :
        Vec{std::cos(Tau * Noise(Seed + 21)), 0., std::sin(Tau * Noise(Seed + 21))};
    C.Phase = Noise(Seed);
    C.Bands = Rain || Small ? 1 : Rebound ? 6 : Low || Tier < 2 ? 2 : 6;
    const double Swell = Tau * Noise(Seed + 41), Fringe = Tau * Noise(Seed + 74);
    for (int I = 0; I < Sides; ++I)
    {
        const double A = Tau * (C.Phase + double(I) / Sides);
        const Vec Axis{std::cos(A), 0., std::sin(A)};
        if (Rebound)
        {
            // The deep cavity collapses to one rounded jet. An open flared
            // lip at this scale reads as a second, very narrow crown.
            C.Lobes[I] = {Axis, Height, Span, 0., 0.};
            continue;
        }
        const double Lean = Dot(Axis, Heading);
        const double Fan = Dot(Axis, Forward);
        const double Weight = Hull ? 1. - Lean * Lean : Fall ? .34 + .76 * Sat(Fan) : 1. + .23 * Lean;
        const double Wave = std::sin(3. * A + Swell);
        const double Fine = std::sin((Sides > 16 ? 7. : 4.) * A + Fringe + .6 * Wave);
        const bool Large = !Rain && !Small && !Low && !Rebound;
        // Broad, rounded crests stay smooth at the neck. A large independent
        // short wave on the same crest would sharpen it into a needle.
        const double Branch = Large ? Smooth(.5 + .5 * std::sin(5. * A + .43 * Fine - Swell)) : .5;
        const double Crest = Large ? 1. + .118 * Wave + .283 * (Branch - .5)
                                   : 1. + .119 * Wave;
        C.Lobes[I] = {Axis, Height * Crest * Weight,
            Span * (1. + .105 * std::sin(2. * A + Fringe) + .055 * Wave + .09 * (Branch - .5)),
            Large ? (.18 - .085 * Branch) * Fine + .25 * (Branch - .5) + .038 * std::sin(9. * A + Fringe)
                  : .23 * Fine + .105 * std::cos(5. * A - Swell),
            Large ? .057 * std::sin(3. * A + Fringe) + .041 * std::cos(5. * A + Swell) : 0.};
        if (Fall && Fan < .05) C.Hidden |= Id{1} << I;
        if (Hull && std::abs(Lean) > .74) C.Hidden |= Id{1} << I;
    }
    return C;
}

// Body geometry is transported from its release point by the vertex shader.
// The CPU evaluates the same arc only to validate the sweep and water contact.
struct Particle
{
    Event Hit;
    Vec Origin, Velocity;
    double Born, Radius, Life;
    Shape Type;
    Id Seed;
    bool Primary;
    double LastAge = -1.;
};
struct Quad
{
    Vec P[4], Previous[4];
    double Opacity;
    // Continuous polar UVs on the entire crown, including the 2pi seam.
    double U0 = 0., U1 = 1., V0 = 0., V1 = 1., Age = 0.;
    bool Plunge = false;
    Shape Type = Shape::Sheet;
};
struct Sprite
{
    Vec P, Previous;
    double Radius, Opacity;
    Shape Type;
    Id Seed;
    Vec Origin{}, Velocity{};
    double Age = 0, PreviousAge = 0;
};
struct Return
{
    Vec P;
    int Group, Layer;
    double Power, At;
    Vec SourceP;
    int SourceLayer;
    std::uint16_t History, SourceHistory;
};

class Model
{
    struct Stamp { Id Key; Source Kind; double When; bool Continuous; };
    std::vector<Crown> Crowns;
    std::vector<Event> Rollers;
    std::vector<Particle> Particles;
    std::vector<Return> Pending;
    std::vector<Stamp> Seen;
    // Rebuilt only from visible graphics. A blocked entry or disabled emitter
    // must leave the matching Minecraft particles alone.
    struct Cover { Vec P; double RadiusSq; bool Bubble; };
    std::vector<Cover> Covers;

    void CoverEntry(const Event& E, bool Bubble, double Age)
    {
        if ((E.Kind != Source::Body && E.Kind != Source::Player) || E.Continuous || Covers.size() >= 32) return;
        // Detached droplets separate radially as the rim travels. Bound
        // coverage by the same short flight. Bubbles stay near the entry.
        const double Travel = Bubble ? 0. : std::min(.43, 1.31 * Age);
        const double Radius = std::clamp(.36 + 1.5 * E.Radius + Travel, .48, Bubble ? 1.12 : 1.35);
        if (!Covers.empty() && Covers.back().Bubble == Bubble && (Covers.back().P - E.P).Squared() < 1.e-8)
        {
            Covers.back().RadiusSq = std::max(Covers.back().RadiusSq, Radius * Radius);
            return;
        }
        Covers.push_back({E.P, Radius * Radius, Bubble});
    }

    std::size_t StampSlot = 0;
    double PreviousTime = -1.;

    template <class T>
    bool Allocate(std::vector<T>& List, T Value, int Limit)
    {
        // Reserve room even when the previous frame saturated the rain budget.
        if (Value.Hit.Priority() >= int(Source::Item)) Limit = Limit * 2 / 3;
        if (int(List.size()) < Limit) { List.push_back(Value); return true; }
        if (Value.Hit.Priority() < int(Source::Item))
        {
            auto Worst = std::max_element(List.begin(), List.end(), [](const T& A, const T& B)
                { return A.Hit.Priority() < B.Hit.Priority(); });
            if (Worst != List.end() && Worst->Hit.Priority() > Value.Hit.Priority())
            {
                ++Stats.Removed[int(Worst->Hit.Kind)];
                ++Stats.Evicted;
                *Worst = Value;
                return true;
            }
        }
        ++Stats.Limited;
        ++Stats.Removed[int(Value.Hit.Kind)];
        return false;
    }

    bool Duplicate(const Event& E, double Now)
    {
        // Persistent sources can be repeated by several producers in a
        // single tick, but remain eligible for their next scheduled burst.
        for (Stamp& S : Seen)
        {
            if (S.Key != E.Key || S.Kind != E.Kind || S.Continuous != E.Continuous) continue;
            if (E.Continuous ? Now == S.When : Now - S.When < 2.) return true;
            S.When = Now;
            return false;
        }
        const Stamp S{E.Key, E.Kind, Now, E.Continuous};
        if (Seen.size() < 768) Seen.push_back(S);
        else { Seen[StampSlot] = S; StampSlot = (StampSlot + 1) % Seen.size(); }
        return false;
    }

    void Accumulate(Vec At, const Surface& S, double Power, double Now, const Event& Origin)
    {
        ++Stats.Returned;
        // Keep the first real contact rather than averaging a point into a wall.
        for (Return& R : Pending)
        {
            if (std::abs(Now - R.At) >= BinSeconds || R.Group != S.Group || R.Layer != S.Layer ||
                Cell(R.P.X) != Cell(At.X) || Cell(R.P.Z) != Cell(At.Z) ||
                R.P.Y != S.Y || (R.P - At).Squared() > .16) continue;
            R.Power = std::min(.23, R.Power + Power);
            ++Stats.Merged;
            return;
        }
        if (Pending.size() >= 32) { ++Stats.Limited; return; }
        Pending.push_back({At, S.Group, S.Layer, Power, Now, Origin.P, Origin.Layer, S.History, Origin.History});
    }

    template <class Grid>
    void Emit(Grid& G, const Frame& F, Event E, Id Seed, double Born)
    {
        const int T = F.Tier;
        const bool Rain = E.Kind == Source::Rain;
        const bool Fall = E.Kind == Source::Fall;
        const bool Entry = E.Kind == Source::Player || E.Kind == Source::Body;
        const bool Major = Entry && (E.V.Y < -3. || E.Power > 2.);
        const int SheetLimit = 8 + 6 * T, ParticleLimit = 64 + 80 * T;
        const Vec Centre = E.P;
        const Vec Out = Vec{E.HalfSpan.Z, 0., -E.HalfSpan.X} * 2.;
        if (Fall)
        {
            // Preserve the source cell and its history. A continuous fall
            // strikes along a line, with each shed lobe at its own position.
            E.P = Centre + E.HalfSpan * (1.86 * Noise(Seed + 201) - .93)
                + Out * (-.118 + .125 * Noise(Seed + 202));
        }
        const Crown C = MakeCrown(E, Seed, Born, T, false);
        const bool VisibleSheet = F.Sheets && T > 0 && (!Rain || T >= 2);
        if (VisibleSheet && !Allocate(Crowns, C, SheetLimit)) return;
        if (VisibleSheet && Major && T >= 2 && E.Depth > 1.45 && C.Power > .65)
        {
            const Crown Jet = MakeCrown(E, Seed + 678, Born + C.Life * .83, T, true);
            if (Allocate(Crowns, Jet, SheetLimit) && F.Drops)
            {
                // Release inside the rounded tip, with its instantaneous
                // velocity. It pinches free as the column decelerates.
                const double Age = .338 * Jet.Life;
                const double Radius = std::clamp(.13 * Jet.Span, .012, .036);
                const Vec P = Jet.Rim(0, Age) - Vec{0., .86 * Radius, 0.};
                Surface S;
                if (Clear(G, E, E.P, P, 1.7 * Radius, S) && P.Y >= S.Y)
                    Allocate(Particles, {E, P, Jet.Rim(0, Age, true), Jet.Born + Age, Radius,
                        1.65, Shape::Drop, Seed + 679, true}, ParticleLimit);
            }
        }
        ++Stats.Accepted;
        ++Stats.Started[int(E.Kind)];

        if (F.Drops)
        {
            const int Bodies = Rain || T == 0 ? 0 : Major ? 5 + 5 * T : Fall ? 4 : 2;
            const int Pixels = Rain ? 1 : Major ? 9 + 11 * T : Fall ? 5 + 2 * T : 2 + T;
            for (int I = 0; I < Bodies + Pixels; ++I)
            {
                const Id Key = Seed + I * 73 + 909;
                const bool Body = I < Bodies, Primary = Major && I < 3;
                // Select separate sectors for the leading drops, even on a
                // finely tessellated rim. Fine spray can emerge between them.
                const int Sector = Primary ? I * C.Sides / 3 : I * 7;
                const int Initial = (int(Mix(Seed) % unsigned(C.Sides)) + Sector) % C.Sides;
                int L = Initial;
                if (Primary)
                {
                    const int Offset = C.Sides / 12;
                    for (int K = -Offset; K <= Offset; ++K)
                    {
                        const int J = (Initial + C.Sides + K) % C.Sides;
                        if (C.Rim(J, C.Life * .36).Y > C.Rim(L, C.Life * .36).Y) L = J;
                    }
                }
                if (C.Hidden & (Id{1} << L)) continue;
                const double Release = Major ? (Primary ? .218 : Body ? .282 : .325) : Body ? .235 : .17;
                const double Age = VisibleSheet ? C.Life * (Release + (Primary ? .163 : .285) * Noise(Key)) : 0.;
                const Vec P = VisibleSheet ? C.Rim(L, Age) : E.P + Vec{0., .025, 0.};
                const Vec Tangent = C.Rim(L, Age, true);
                const Vec Eject = C.Lobes[L].Axis * (.3 + Noise(Key + 3)) + Vec{0., .5 + Noise(Key + 1), 0.};
                const Vec V = Tangent * (VisibleSheet ? .71 : .32) + Eject * (Rain ? .22 : .30 + C.Power)
                    + Out * (.19 + .67 * Noise(Key + 25));
                const double Radius = (Primary ? .022 : Body ? (Fall ? .017 : .013) : Rain ? .008 : .0085)
                    * (.57 + .71 * Noise(Key + 2));
                Surface S;
                if (!Clear(G, E, E.P, P, Radius * 1.7, S) || P.Y < S.Y)
                {
                    ++Stats.Clipped;
                    continue;
                }
                const double Life = Body ? 1.65 : Rain ? .12 : .26 + .14 * Noise(Key + 4);
                if (!Allocate(Particles, {E, P, V, Born + Age, Radius, Life,
                    Body ? Shape::Drop : Shape::Pixel, Key, Primary}, ParticleLimit)) break;
            }
        }
        if (T >= 2 && F.Bubbles && (Fall || Major) && E.Depth > .20)
        {
            const int N = Fall ? 3 : 4 + 3 * T;
            for (int I = 0; I < N; ++I)
            {
                const Id Key = Seed + I * 61 + 278;
                const Vec Axis = C.Lobes[I % C.Sides].Axis;
                const double Across = 2. * (I + Noise(Key)) / N - 1.;
                const Vec O = (Fall ? Centre + E.HalfSpan * Across + Out * (.30 * Noise(Key + 6) - .075)
                    : E.P + Axis * (.41 * C.Span * Noise(Key))) - Vec{0., .075, 0.};
                const Vec V = E.Drift * .55 + Axis * (.05 + .26 * Noise(Key + 3))
                    + Out * (.08 + .25 * Noise(Key + 8));
                const double Size = Noise(Key + 2);
                if (!Allocate(Particles, {E, O, V, Born + (I == 0 && Major ? 0. : .15 * Noise(Key + 1)), .009 + .023 * Size * Size,
                    2.4, Shape::Bubble, Key, false}, ParticleLimit)) break;
            }
        }
        if (T >= 2 && F.Mist && Fall && !F.Wet)
        {
            // Strength alone cannot distinguish a step from a long waterfall.
            const double Plume = Smooth((-E.V.Y - 5.) / 9.) * std::sqrt(Sat(E.Power));
            if (Plume > .05)
            {
                const Vec O = E.P + Out * .10 + Vec{0., .165 + .14 * Noise(Seed + 43), 0.};
                const Vec V = F.Wind * .11 + C.Lobes[0].Axis * .16 + Out * .34 +
                    Vec{0., .22 + .38 * Plume + .22 * Noise(Seed + 65), 0.};
                Allocate(Particles, {E, O, V, Born, .29 + .32 * Plume,
                    .95 + .24 * Noise(Seed), Shape::Mist, Seed, false}, ParticleLimit);
            }
        }
    }

    static constexpr int RollerColumns = 12;

    // A continuous fall rolls a low ridge of aerated water back into the
    // receiver. Its four rows stay inside that one validated cell, and its
    // end sections depend solely on world position and simulation time.
    void DrawRoller(const Frame& F, const Event& E)
    {
        const Vec Across = E.HalfSpan * 2.;
        const Vec Out{Across.Z, 0., -Across.X};
        const Vec Axis{std::abs(Across.X), 0., std::abs(Across.Z)};
        const double Mid = Dot(Axis, E.P);
        const double Sign = Dot(Across, Axis);
        const double Fade = Smooth((-E.V.Y - 4.5) * .21) * Smooth(E.Power * 1.4)
            * Smooth((28. - (E.P - F.Eye).Length()) * .1);
        if (Fade < .01) return;
        const double Scroll = std::fmod(5.47 * F.Time, Tau);
        const double Prev = F.Time > PreviousTime && F.Time - PreviousTime < .25 ? PreviousTime : F.Time;
        constexpr int Columns = RollerColumns;
        struct Profile { Vec P[4]; };
        const auto CrossSection = [&](double X, double Time) -> Profile
        {
            const double U = Mid + X * Sign;
            const auto Phase = BridgeFluidFalls::Water::PlungePhase(U, Time);
            // Same impulse phases as McShallowWaterRipple.usf, plus a
            // faster overturning ripple carried along the foaming crest.
            const double Large = std::sin(Phase.A + .51 * std::sin(Phase.B));
            const double Small = std::cos(Phase.B - .84 * std::sin(Phase.A));
            const double Jet = .63 * Large + .37 * Small;
            const double Roll = std::sin(2. * Phase.B + Large);
            const Vec Lip = E.P + Across * X - Out * .25;
            const double Reach = .47 + .142 * Jet + .063 * Small;
            const double Peak = .094 + .037 * Jet + .021 * Roll;
            return {{
                Lip + Out * .008 + Vec{0., .059 + .019 * Small + .014 * Roll, 0.},
                Lip + Out * (.29 * Reach) + Vec{0., Peak, 0.},
                Lip + Out * (.58 * Reach) + Vec{0., .62 * Peak + .016 * Small, 0.},
                Lip + Out * Reach + Vec{0., .004, 0.}
            }};
        };
        // Centers are half-integral. Fold a whole strip together so a
        // modulo seam cannot cross the interior of a rendered quad.
        const double BaseU = std::fmod(Mid, 32.);
        Profile Left = CrossSection(-.5, F.Time), OldLeft = CrossSection(-.5, Prev);
        for (int I = 0; I < Columns; ++I)
        {
            const double X = double(I + 1) / Columns - .5;
            const Profile Right = CrossSection(X, F.Time), OldRight = CrossSection(X, Prev);
            const double U1 = (BaseU + X * Sign) / 32.;
            for (int K = 0; K < 3; ++K)
            {
                Sheets.push_back({{Left.P[K], Right.P[K], Right.P[K+1], Left.P[K+1]},
                    {OldLeft.P[K], OldRight.P[K], OldRight.P[K+1], OldLeft.P[K+1]},
                    Fade, U1 - Sign / (32. * Columns), U1, K / 3., (K+1) / 3., Scroll, false, Shape::Roller});
                ++Stats.Sheets;
#if defined(UE_BUILD_SHIPPING) && !UE_BUILD_SHIPPING
                ++Stats.Drawn[int(Source::Fall)];
#endif
            }
            Left = Right;
            OldLeft = OldRight;
        }
    }

    template <class Grid>
    bool DrawCrown(Grid& G, const Frame& F, Crown& C)
    {
        const double A = F.Time - C.Born;
        if (!F.Sheets || F.Tier < 1 || A >= C.Life) return false;
        // The air sheet is drawn after single-layer water and cannot be
        // refracted through it. Keep the live crown for resurfacing. Projectiles,
        // entrained bubbles and return impulses advance independently.
        if (A <= 0. || (F.Wet && F.Eye.Y <= C.Hit.P.Y)) return true;
        const double T = A / C.Life;
        const double Prev = PreviousTime <= C.Born ? A : PreviousTime - C.Born;
        const auto Start = Sheets.size();
        const bool Entry = C.Hit.Kind == Source::Body || C.Hit.Kind == Source::Player;
        const double Fade = Smooth(T * 8.) * Smooth(Entry ? (.885 - T) * 2.72 : (1. - T) * 3.4);
        if (Fade <= 0.) return false;
        // Radial expansion lags the lift until the upper edge turns out.
        // Every row lies inside the foot/lip envelope checked below. Share
        // meridians, including their previous positions, between sectors.
        struct Meridian { Vec Foot, Lip, OldFoot, OldLip; };
        Meridian Ring[Crown::MaxSides];
        Id Blocked = 0;
        for (int I = 0; I < C.Sides; ++I)
        {
            Meridian& M = Ring[I];
            M = {C.Base(I, A), C.Rim(I, A), C.Base(I, Prev), C.Rim(I, Prev)};
            Surface S;
            if (!Clear(G, C.Hit, C.Hit.P, M.Foot, .01, S))
            {
                Blocked |= Id{1} << I;
                continue;
            }
            M.Foot.Y = M.OldFoot.Y = S.Y - .015;
            if (!Clear(G, C.Hit, C.Hit.P, M.Lip, .01, S) || M.Lip.Y <= S.Y)
                Blocked |= Id{1} << I;
        }
        // Concentrate the last two rows at the rolling edge of a tall film.
        // Coarse profiles use the same endpoints. No overshoot outside the
        // tested footprint, including the interpolated previous frame.
        constexpr double Rise[]  = {0., .28, .54, .75, .881, .959, 1.};
        constexpr double Flare[] = {0., .12, .29, .52, .785, .913, 1.};
        constexpr double ShortRise[]  = {0., .64, 1.};
        constexpr double ShortFlare[] = {0., .38, 1.};
        constexpr double JetRise[] = {0., .15, .43, .66, .82, .949, 1.};
        constexpr double Neck[] = {0., .37, .61, .69, .63, .75, 1.};
        const bool Short = C.Bands <= 2;
        const double* Heights = C.Rebound ? JetRise : Short ? ShortRise : Rise;
        const double* Widths = C.Rebound ? Neck : Short ? ShortFlare : Flare;
        const int Step = C.Bands == 1 ? 2 : 1;
        const auto Point = [](Vec Foot, Vec Lip, double Height, double Width)
        {
            const Vec D = Lip - Foot;
            return Foot + Vec{D.X * Width, D.Y * Height, D.Z * Width};
        };
        for (int I = 0; I < C.Sides; ++I)
        {
            if (C.Hidden & (Id{1} << I)) continue;
            const int J = (I + 1) % C.Sides;
            const Meridian& L = Ring[I];
            const Meridian& R = Ring[J];
            Surface S;
            const Vec Lo{std::min({L.Foot.X, L.Lip.X, R.Foot.X, R.Lip.X}), std::max(L.Lip.Y, R.Lip.Y),
                std::min({L.Foot.Z, L.Lip.Z, R.Foot.Z, R.Lip.Z})};
            const Vec Hi{std::max({L.Foot.X, L.Lip.X, R.Foot.X, R.Lip.X}), Lo.Y,
                std::max({L.Foot.Z, L.Lip.Z, R.Foot.Z, R.Lip.Z})};
            if ((Blocked & ((Id{1} << I) | (Id{1} << J))) || !Clear(G, C.Hit, Lo, Hi, .01, S))
            {
                ++Stats.Clipped;
                C.Hidden |= Id{1} << I;
                continue;
            }
            Vec Left = L.Foot, Right = R.Foot, OldLeft = L.OldFoot, OldRight = R.OldFoot;
            for (int K = 1; K <= C.Bands; ++K)
            {
                const int Row = K * Step;
                const double H = Heights[Row], W = Widths[Row];
                const Vec NextLeft = Point(L.Foot, L.Lip, H, W), NextRight = Point(R.Foot, R.Lip, H, W);
                const Vec OldNextLeft = Point(L.OldFoot, L.OldLip, H, W), OldNextRight = Point(R.OldFoot, R.OldLip, H, W);
                Sheets.push_back({{Left, Right, NextRight, NextLeft}, {OldLeft, OldRight, OldNextRight, OldNextLeft},
                    Fade, C.Phase + double(I) / C.Sides, C.Phase + double(I + 1) / C.Sides,
                    Heights[Row - Step], H, T, C.Hit.Kind == Source::Fall,
                    C.Rebound ? Shape::Jet : Shape::Sheet});
                Left = NextLeft; Right = NextRight; OldLeft = OldNextLeft; OldRight = OldNextRight;
                ++Stats.Sheets;
#if defined(UE_BUILD_SHIPPING) && !UE_BUILD_SHIPPING
                ++Stats.Drawn[int(C.Hit.Kind)];
#endif
            }
        }
        if (Sheets.size() != Start && Fade > .01) CoverEntry(C.Hit, false, A);
        return true;
    }

    template <class Grid>
    bool DrawParticle(Grid& G, const Frame& F, Particle& R)
    {
        const bool Bubble = R.Type == Shape::Bubble, Fog = R.Type == Shape::Mist;
        if (Bubble ? !F.Bubbles : Fog ? (!F.Mist || F.Wet) : !F.Drops) return false;
        const double A = F.Time - R.Born;
        if (A < 0.) return true;
        if (A > R.Life + .25) return false;
        const bool Fresh = R.LastAge < 0.;
        const double Prev = std::max(R.LastAge, 0.);
        const double T = Sat(A / R.Life);
        Surface S;
        if (Fresh && !Clear(G, R.Hit, R.Hit.P, R.Origin, R.Radius, S))
        {
            ++Stats.Clipped;
            return false;
        }
        double Radius = R.Radius, Fade = Smooth((1. - T) * 3.6);
        Vec P, Old;
        if (Bubble || Fog)
        {
            if (T >= 1.) return false;
            // Entrained bubbles reverse direction once and pop at their own surface.
            const auto Position = [&](double Age)
            {
                Vec At = R.Origin + R.Velocity * Age;
                if (Bubble)
                {
                    const double Speed = Sat(-R.Hit.V.Y / 15.);
                    const double Dive = std::min(R.Hit.Depth - .14, .24 + (.37 + .77 * Speed) * Noise(R.Seed + 5));
                    const double Rise = .36 + 8. * R.Radius + .14 * Noise(R.Seed + 7);
                    At.Y += Rise * Age - Dive * (1. - std::exp(-6. * Age));
                    const double Curl = .038 * (1. - std::exp(-4. * Age));
                    const double Angle = Age * 7.5 + Tau * Noise(R.Seed + 4);
                    At.X += Curl * std::sin(Angle);
                    At.Z += Curl * std::cos(Angle);
                }
                return At;
            };
            P = Position(A);
            Old = Position(Prev);
            if (Fog) Radius *= .40 + .95 * T;
            if (!Clear(G, R.Hit, Old, P, Radius, S, Bubble) || (Fog && P.Y - Radius < S.Y))
            {
                ++Stats.Clipped;
                return false;
            }
            Fade *= Smooth(T * 8.) * (Bubble ? .78 : .36);
        }
        else
        {
            const double End = std::min(A, R.Life);
            const int Steps = std::max(1, int(std::ceil((End - Prev) * 20.)));
            if (Steps > 12) { ++Stats.Limited; return false; }
            P = Old = Arc(R.Origin, R.Velocity, Prev);
            for (int I = 1; I <= Steps; ++I)
            {
                const double Age = Prev + (End - Prev) * I / Steps;
                const Vec Next = Arc(R.Origin, R.Velocity, Age);
                // Include sagitta of the parabolic arc (<= 0.0031m per segment).
                if (!Clear(G, R.Hit, P, Next, Radius * 1.8 + .0032, S))
                {
                    ++Stats.Clipped;
                    return false;
                }
                if (Next.Y <= S.Y)
                {
                    if (R.Type == Shape::Drop && F.Feedback && P.Y > S.Y)
                    {
                        const double Disc = R.Velocity.Y * R.Velocity.Y + 2. * Gravity * (R.Origin.Y - S.Y);
                        if (Disc > 0.)
                        {
                            const double HitAge = (R.Velocity.Y + std::sqrt(Disc)) / Gravity;
                            Vec At = Arc(R.Origin, R.Velocity, HitAge);
                            At.Y = S.Y;
                            if (HitAge <= Age + .00001 && HitAge >= Prev)
                            {
                                const Surface Receiver = G(Cell(At.X), Cell(At.Z), R.Hit.Group, Level(At.Y));
                                if (Receiver.Group == S.Group && Receiver.Y == S.Y)
                                    Accumulate(At, Receiver, R.Primary ? .12 : .055, R.Born + HitAge, R.Hit);
                            }
                        }
                    }
                    return false;
                }
                P = Next;
            }
            if (T >= 1.) return false;
        }
        R.LastAge = A;
        if (F.Wet && !Bubble && F.Eye.Y <= R.Hit.P.Y) return true;
        const double D = (P - F.Eye).Length();
        const double Range = Fog ? 44. : R.Primary ? 34. : R.Type == Shape::Pixel ? 11. : 21.;
        Fade *= Smooth((Range - D) / (.3 * Range)) * Smooth((D - .18 - Radius) * 3.);
        if (Fade <= .002) return true;
#if defined(UE_BUILD_SHIPPING) && !UE_BUILD_SHIPPING
        ++Stats.Drawn[int(R.Hit.Kind)];
#endif
        if (Bubble) ++Stats.Bubbles;
        else if (Fog) ++Stats.Mist;
        else if (R.Type == Shape::Drop) ++Stats.Bodies;
        else ++Stats.Pixels;
        if (!Fog && A < .95 && Fade > .01) CoverEntry(R.Hit, Bubble, A);
        Sprites.push_back({P, Fresh ? P : Old, Radius, Fade, R.Type, R.Seed,
            R.Origin, R.Velocity, A, Fresh ? A : Prev});
        return true;
    }

public:
    Counts Stats;
    std::vector<Quad> Sheets;
    std::vector<Sprite> Sprites;
    std::vector<Return> Waves;
    bool Replaces(Vec P, bool Bubble) const
    {
        for (const auto& C : Covers)
        {
            if (C.Bubble != Bubble) continue;
            const Vec D = P - C.P;
            if (D.Y >= (Bubble ? -1.5 : -.18) && D.Y <= (Bubble ? .16 : 1.15)
                && D.Horizontal().Squared() <= C.RadiusSq) return true;
        }
        return false;
    }

    bool Active() const { return !Rollers.empty() || !Crowns.empty() || !Particles.empty() || !Pending.empty(); }

    template <class Grid>
    void Tick(Grid& G, const Frame& F, std::vector<Event>& Input)
    {
        if (F.Time < PreviousTime || !F.AnyVisual()) *this = {};
        if (!F.AnyVisual()) return;
        Stats = {};
        Sheets.clear();
        Sprites.clear();
        Covers.clear();
        Waves.clear();
        if (!F.Feedback) Pending.clear();
        else std::erase_if(Pending, [&](const Return& R)
        {
            const Surface S = G(Cell(R.P.X), Cell(R.P.Z), R.Group, Level(R.P.Y));
            const Surface Origin = G(Cell(R.SourceP.X), Cell(R.SourceP.Z), R.Group, Level(R.SourceP.Y));
            const bool Stale = Origin.History != R.SourceHistory || S.History != R.History ||
                Origin.Group != R.Group || Origin.Y != R.SourceP.Y || Origin.Layer != R.SourceLayer ||
                S.Group != R.Group || S.Y != R.P.Y || S.Layer != R.Layer;
            if (Stale) ++Stats.Rejected;
            return Stale;
        });
        const bool Advancing = F.Dt > 0. && F.Time > PreviousTime;
        const auto Valid = [&](const Event& E)
        {
            const Surface S = G(Cell(E.P.X), Cell(E.P.Z), E.Group, Level(E.P.Y));
            return E.Group && S.Group == E.Group && S.Layer == E.Layer && S.History == E.History &&
                std::abs(E.P.Y - S.Y) <= .016 && S.Ceiling > S.Y + .04;
        };
        const bool ResolveRollers = F.Sheets && !F.Wet && F.Tier >= 2;
        if (Advancing || !ResolveRollers) Rollers.clear();
        if (Advancing)
        {
            std::sort(Input.begin(), Input.end(), [&](const Event& A, const Event& B)
            {
                if (A.Priority() != B.Priority()) return A.Priority() < B.Priority();
                const double DA = (A.P - F.Eye).Squared(), DB = (B.P - F.Eye).Squared();
                return DA != DB ? DA < DB : A.Key < B.Key;
            });
            for (const Event& E : Input)
            {
                ++Stats.Requested;
                ++Stats.Offered[int(E.Kind)];
                const double D = (E.P - F.Eye).Squared();
                if (E.Revision != F.Revision || D > (E.Kind == Source::Rain ? 144. : 2304.) || !Valid(E))
                {
                    ++Stats.Rejected;
                    continue;
                }
                if (Duplicate(E, F.Time))
                {
                    ++Stats.Duplicate;
                    continue;
                }
                // Only cardinal line receivers can support an attached roller.
                // A point fountain or a crossing jet has no known impact face.
                if (ResolveRollers && E.Continuous && E.Kind == Source::Fall && D < 28. * 28. &&
                    E.V.Y < -4.5 && Rollers.size() < (F.Tier >= 3 ? 24u : 16u) &&
                    E.HalfSpan.Squared() == .25 && E.HalfSpan.Y == 0. && E.HalfSpan.X * E.HalfSpan.Z == 0.)
                {
                    const Vec Out{2. * E.HalfSpan.Z, 0., -2. * E.HalfSpan.X};
                    const Vec Center = E.P + Out * .25;
                    if (Center.X == Cell(E.P.X) + .5 && Center.Z == Cell(E.P.Z) + .5)
                        Rollers.push_back(E);
                }
                const Id Seed = Mix(E.Key + 391u * unsigned(E.Kind));
                if (!E.Continuous) Emit(G, F, E, Seed, F.Time - std::clamp(E.EntryAge, 0., .05));
                else
                {
                    // Time lattice rather than spawning per Tick. A phase per
                    // source prevents a wide waterfall pulsing in lockstep.
                    const double Rate = E.Kind == Source::Fall ? 4.5 : E.Kind == Source::Hull ? 7. : 4.;
                    const double Phase = Noise(Seed + 47);
                    const double Slot = std::floor(F.Time * Rate + Phase);
                    const double At = (Slot - Phase) / Rate;
                    if (At > std::max(F.Time - std::min(.2, F.Dt), PreviousTime) - 1e-7 && At > PreviousTime + 1e-7)
                        Emit(G, F, E, Seed + Id(Slot) * 1237, At);
                }
            }
        }
        for (const Event& E : Rollers)
        {
            const Surface S = G(Cell(E.P.X), Cell(E.P.Z), E.Group, Level(E.P.Y));
            if (E.Revision == F.Revision && S.Group == E.Group && S.Layer == E.Layer &&
                S.History == E.History && S.Y == E.P.Y && S.Ceiling > E.P.Y + .26)
                DrawRoller(F, E);
        }
        std::erase_if(Crowns, [&](Crown& C) { return !Valid(C.Hit) || !DrawCrown(G, F, C); });
        std::erase_if(Particles, [&](Particle& P)
        {
            // Already released droplets can finish a flight after the source
            // shuts off. Unknown or newly blocked receivers still stop them.
            return !Valid(P.Hit) || !DrawParticle(G, F, P);
        });
        if (Advancing)
        {
            std::erase_if(Pending, [&](const Return& R)
            {
                if (F.Time < R.At + BinSeconds) return false;
                if (Stats.Waves < 8)
                {
                    Waves.push_back(R);
                    ++Stats.Waves;
                }
                else ++Stats.Rejected;
                return true;
            });
        }
        PreviousTime = F.Time;
    }
};
} // namespace McImpact
