#pragma once
#include "CoreMinimal.h"

namespace BridgeVoxel { class FWindow; }
namespace BridgeFluid
{
    struct FTopology;
    // Game thread only. MC XYZ in blocks and seconds. Horizontal vectors use X,Z.
    enum class EContact : uint8 { Entry, Exit, Wake, Rain, Drop, Waterfall, Fountain, Bubble, Secondary };
    struct FContact
    {
        EContact Kind = EContact::Entry;
        uint64 Id = 0; // stable producer ID for continuous events, serial for impulses
        FVector Position = FVector::ZeroVector;
        FVector Velocity = FVector::ZeroVector;
        float Radius = 0;
        float Depth = 0;
        float Strength = 0;
        uint16 Group = 0;
        uint8 Layer = 0;
        bool bContinuous = false;
        bool bPlayer = false, bHull = false;
        // Receiver uses Group, Layer, Position, Revision. A non-fluid
        // emitter has no source group. Zero never aliases a wet domain.
        FVector SourcePosition = FVector::ZeroVector;
        uint64 SourceRevision = 0;
        uint16 SourceGroup = 0;
        uint8 SourceLayer = 0;
        uint64 Revision = 0;
        // Half of a verified, straight contact line inside this receiver (MC XZ).
        // A point impact or several incident directions have no common tangent.
        FVector2f HalfSpan = FVector2f::ZeroVector;
        // Elapsed time since a verified downward crossing in this movement sample.
        float EntryAge = 0.f;
    };
    struct FFrame
    {
        const FTopology* Topology = nullptr;
        const BridgeVoxel::FWindow* Voxels = nullptr;
        FVector Eye = FVector::ZeroVector;
        FVector2D Wind = FVector2D::ZeroVector;
        uint32 Scene = 0;
        uint64 Revision = 0;
        int32 MinY = 0;
        int32 Tier = 0;
        double Time = 0;
        float Dt = 0;
        float Rain = 0;
        float Sun = 0;
        bool bWet = false;
        bool bReset = false;
        // False means unavailable. Never retain this callback across ticks.
        TFunction<bool(const FVector&, uint16, FVector2D&)> Velocity;
    };
}
