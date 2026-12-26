#pragma once

#include "CoreMinimal.h"

class AActor;
class UDirectionalLightComponent;
namespace BridgeEndSkyContract { struct FShellFrame; }

enum class EEndShellMaterial : uint8 { EndStone, Obsidian, Purpur, Chorus, CrystalEmissive, EndRodEmissive };

struct FBridgeEndShellVertex
{
    FVector PositionMC = FVector::ZeroVector;
    float FrontierDist = 64.0f; // Blocks to the provider's exploration frontier.
    FColor Surface = FColor(0, 255, 255, 160); // Material ID, contact visibility, key visibility, tone (255 = chorus flower).
};

struct FBridgeEndShellTriangle
{
    // Same front-face winding as UProceduralMeshComponent after ToUnreal swaps axes.
    FBridgeEndShellVertex Corners[3];
};

class FBridgeEndShellLod final
{
public:
    static constexpr int32 TileBlocks = 64;

    struct FKeyLighting
    {
        FLinearColor DirectionAndIlluminance;
        FLinearColor Color;
    };

    static FKeyLighting ReadKeyLighting(const UDirectionalLightComponent& Light);

    explicit FBridgeEndShellLod(AActor& Owner);
    ~FBridgeEndShellLod();

    void ResetWorld();
    void SetWorldSeed(int64 Seed, bool bHasSeed);
    void Hide();
    void SetColumnLive(FIntPoint Chunk, bool bLive);
    BridgeEndSkyContract::FShellFrame Present(const FVector& FocusMC, int32 ViewDistanceChunks, float DeltaSeconds);
    void UpdateLighting(const UDirectionalLightComponent& Key, const FVector& DiskNormalWorld, float EffectiveRsBlocks);

    // Stage 3 provider entry points. Keys are MC X/Z, in 16-block columns or 64-block tiles.
    // Empty explored payloads own the slot and represent verified void.
    bool ReplaceExploredColumn(FIntPoint Chunk, TConstArrayView<FBridgeEndShellTriangle> Triangles);
    bool ReplaceExploredTile(FIntPoint Tile, TConstArrayView<FBridgeEndShellTriangle> Triangles);

private:
    struct FState;
    TUniquePtr<FState> State;
};
