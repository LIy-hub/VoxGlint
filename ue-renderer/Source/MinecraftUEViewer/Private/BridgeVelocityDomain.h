#pragma once

#include "BridgeFlowModels.h"
#include "BridgeFluidTopology.h"

namespace BridgeFluid
{
    // A domain is transient except for time-dependent solvers. Water-specific
    // evidence is decoded by the adapter, never by a hydrodynamic kernel.
    struct FVelocityDomain
    {
        FlowModels::Solve Solver;
        TArray<int32> Slots;
        TArray<int32> Levels;
        TArray<uint32> Slopes;
        TArray<uint64> Revisions;
        int32 Rejected = 0;
        void Pack(FVelocityField& Field) const;

        // Only identical cell identities and links may inherit momentum.
        // The return value is the net volume introduced by replacement.
        double Migrate(const FVelocityDomain& Old);
    };
}
