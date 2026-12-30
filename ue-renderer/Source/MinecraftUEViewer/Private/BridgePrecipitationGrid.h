#pragma once
#include "CoreMinimal.h"
#include "BridgePrecipitationGrid.generated.h"

class UTexture2D;
class FBridgePrecipitationColumns;
struct FBridgeTerrainWetnessOwner;
struct FMinecraftPrecipitationGrid;

// GT owner of the retained GPU projection; sparse authoritative CPU columns
// stay in their existing owner. The host carries scene/packet ordering.
USTRUCT()
struct FBridgePrecipitationGrid
{
    GENERATED_BODY()
public:
    static constexpr int32 PrecipGridSize = 256;
    static constexpr int32 PrecipGridHalfChunks = 8; // 8 chunks = 128 blocks radius

    void Initialize();
    void MarkDirty() { bPrecipGridDirty = true; }
    const bool& IsReady() const { return bPrecipGridReady; }
    const FIntPoint& OriginChunk() const { return PrecipGridOriginChunk; }
    UTexture2D* Texture() const { return PrecipGridTexture.Get(); }
    void Update(const FVector& Position, int32 CameraFrames, int32 MinY,
        const FBridgePrecipitationColumns& PrecipitationColumns, FBridgeTerrainWetnessOwner& Wetness);
    void Invalidate(FBridgeTerrainWetnessOwner& Wetness);
    FMinecraftPrecipitationGrid ReadWeatherGrid() const;
private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgePrecipitationGridTest;
#endif
    UPROPERTY()
    TObjectPtr<UTexture2D> PrecipGridTexture;
    FIntPoint PrecipGridOriginChunk = FIntPoint(INT32_MIN, INT32_MIN);
    bool bPrecipGridDirty = false;
    bool bPrecipGridReady = false;
};
