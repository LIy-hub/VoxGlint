#pragma once

// Host-independent game-thread model. Coordinates are MC blocks, time is in game seconds.
// Keep double world positions: at the world border a float already rounds away a whole block.
#include "BridgeFluidEnvironment.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace BridgeHabitat
{
using namespace BridgeFluid::Environment;
struct FWaterAdapter
{
    static constexpr std::uint16_t Group = 1;
    static bool Accept(std::uint16_t Id) { return Id == Group; }
    // A non-fluid hit has no source group. A fluid transfer needs two independently
    // validated domains, even when both happen to occupy the same X,Z coordinate.
    static bool CurrentContact(std::uint64_t Frame, std::uint16_t GroupId, int Layer, std::uint64_t Revision,
        std::uint16_t SourceGroup, int SourceLayer, std::uint64_t SourceRevision)
    {
        return Frame && Frame == Revision && Accept(GroupId) && Layer >= 0 && Layer < 2 &&
            (!SourceGroup || (SourceGroup == GroupId && SourceLayer >= 0 && SourceLayer < 2 && SourceRevision == Frame));
    }
    static bool Requested(bool Master, int Tier, float Optics, bool Ice, bool Floats, bool Sediment, bool Mist)
    {
        return Master && Tier > 0 && (Optics > 0 || Ice || Floats || (Tier >= 2 && (Sediment || Mist)));
    }
};
constexpr int Width = 48, Plane = Width * Width, Cells = 2 * Plane;
constexpr int MaxFloats = 96, MaxHulls = 16;
constexpr int DX[4] = {-1,1,0,0}, DZ[4] = {0,0,-1,1};
enum class EKind : std::uint8_t { Ice, Leaf, Petal, Bark, Litter, Snowflake };
struct FTile
{
    std::array<Word,512> Data{};
    bool Decode(const std::uint8_t* Bytes, int Size, int& GridBytes)
    {
        if (Size < 6) return false;
        auto Short = [](const std::uint8_t* P) { return int(P[0]) * 256 + int(P[1]); };
        GridBytes = Short(Bytes);
        const int Runs = Short(Bytes+4);
        if (Short(Bytes+2) != 1 || GridBytes < 1036 || GridBytes > 4632 || Runs < 1 || Runs > 512 ||
            Size != 6 + GridBytes + 8*Runs) return false;
        Data.fill(0);
        int End = 0;
        for (const std::uint8_t* P = Bytes + 6 + GridBytes; P < Bytes + Size; P += 8)
        {
            const int Start = Short(P), Len = Short(P+2);
            const Word V = (Word(Short(P+4)) << 16) | Word(Short(P+6));
            if (!Len || Start < End || Start + Len > 512 || !(V & Valid) || V >= (Valid << 1) ||
                ((V & Cover) ? V != (Cover | Valid) : !(V & Free)) ||
                (V & 7) > Coral || ((V >> 11) & 7) > 5 ||
                ((V & (Rain|Snow)) && (!(V & Sky) || (V & (Rain|Snow)) == (Rain|Snow)))) return false;
            End = Start + Len;
            std::fill(Data.begin()+Start, Data.begin()+End, V);
        }
        return true;
    }
};

inline float Saturate(float V) { return std::clamp(V,0.f,1.f); }
inline Word Scramble(Word V)
{
    V = (V ^ (V >> 16)) * 0x7feb352du;
    V = (V ^ (V >> 15)) * 0x846ca68bu;
    return V ^ (V >> 16);
}
inline float Unit(Word V) { return float(Scramble(V) >> 8) / 16777216.f; }

struct FSite : FObservation
{
    int H64 = 0; // relative to dimension minimum
    float Depth = 0;
    std::uint8_t Preset = 0, Open = 0;
    std::array<std::uint8_t,4> Corners{};
    bool bAllowGeometry = false;
    // F4.5 assigns a new value after a dry or incompatible interval. Terrain
    // revisions alone cannot detect a complete swap between two model ticks.
    std::uint16_t History = 0;
    bool Active() const
    {
        return FWaterAdapter::Accept(Group) && Token && (Source & (Valid|Free)) == (Valid|Free) && H64 > 0;
    }
    int Level() const { return (H64-1) / 64; }
    float Height(float X, float Z) const
    {
        if (!(Corners[0] | Corners[1] | Corners[2] | Corners[3])) return float(H64) / 64;
        // MC uses the NW-SE diagonal; use the same triangles rather than a bilinear surface.
        return float(Level()) + (Corners[0] + (X >= Z
            ? X * (Corners[1]-Corners[0]) + Z * (Corners[3]-Corners[1])
            : Z * (Corners[2]-Corners[0]) + X * (Corners[3]-Corners[2]))) / 64;
    }
};
struct FCell : FSite
{
    std::array<int,4> To{-1,-1,-1,-1};
    float Ice = 0, Fetch = 0, Optic = 0, Silt = 0, Delta = 0;
    float VX = 0, VZ = 0;
    std::uint8_t EdgeCode = 0;
};
struct FFloat
{
    double X = 0, Z = 0;
    int At = -1;
    // Per-fragment interpolation must not change the cell-centre velocity
    // used by sediment, ice emission or another fragment in the same cell.
    int FlowAt = -1;
    float FlowX = 0, FlowZ = 0;
    float VX = 0, VZ = 0, Angle = 0, Spin = 0, Radius = 0, Age = 0, Life = 0;
    Word Seed = 0;
    EKind Kind = EKind::Leaf;
#if defined(UE_BUILD_SHIPPING) && !UE_BUILD_SHIPPING
    int AuditPushes = 0;
#endif
};
struct FHull
{
    double X, Z;
    int At;
    float Radius, VX, VZ;
};
struct FWeather : FClimate
{
    bool bIce = true, bDebris = true, bSilt = true;
    int Limit = MaxFloats;
};
struct FCounts
{
    int Born = 0, Removed = 0, Blocked = 0, Pushed = 0, Rejected = 0, Injections = 0, Rebuilds = 0;
};

struct FModel
{
    std::array<FCell, Cells> Grid{};
    std::array<int, Cells> Wet{}, Sources{}, Queue{};
    std::array<FFloat, MaxFloats> Floats{};
    std::array<FHull, MaxHulls> Hulls{};
    int X0 = 0, Z0 = 0, WetCount = 0, SourceCount = 0, FloatCount = 0, HullCount = 0;
    int ClimateBandX = 0, ClimateBandZ = 0;
    Word Scene = 0, Epoch = 0;
    float SpawnClock = 0;
    FCounts Counts;
    bool bHasSilt = false;

    int X(int I) const { return X0 + I % Width; }
    int Z(int I) const { return Z0 + (I % Plane) / Width; }
    int Address(int WX, int WZ, int Layer) const
    {
        WX -= X0; WZ -= Z0;
        return WX < 0 || WZ < 0 || WX >= Width || WZ >= Width || Layer < 0 || Layer > 1
            ? -1 : Layer * Plane + WZ*Width + WX;
    }
    int Find(int WX, int WZ, int Level) const
    {
        for (int Layer = 0; Layer < 2; ++Layer)
        {
            int I = Address(WX,WZ,Layer);
            if (I >= 0 && Grid[I].Active() && Grid[I].Level() == Level) return I;
        }
        return -1;
    }
    void Remove(int I)
    {
        Floats[I] = Floats[--FloatCount];
        ++Counts.Removed;
    }
    // Match physical level, section token and wet-surface history independently of the layer slot.
    template<class Sample>
    void Rebuild(Word NewScene, int Left, int North, Sample Read)
    {
        ++Counts.Rebuilds;
        std::array<float,Cells> Previous{};
        std::array<std::uint64_t,MaxFloats> Tokens{};
        std::array<std::uint16_t,MaxFloats> Histories{};
        if (Scene != NewScene)
        {
            Scene = NewScene;
            FloatCount = 0;
            SpawnClock = 0;
            Epoch = 0;
        }
        else
        {
            for (int I = 0; I < FloatCount; ++I)
            {
                const auto& C = Grid[Floats[I].At];
                Tokens[I] = C.Token;
                Histories[I] = C.History;
                Floats[I].At = C.Level();
            }
            if (bHasSilt)
            {
                for (int N = 0; N < WetCount; ++N)
                {
                    const int I = Wet[N];
                    const FCell& C = Grid[I];
                    if (C.Silt <= 0) continue;
                    int J = Address(X(I)-Left+X0,Z(I)-North+Z0,0);
                    if (J < 0) continue;
                    for (int L = 0; L < 2; ++L, J += Plane)
                    {
                        const FSite S = Read(X(I),Z(I),L);
                        if (S.Active() && S.Token == C.Token && S.History == C.History &&
                            S.Group == C.Group && S.H64 == C.H64 && S.Bed() == C.Bed()) Previous[J] = C.Silt;
                    }
                }
            }
        }
        X0 = Left; Z0 = North;
        WetCount = SourceCount = HullCount = 0;
        bHasSilt = false;
        int Head = 0, Tail = 0;
        for (int I = 0; I < Cells; ++I)
        {
            FCell& C = Grid[I];
            C = {};
            static_cast<FSite&>(C) = Read(X(I), Z(I), I / Plane);
            if (!C.Active()) continue;
            Wet[WetCount++] = I;
            C.Silt = Previous[I];
            bHasSilt |= C.Silt > 0;
            if (C.IceEdges() && (C.Source & Sky))
            {
                C.Ice = 1;
                Queue[Tail++] = I;
            }
            const float Shallow = Saturate((5.f - C.Depth) * .25f);
            // Relative change in extinction, not a second tint. Actual water colour stays in SLW.
            if (C.Bed() == Mud) C.Optic = (C.Preset == 1 ? .32f : .17f) * Shallow;
            else if ((C.Source & Sky) && (C.Bed() == Sand || C.Bed() == Coral))
                C.Optic = -(C.Preset == 2 ? .24f : .10f) * Shallow;
            else if (C.Source & Cold) C.Optic = .09f * (1 - Shallow);
            if ((C.Source & (Sky|SandBank)) == (Sky|SandBank) && (C.Bed()==Sand || C.Bed()==Gravel))
                C.Optic -= .035f * Shallow;
        }
        for (int N = 0; N < WetCount; ++N)
        {
            const int I = Wet[N];
            FCell& C = Grid[I];
            for (int D = 0; D < 4; ++D)
            {
                if (!(C.Open & (1 << D))) continue;
                const int J = Find(X(I)+DX[D],Z(I)+DZ[D],C.Level());
                if (J < 0 || !(Grid[J].Open & (1 << (D^1))) || std::abs(Grid[J].H64 - C.H64) > 35) continue;
                C.To[D] = J;
                C.EdgeCode |= std::uint8_t((1 + J / Plane) << (2*D));
            }
        }
        // Multi-source breadth-first distance counts edges, not world-space proximity.
        while (Head < Tail)
        {
            const FCell& C = Grid[Queue[Head++]];
            if (C.Ice <= .125f) continue;
            for (int J : C.To)
                if (J >= 0 && Grid[J].Ice == 0 && (Grid[J].Source & Sky))
                {
                    Grid[J].Ice = C.Ice - .125f;
                    Queue[Tail++] = J;
                }
        }
        for (int N = 0; N < WetCount; ++N)
        {
            const int I = Wet[N];
            const FCell& C = Grid[I];
            if (C.Ice > 0 || C.Plant() || (C.Source & Snow)) Sources[SourceCount++] = I;
        }
        for (int I = FloatCount-1; I >= 0; --I)
        {
            FFloat& F = Floats[I];
            F.At = Find(int(std::floor(F.X)), int(std::floor(F.Z)), F.At);
            if (F.At < 0 || Grid[F.At].Token != Tokens[I] || Grid[F.At].History != Histories[I] ||
                !Fits(F.At,F.X,F.Z,F.Radius)) Remove(I);
        }
        ClimateBandX = ClimateBandZ = 99;
    }

    void UpdateWind(float WX, float WZ)
    {
        // Blend two cardinal upwind paths. Count only continuous exposed cells.
        int A = int(std::round(8.f * WX)), B = int(std::round(8.f * WZ));
        if (A == ClimateBandX && B == ClimateBandZ) return;
        ClimateBandX = A; ClimateBandZ = B;
        for (int N = 0; N < WetCount; ++N)
        {
            const int I = Wet[N];
            auto Fetch = [this,I](int Dir)
            {
                int J = I, Reach = 0;
                while (Reach < 12 && J >= 0 && (Grid[J].Source & Sky))
                {
                    ++Reach;
                    J = Grid[J].To[Dir];
                }
                return float(Reach) / 12;
            };
            // Calm water has no meaningful upstream axis. Avoid a permanent west-facing bias.
            Grid[I].Fetch = (A || B) ? (std::abs(A) * Fetch(A > 0 ? 0 : 1) + std::abs(B) * Fetch(B > 0 ? 2 : 3))
                / float(std::abs(A) + std::abs(B)) : .25f*(Fetch(0)+Fetch(1)+Fetch(2)+Fetch(3));
        }
    }
    // Conservative square around a rotating fragment. At corners both paths must be open.
    bool Fits(int I, double PX, double PZ, float Radius) const
    {
        double U = PX - X(I), V = PZ - Z(I);
        int A = U < Radius ? 0 : U > 1.0-Radius ? 1 : -1;
        int B = V < Radius ? 2 : V > 1.0-Radius ? 3 : -1;
        const FCell& C = Grid[I];
        if ((A >= 0 && C.To[A] < 0) || (B >= 0 && C.To[B] < 0)) return false;
        return A < 0 || B < 0 || (Grid[C.To[A]].To[B] >= 0 && Grid[C.To[A]].To[B] == Grid[C.To[B]].To[A]);
    }
    void Move(FFloat& F, bool bX, float Dt)
    {
        float& Velocity = bX ? F.VX : F.VZ;
        if (std::abs(Velocity) < .0001f) return;
        double PX = F.X + (bX ? Velocity * Dt : 0.f);
        double PZ = F.Z + (bX ? 0.f : Velocity * Dt);
        const int D = (bX ? 0 : 2) + int(Velocity > 0);
        const int Next = (int(std::floor(PX)) == X(F.At) && int(std::floor(PZ)) == Z(F.At))
            ? F.At : Grid[F.At].To[D];
        if (Next < 0 || !Fits(Next,PX,PZ,F.Radius))
        {
            Velocity = 0;
            ++Counts.Blocked;
            return;
        }
        F.X = PX; F.Z = PZ; F.At = Next;
    }
    void Drift(FFloat& F, const FWeather& W, float Dt)
    {
        const FCell& C = Grid[F.At];
        const bool bHeavy = F.Kind == EKind::Ice;
        const bool bLight = F.Kind == EKind::Petal || F.Kind == EKind::Leaf;
        const float Drag = (bHeavy ? .12f : bLight ? .44f : .23f) * C.Fetch;
        const float Slow = F.Kind == EKind::Litter && C.BankEdges() ? .58f : 1.f;
        float TX = (F.FlowAt == F.At ? F.FlowX : C.VX) * Slow + W.WX * Drag;
        float TZ = (F.FlowAt == F.At ? F.FlowZ : C.VZ) * Slow + W.WZ * Drag;
        for (int H = 0; H < HullCount; ++H)
        {
            const FHull& Hull = Hulls[H];
            if (Hull.At != F.At && std::find(C.To.begin(),C.To.end(),Hull.At) == C.To.end()) continue;
            const float SX = float(F.X - Hull.X), SZ = float(F.Z - Hull.Z);
            const float Radius = Hull.Radius + F.Radius + .45f;
            if (SX*SX + SZ*SZ >= Radius*Radius) continue;
            const float Speed = std::sqrt(Hull.VX*Hull.VX+Hull.VZ*Hull.VZ);
            if (Speed < .02f) continue;
            const float Side = SZ*Hull.VX - SX*Hull.VZ;
            const float Push = std::min(2.f,Speed) * (1.f - std::sqrt(SX*SX+SZ*SZ)/Radius)
                * (Side < 0 ? -1.f : 1.f) / Speed;
            TX -= Hull.VZ * Push;
            TZ += Hull.VX * Push;
            ++Counts.Pushed;
#if defined(UE_BUILD_SHIPPING) && !UE_BUILD_SHIPPING
            ++F.AuditPushes;
#endif
        }
        float Blend = 1 - std::exp(-Dt * (bHeavy ? 2.2f : bLight ? 9.f : 5.f));
        F.VX += (std::clamp(TX,-4.f,4.f) - F.VX) * Blend;
        F.VZ += (std::clamp(TZ,-4.f,4.f) - F.VZ) * Blend;
        F.Angle += F.Spin * (1 + std::abs(F.VX)+std::abs(F.VZ)) * Dt;
        // Keep the step smaller than the smallest diameter to test every crossed corner.
        const int Steps = 1 + int(std::max(std::abs(F.VX),std::abs(F.VZ)) * Dt / std::max(F.Radius,.015f));
        for (int N = 0; N < Steps; ++N)
        {
            Move(F,true,Dt/Steps);
            Move(F,false,Dt/Steps);
        }
    }
    void Emit(const FWeather& W, double EyeX, double EyeZ)
    {
        ++Epoch;
        int Added = 0;
        if (!W.bDebris || !SourceCount) return;
        const int Start = int(Scramble(Epoch) % Word(SourceCount));
        for (int K = 0; K < SourceCount && Added < 4 && FloatCount < std::min(W.Limit,MaxFloats); ++K)
        {
            const int I = Sources[(K + Start) % SourceCount];
            const FCell& C = Grid[I];
            const double EX = X(I) + .5 - EyeX, EZ = Z(I) + .5 - EyeZ;
            if (EX*EX + EZ*EZ > 16*16) continue;
            const Word Seed = Scramble(Word(X(I))*0xa78247d9u ^ Word(Z(I))*0x7621fe2bu ^
                Word(C.Level()) * 0x656b77abu ^ Scene ^ Scramble(Epoch));
            float IceRate = W.bIce ? .022f * C.Ice * C.Ice / (1.f + C.VX*C.VX + C.VZ*C.VZ) : 0;
            float LeafRate = C.Plant() ? .011f * (1.f + W.Precipitation + (C.Preset == 1 ? .65f : 0.f)) : 0;
            float SnowRate = (C.Source & Snow) ? .017f * W.Precipitation : 0;
            const float R = Unit(Seed);
            if (R >= IceRate + LeafRate + SnowRate) continue;
            FFloat F;
            F.Seed = Seed;
            F.At = I;
            if (R < IceRate)
            {
                F.Kind = EKind::Ice;
                const float T = Unit(Seed+1);
                F.Radius = .016f + .165f*T*T;
                F.Life = 8.f + Unit(Seed+2)*10.f;
            }
            else if (R < IceRate + LeafRate)
            {
                F.Kind = C.Plant() == 2 ? EKind::Petal : C.Plant() == 4 ? EKind::Bark :
                    C.Plant() >= 3 || C.Preset == 1 ? EKind::Litter : EKind::Leaf;
                F.Radius = (F.Kind == EKind::Petal ? .024f : .041f) + Unit(Seed+1)*.027f;
                F.Life = 6.f + Unit(Seed+2)*9.f;
            }
            else
            {
                F.Kind = EKind::Snowflake;
                F.Radius = .016f + Unit(Seed+1)*.017f;
                F.Life = .28f + Unit(Seed+2)*.48f;
            }
            F.Angle = Unit(Seed+3)*6.2831853f;
            F.Spin = (Unit(Seed+4)-.5f) * (F.Kind == EKind::Ice ? .42f : 1.35f);
            const float Margin = .05f + F.Radius;
            F.X = double(X(I)) + Margin + Unit(Seed+5)*(1 - 2*Margin);
            F.Z = double(Z(I)) + Margin + Unit(Seed+6)*(1 - 2*Margin);
            int Nearby = 0;
            bool bClear = true;
            for (int M = 0; M < FloatCount; ++M)
            {
                const auto& Other = Floats[M];
                if (Grid[Other.At].Level() != C.Level()) continue;
                double U = F.X - Other.X, V = F.Z - Other.Z;
                float Spacing = .13f + F.Radius + Other.Radius;
                if (U*U+V*V < Spacing*Spacing) bClear = false;
                if (U*U+V*V < 1.0) ++Nearby;
            }
            if (!bClear || Nearby >= 3) { ++Counts.Rejected; continue; }
            Floats[FloatCount++] = F;
            ++Added;
            ++Counts.Born;
        }
    }

    // Normalized near-bed suspension. Upwind volume transport and pairwise diffusion have
    // nonnegative weights at step <= 1/30 s and |v| <= 4 blocks/s. No sediment from rain alone.
    bool Inject(int I, float Reach, float Strength)
    {
        if (I < 0 || I >= Cells || !Grid[I].Active()) return false;
        FCell& C = Grid[I];
        if ((C.Bed() != Mud && C.Bed() != Sand) || C.Depth <= 0 || C.Depth > std::min(1.35f,Reach) ||
            !(Strength > 0)) return false;
        C.Silt = Saturate(C.Silt + Strength * (C.Bed() == Mud ? .86f : .53f));
        bHasSilt = true;
        ++Counts.Injections;
        return true;
    }
    void Transport(float Dt)
    {
        for (int N = 0; N < WetCount; ++N)
        {
            FCell& C = Grid[Wet[N]];
            if (C.Silt <= 0) continue;
            for (int D = 0; D < 4; ++D)
            {
                const int J = C.To[D];
                if (J < 0 || std::abs(Grid[J].Depth-C.Depth) > .65f || Grid[J].Depth > 1.6f) continue;
                FCell& Other = Grid[J];
                const float Out = .5f * ((C.VX + Other.VX)*DX[D] + (C.VZ + Other.VZ)*DZ[D]);
                const float Transfer = Dt * C.Silt * (.055f + std::clamp(Out, 0.f, 4.f));
                C.Delta -= Transfer;
                Other.Delta += Transfer;
            }
        }
        bHasSilt = false;
        const float Decay = std::exp(-Dt * .63f);
        for (int N = 0; N < WetCount; ++N)
        {
            FCell& C = Grid[Wet[N]];
            C.Silt = Saturate(C.Silt + C.Delta) * Decay;
            C.Delta = 0;
            if (C.Silt < .0005f) C.Silt = 0;
            else bHasSilt = true;
        }
    }
    void Advance(float Dt, const FWeather& W, double EyeX, double EyeZ)
    {
        UpdateWind(W.WX,W.WZ);
        if (!W.bSilt && bHasSilt)
        {
            for (int N = 0; N < WetCount; ++N) Grid[Wet[N]].Silt = 0;
            bHasSilt = false;
        }
        for (int N = FloatCount-1; N >= 0; --N)
            if (!W.bDebris || (!W.bIce && Floats[N].Kind == EKind::Ice) || N >= W.Limit) Remove(N);
        if (!(Dt > 0)) return;
        // No catch-up emission after pauses. Expire old fragments by age even on long frames.
        for (int N = FloatCount-1; N >= 0; --N)
        {
            FFloat& F = Floats[N];
            F.Age += Dt;
            if (F.Age >= F.Life) Remove(N);
        }
        float Span = std::min(.2f,Dt);
        int Steps = std::clamp(int(std::ceil(Span*30.f)),1,6);
        for (int Step = 0; Step < Steps; ++Step)
        {
            for (int N = 0; N < FloatCount; ++N) Drift(Floats[N],W,Span/Steps);
            if (bHasSilt) Transport(Span/Steps);
        }
        SpawnClock += Span;
        if (SpawnClock >= .2f - 1.e-6f)
        {
            SpawnClock = std::max(0.f,SpawnClock-.2f);
            Emit(W,EyeX,EyeZ);
        }
    }
};
}
