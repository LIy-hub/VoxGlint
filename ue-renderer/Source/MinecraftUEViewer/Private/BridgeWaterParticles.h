#pragma once

#include "CoreMinimal.h"

class UNiagaraComponent;
class UNiagaraSystem;
class UWorld;
class FBridgeFluidImpacts;
namespace BridgeFluid { struct FFrame; struct FContact; }

struct FBridgeBubbleColumn
{
    FIntVector Bottom;
    uint16 Height;
    bool bDown;
};

// One presentation frame, in the same world space as the particle batch.
// Minecraft can create its splash at tick time before the displayed body
// has finished interpolating to the waterline.
struct FBridgeWaterArrival
{
    FVector Center;
    double HalfWidth;
};

struct FBridgeWaterfallFX
{
    FVector Position;
    float Strength;
};

class FBridgeWaterParticles
{
public:
    explicit FBridgeWaterParticles(UWorld* InWorld);
    ~FBridgeWaterParticles();

    const TMap<FIntPoint, TArray<FBridgeBubbleColumn>>& GetColumns() const { return Columns; }
    void ReplaceChunk(FIntPoint Chunk, TArray<FBridgeBubbleColumn>&& Runs);
    void Tick(float DeltaSeconds, const FVector& Eye, bool bWet, int32 Tier,
        TFunctionRef<bool(const FVector&)> CanSpawnPlankton);
    bool CanSpawnRainCrown() const;
    void TickSurfaceEffects(float DeltaSeconds, bool bEnabled, TConstArrayView<FBridgeWaterfallFX> Impacts);
    void SpawnSurfaceSplash(const FVector& Position, bool bRain, float Scale);
    bool UseFluidImpacts() const;
    bool ReplacesParticle(const FVector& WorldPosition, bool bBubble) const;
    TConstArrayView<FBridgeWaterArrival> Arrivals() const;
    void TickImpacts(const BridgeFluid::FFrame& Frame, TConstArrayView<BridgeFluid::FContact> Contacts,
        TConstArrayView<FBridgeWaterArrival> Approaches,
        TFunctionRef<void(const BridgeFluid::FContact&)> Secondary);
    void Reset();

private:
    struct FParticle
    {
        TWeakObjectPtr<UNiagaraComponent> Component;
        TOptional<FIntPoint> Chunk;
        float TimeLeft;
    };

    void Spawn(UNiagaraSystem* Template, const FVector& World, bool bDown, float Time, TOptional<FIntPoint> Chunk);

    TWeakObjectPtr<UWorld> World;
    TUniquePtr<FBridgeFluidImpacts> FluidImpacts;
    bool bImpactFrame = false;
    uint64 ArrivalFrame = MAX_uint64;
    TArray<FBridgeWaterArrival, TInlineAllocator<4>> Incoming;
    TStrongObjectPtr<UNiagaraSystem> Plankton;
    TStrongObjectPtr<UNiagaraSystem> Bubbles;
    TStrongObjectPtr<UNiagaraSystem> WaterfallMist;
    TStrongObjectPtr<UNiagaraSystem> RainCrown;
    TStrongObjectPtr<UNiagaraSystem> EntrySplash;
    TMap<FIntPoint, TArray<FBridgeBubbleColumn>> Columns;
    TArray<FParticle> Live;
    TArray<FParticle> Splashes;
    TMap<FIntVector, TWeakObjectPtr<UNiagaraComponent>> WaterfallComponents;
    FRandomStream Random{3240257};
    FVector LastEye = FVector::ZeroVector;
    float SpawnIn = 0.0f;
    bool bInitialized = false;
};
