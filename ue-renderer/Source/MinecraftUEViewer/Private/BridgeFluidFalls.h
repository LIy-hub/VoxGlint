#pragma once

#include "CoreMinimal.h"
#include "BridgeFluidFallsModel.h"
#include "BridgeFluidFrame.h"

class FBridgeWaterParticles;

namespace BridgeFluidFalls
{
    // Built by the decode worker and moved into FTopology alongside Faces.
    // Only unprofiled falling faces are admitted. Both endpoint groups must
    // independently match vanilla water (group 1) at commit time.
    using FSection = TArray<FSegment>;
    void Capture(FSection& Out, const FVector3f (&Positions)[4], const FVector3f& Normal,
        const uint8* WaterRecord);

    struct FStats
    {
        int32 Segments = 0, Stitched = 0, MissingEnds = 0, MissingLip = 0;
        int32 MissingPool = 0, Sheets = 0, Widest = 0, Merged = 0;
        int32 Bubbles = 0, UnknownBubbles = 0, Culled = 0;
        int64 ScratchBytes = 0;
    };

    class FState
    {
    public:
        void Gather(const BridgeFluid::FFrame& Frame, const FBridgeWaterParticles* Particles,
            int32 Limit, TArray<BridgeFluid::FContact>& Out);
        void Reset();
        bool HasWaterfall() const
        {
            return Active.ContainsByPredicate([](const auto& S)
            {
                return S.Contact.Kind == BridgeFluid::EContact::Waterfall;
            });
        }
        FStats Stats;
    private:
        struct FSource
        {
            FIntVector Lip;
            FIntVector Receiver;
            BridgeFluid::FContact Contact;
            int32 FootY = 0; // lowest observed falling block before selecting a receiver
            uint16 LipHistory = 0, PoolHistory = 0;
        };
        TArray<FSource> Active;
        uint64 NextId = 0;
        uint64 Revision = 0;
        uint32 Scene = 0;
        FIntVector EyeBlock = FIntVector::ZeroValue;
        int32 LastLimit = -1;
        bool bUsedVelocity = false;
#if !UE_BUILD_SHIPPING
        void Audit(const BridgeFluid::FFrame& Frame, bool bRebuilt);
        double NextAudit = 0;
        uint64 Snapshot = 0;
#endif
    };
}
