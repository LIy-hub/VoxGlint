#pragma once

#include "BridgeWire.h"
#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "UObject/StrongObjectPtr.h"

class AActor;

class FBridgeApiLights
{
public:
    struct FSelection
    {
        uint32 Id;
        bool bShadows;
    };

    static bool Validate(const BridgeWire::FApiLights& Frame);
    static TArray<FSelection> Select(const TArray<BridgeWire::FApiLightRecord>& Lights, const FVector& Eye,
        bool bMegaLights, bool bAutomaticLights);
    void Receive(BridgeWire::FApiLights&& Frame, double Now);
    void Present(AActor& Owner, const FVector& Eye, float DeltaSeconds);
    // Active point components in ascending light ID, in UE world centimeters.
    // Returns the number of shadow-casting API emitters using conventional shadow maps.
    int32 AppendGlassOrigins(TArray<FVector>& Out, TArray<float>* Radii = nullptr, TArray<FSphere>* Projected = nullptr) const;
    TConstArrayView<FSphere> MovingLights() const { return Motion; }
    int32 ActiveCount() const { return Active.Num(); }
    bool HasActive() const { return !Active.IsEmpty(); }
    void Reset();

private:
    struct FSample
    {
        FVector Position = FVector::ZeroVector;
        FQuat Rotation = FQuat::Identity;
        FLinearColor Color = FLinearColor::Black;
        float Lumens = 0;
    };

    struct FTrack
    {
        FSample From, To;
        float Elapsed = 0, Duration = 0;
        FSample Sample() const;
    };

    struct FSlot
    {
        int32 Index;
        bool bSpot;
    };

    FSlot Acquire(AActor& Owner, bool bSpot, bool bMegaLights);
    void Release(FSlot Slot);
    UPointLightComponent& Component(FSlot Slot) const;

    TArray<TStrongObjectPtr<UPointLightComponent>> PointPool;
    TArray<TStrongObjectPtr<USpotLightComponent>> SpotPool;
    TArray<int32> PointFreeList, SpotFreeList;
    TArray<FSphere> Motion;
    TMap<uint32, FSlot> Active;
    TMap<uint32, FTrack> Tracks;
    TArray<BridgeWire::FApiLightRecord> Targets;
    TMap<uint32, int32> TargetIndex;
    double LastReceive = -1;
    uint32 PresentedScene = 0;
};
