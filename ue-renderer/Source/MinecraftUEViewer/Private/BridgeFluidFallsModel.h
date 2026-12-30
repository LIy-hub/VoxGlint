#pragma once

// The live scene and the standalone regression use exactly the same interval,
// receiver and kinematic rules. Coordinates are Minecraft blocks, Y upwards.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace BridgeFluidFalls
{
    struct FSegment
    {
        std::uint8_t Column; // x | z << 4
        std::int8_t Low, High; // inclusive, relative to the owner section
        std::uint8_t ToeMask; // 0xff when no side at the toe was captured
        std::uint16_t Group;
    };

    struct FInterval
    {
        int First, Last; // owned interval, inclusive
        int Low, High;   // outer observations from the bottom and top owners
        int TopLow;      // bottom seen by the top owner when its mesh was built
        bool bBottom, bTop;
        std::uint8_t ToeMask;
        std::uint16_t Group;

        FInterval(int Base, FSegment S) :
            First(Base + std::max(0, int(S.Low))), Last(Base + std::min(15, int(S.High))),
            Low(Base + S.Low), High(Base + S.High), TopLow(Low), bBottom(S.Low != -16),
            bTop(S.High != 31), ToeMask(S.ToeMask), Group(S.Group) {}

        bool Complete() const { return Group && bBottom && bTop && Low == First && High == Last; }

        // The falling front can advance many blocks below a section without
        // rebuilding its mesh again. Two owners must each see water on both
        // sides of their seam. Beyond that seam only the owner can prove the
        // extent of the run. A halo cannot bridge a hole or a missing owner.
        bool Join(const FInterval& Next)
        {
            if (!Group || Group != Next.Group || Next.First > Last + 1) return false;
            if (Next.First <= Last)
            {
                // Unsorted side quads may repeat the last owner's record.
                if (Next.Last != Last || Next.Low != TopLow || Next.High != High) return false;
                if (Next.First == First && Next.ToeMask != 255)
                    ToeMask = ToeMask == 255 ? Next.ToeMask : std::uint8_t(ToeMask | Next.ToeMask);
                return true;
            }
            if ((Next.First & 15) || High < Next.First || Next.Low > Last) return false;
            Last = Next.Last;
            High = Next.High;
            TopLow = Next.TopLow;
            bTop = Next.bTop;
            return true;
        }
    };

    struct FSurfaceSample
    {
        int Y, Height64;
        int Group, Depth, Blocked;
        int Corners[4];
        bool bSaturated;
    };

    namespace Water
    {
        constexpr std::uint16_t Group = 1; // WaterGridStream.group(Fluids.WATER)
        inline bool Allows(int SourceGroup, int ReceiverGroup)
        {
            return SourceGroup == Group && ReceiverGroup == Group;
        }

        // Only the owner section may vouch for occupancy. The compiler's 16-cell
        // halos constrain adjoining segments but never fill an unloaded section.
        inline bool Decode(int X, int Y, int Z, const std::uint8_t* Face, FSegment& Out)
        {
            if (((X | Y | Z) & ~15) || (Face[0] & 44) != 40 ||
                Face[12] != Face[14] + Face[15] + 1 || Face[7] > 15) return false;
            const int Low = Y - Face[15], High = Y + Face[14];
            if (Low < -16 || High > 31 || ((Face[6] & 2) != 0) != (Low == -16 || High == 31))
                return false;
            Out = {std::uint8_t(X | Z << 4), std::int8_t(Low), std::int8_t(High),
                std::uint8_t(Face[15] == 0 ? Face[7] : 255), Group};
            return true;
        }

        inline bool ValidLip(const FInterval& Span, const FSurfaceSample& Lip, int Drop)
        {
            const int Count = Span.High - Span.Low + 1;
            // Validate the mesh's drop against the side captured in the SAME
            // snapshot. The live grid must still cover the entire stitched run.
            // At local Y=0 the lip owns no side, so only its first falling
            // neighbour is guaranteed current in its 16-block lower halo.
            const bool bLipAtBoundary = (Lip.Y & 15) == 0;
            return Span.Complete() && Lip.Y == Span.High + 1 && Span.Group == Group && Lip.Group == Group &&
                (bLipAtBoundary ? (Drop >= 1 && Drop <= 16) : Drop == Lip.Y - Span.TopLow) &&
                (Lip.Depth >= Count + 1 || Lip.bSaturated);
        }

        // Direction is from the falling column into a cardinal, free wet face.
        // The column itself cannot host a second exposed interface under a jet.
        // Match both corners bordering the falling water. A diagonal, an upper
        // pool, a blocked edge or a lower pool beyond an unknown cell is invalid.
        inline bool Receives(const FInterval& Span, const FSurfaceSample& Lip, int Direction,
            const FSurfaceSample& Pool)
        {
            const int Delta = Span.Low - Pool.Y;
            if (!Span.Complete() || Span.Group != Lip.Group || !Allows(Lip.Group, Pool.Group) ||
                Delta < 0 || Delta > 1 || (Pool.Blocked & (1 << (Direction ^ 1))) ||
                (Span.ToeMask != 255 && (Span.ToeMask & (1 << Direction)))) return false;
            // The cell immediately below the last falling block may be a source
            // in the pool. A saturated depth alone does not prove this extra cell.
            if (Delta && Lip.Depth < Lip.Y - Pool.Y + 1) return false;
            constexpr int Ends[4][2] = {{1,3}, {0,2}, {2,3}, {0,1}};
            return Pool.Corners[Ends[Direction][0]] == 64 && Pool.Corners[Ends[Direction][1]] == 64;
        }

        struct FBubblePulse
        {
            float VelocityY, Radius, Strength;
        };

        inline bool BubblePulse(const FSurfaceSample& Surface, int BottomY, int Height,
            bool bDown, bool bSealed, FBubblePulse& Out)
        {
            if (Surface.Group != Group || Height <= 0 || bSealed ||
                BottomY + Height - 1 != Surface.Y || (Surface.Depth < Height && !Surface.bSaturated))
                return false;
            Out = bDown ? FBubblePulse{-1.2f,0.36f,0.25f} : FBubblePulse{1.6f,0.46f,0.38f};
            return true;
        }

        struct FFlight
        {
            float Speed, Seconds, Area;
        };

        inline FFlight Fall(float Distance)
        {
            // Clamp before a truncated halo (16 blocks). Below that distance,
            // absolute world Y provides the remaining constant-speed phase.
            constexpr float Initial = 1.6f, Gravity = 8.f, Terminal = 15.f;
            constexpr float End = (Terminal * Terminal - Initial * Initial) / (2.f * Gravity);
            const float S = std::max(0.f, Distance);
            const float Accel = std::min(S, End);
            const float Speed = std::sqrt(Initial * Initial + 2.f * Gravity * Accel);
            return {Speed, 2.f * Accel / (Speed + Initial) + (S - Accel) / Terminal,
                std::max(0.50f, Initial / Speed)};
        }

        // Shared by the resolved roller and the near-field ripple compute
        // pass. Reduce *after* accumulating the full world coordinate and clock.
        struct FPlungePhase { double A, B; };
        inline FPlungePhase PlungePhase(double U, double Time)
        {
            constexpr double Tau = 6.283185307179586;
            return {std::fmod(U * 3.71 + Time * 3.19, Tau), std::fmod(U * 8.93 - Time * 4.67, Tau)};
        }

        struct FImpact
        {
            float Speed, Radius, Strength;
        };

        inline FImpact Impact(float Distance, float Supply, float PoolDepth)
        {
            const float Speed = Fall(Distance).Speed;
            const float Flow = std::clamp(Supply, 0.f, 1.f);
            const float Depth = std::clamp(PoolDepth * 0.5f, 0.f, 1.f);
            const float Momentum = Flow * Speed / 15.f;
            return {Speed, 0.34f + 0.58f * Momentum,
                1.65f * Momentum * (0.64f + 0.36f * Depth)};
        }
    }
}
