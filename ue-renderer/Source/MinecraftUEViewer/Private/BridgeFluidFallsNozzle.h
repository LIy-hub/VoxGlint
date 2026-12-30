#pragma once

// C3 adapter boundary and deterministic reference. No world traversal, tag
// guessing or drawing until a mod explicitly transfers ownership of its jet.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace BridgeFluidFalls::Nozzle
{
    using U64 = std::uint64_t;

    struct FPoint
    {
        double X, Y, Z;
        double Length() const { return std::sqrt(X*X+Y*Y+Z*Z); }
        bool Finite() const { return std::isfinite(X) && std::isfinite(Y) && std::isfinite(Z); }
    };

    struct FPacket
    {
        U64 Scene, Source, Sequence;
        std::uint16_t Group;
        FPoint Origin, Velocity; // MC blocks, blocks/s
        double Radius, Start, Expires;
        bool bRunning, bOwnsJet;
    };

    enum class EStatus { Ready, WrongScene, Stale, Inactive, DuplicateRenderer, Invalid };
    inline EStatus Validate(const FPacket& Packet, U64 Scene, U64 Previous, double Now)
    {
        if (Packet.Scene != Scene) return EStatus::WrongScene;
        if (!Packet.Source || !Packet.Sequence || !std::isfinite(Now) ||
            !std::isfinite(Packet.Start) || !std::isfinite(Packet.Expires) ||
            Packet.Expires <= Packet.Start) return EStatus::Invalid;
        if (Packet.Sequence <= Previous || Now >= Packet.Expires) return EStatus::Stale;
        if (!Packet.bRunning || Now < Packet.Start) return EStatus::Inactive;
        if (!Packet.bOwnsJet) return EStatus::DuplicateRenderer;
        if (!Packet.Group || !Packet.Origin.Finite() || !Packet.Velocity.Finite() ||
            !(Packet.Radius > 0 && Packet.Radius <= 1) ||
            !(Packet.Velocity.Length() > 0 && Packet.Velocity.Length() <= 64)) return EStatus::Invalid;
        return EStatus::Ready;
    }

    constexpr double Gravity = 9.81;
    struct FParcel
    {
        // One immutable snapshot per emission. Rotating/stopping the nozzle
        // changes future emissions, never the trajectory of a detached drop.
        FPacket Launch;
        double Birth;

        FPoint At(double Age) const
        {
            const auto& V = Launch.Velocity;
            return {Launch.Origin.X + Age*V.X,
                Launch.Origin.Y + Age*(V.Y - 0.5*Gravity*Age),
                Launch.Origin.Z + Age*V.Z};
        }
    };

    struct FTarget
    {
        int X, Z, Height64;
        std::uint16_t Group;
        std::uint8_t Layer;
        U64 Revision;
        bool operator==(const FTarget&) const = default;
    };

    enum class EHit { Clear, Water, Solid, Foreign, Unknown, Budget };
    struct FHit
    {
        EHit Kind;
        double Age;
        FTarget Target;
    };

    // The callback sweeps the whole chord including both caps. Age in the
    // callback result is a [0,1] fraction of that chord. Its target must be
    // from the CURRENT scene, not the nozzle's emission snapshot.
    template<typename Sweep>
    FHit FirstHit(const FParcel& Parcel, U64 Scene, double Begin, double End, Sweep&& Trace)
    {
        if (!std::isfinite(Begin) || !std::isfinite(End) || Begin < 0 || End < Begin ||
            Validate(Parcel.Launch,Scene,0,Parcel.Birth) != EStatus::Ready)
            return {EHit::Unknown,Begin,{}};
        double T = Begin;
        const double Apex = Parcel.Launch.Velocity.Y / Gravity;
        for (int Step = 0; Step < 512 && T < End; ++Step)
        {
            double Next = std::min(End,T + 1.0/60.0);
            if (T < Apex && Apex < Next) Next = Apex;
            const double Sag = Gravity*(Next-T)*(Next-T)/8.0;
            FHit H = Trace(Parcel.At(T), Parcel.At(Next), Parcel.Launch.Radius + Sag);
            if (H.Kind != EHit::Clear)
            {
                if (!(H.Age >= 0 && H.Age <= 1)) return {EHit::Unknown,T,{}};
                H.Age = T + H.Age*(Next-T);
                if (H.Kind == EHit::Water)
                {
                    if (!H.Target.Group || H.Target.Layer > 1 || !H.Target.Revision)
                        H.Kind = EHit::Unknown;
                    else if (H.Target.Group != Parcel.Launch.Group) H.Kind = EHit::Foreign;
                }
                return H;
            }
            T = Next;
        }
        return {T < End ? EHit::Budget : EHit::Clear,T,{}};
    }

    struct FBatch
    {
        U64 Scene;
        FTarget Target;
        double FirstTime;
        double Strength;

        // A caller holds one batch per current receiver and time bin, and
        // dispatches only after checking that the target is still valid.
        bool Add(U64 Current, const FHit& Hit, double Birth, double Contribution)
        {
            const double Time = Birth + Hit.Age;
            if (Scene != Current || Hit.Kind != EHit::Water || Hit.Target != Target ||
                !(Time >= FirstTime && Time < FirstTime + 0.05) ||
                !(Contribution > 0 && std::isfinite(Contribution))) return false;
            Strength = std::min(1.65,Strength + Contribution);
            return true;
        }
    };
}
