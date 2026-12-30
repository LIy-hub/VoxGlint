#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "Templates/Function.h"
#include "BridgeTerrainAtlasAssets.generated.h"

class UTexture2D;
struct FBridgeAtlasFile;
class FBridgeAtlasInstallCursor;

USTRUCT()
struct FBridgeTerrainAtlasUpload
{
    GENERATED_BODY()

    UPROPERTY()
    TObjectPtr<UTexture2D> Texture;

    int32 MipCount = 0;
    int32 NextMip = 0;
    int32 NextRow = 0;

    bool IsComplete() const { return Texture && NextMip == MipCount; }
};

// Current scene bindings and reusable GPU atlas refs have distinct lifetimes.
// This reflected owner remains a UPROPERTY on the viewer, preserving all
// texture GC references. ReleaseResource is a request, not GPU completion.
USTRUCT()
struct FBridgeTerrainAtlasAssets
{
    GENERATED_BODY()

public:
    static constexpr int32 Count = int32(BridgeWire::ETerrainAtlas::Count);
    const FBridgeTerrainAtlasUpload& Read(int32 Index) const { return Current[Index]; }
    enum class ERowResult : uint8 { Invalid, Partial, Complete };
    ERowResult ApplyRows(BridgeWire::ETerrainAtlas Kind, BridgeWire::FReader Reader, int32 Size,
        int32 WorldHeight, TFunctionRef<void()> RejectDisk);
    // Caller owns disk file and cursor lifetime; only successful row copy advances it.
    bool CopyDiskRows(const FBridgeAtlasFile& File, FBridgeAtlasInstallCursor& Cursor,
        int32& Budget, bool& bDidWork);
    UTexture2D* Texture(int32 Index) const;
    bool AllComplete() const;
    const FString& CurrentOffer() const { return OfferIdentity; }
    bool HasOffer() const { return !OfferIdentity.IsEmpty(); }
    void SetOffer(FString Identity) { OfferIdentity = MoveTemp(Identity); }
    bool MatchesReusableOffer() const { return OfferIdentity == ReusableIdentity; }

    void SaveReusableForOffer();
    void RestoreReusable();
    void ReleaseReusable();
    void ClearCurrent();

    bool DecodeBounds(BridgeWire::FReader Reader, int32 Size, uint32 Scene);
    bool HasBounds() const { return BoundsMips != 0; }
    FIntPoint GetBoundsSize() const { return BoundsSize; }
    int32 GetBoundsMips() const { return BoundsMips; }
    const TArray<FIntRect>& GetSpriteBounds() const { return SpriteBounds; }
    UTexture2D* GetBoundsTexture() const;
    void SetBoundsTexture(UTexture2D* Texture);
    // These separate resets preserve the previous quality-status publication
    // between texture/sprite clear and size/mip clear.
    void ClearBoundsTextureAndSprites();
    void ClearBoundsDimensions();

    bool IsDiskInUse() const { return bUseDisk; }
    void MarkDiskInUse() { bUseDisk = true; }
    bool IsStaging() const { return bStaging; }
    void SetStaging(bool bValue) { bStaging = bValue; }
    void ClearOfferIdentity() { OfferIdentity.Reset(); }
    void ClearOfferFlags() { bUseDisk = bStaging = false; }

private:
    static void StartTerrainTexture(FBridgeTerrainAtlasUpload& Atlas, int32 Width, int32 HeightPx,
        int32 MipCount, bool bAlbedo);
    UPROPERTY()
    FBridgeTerrainAtlasUpload Current[3];
    UPROPERTY()
    FBridgeTerrainAtlasUpload Reusable[3];
    FIntPoint BoundsSize = FIntPoint::ZeroValue;
    int32 BoundsMips = 0;
    TArray<FIntRect> SpriteBounds;
    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> BoundsTexture;
    FString ReusableIdentity;
    FString OfferIdentity;
    bool bUseDisk = false;
    bool bStaging = false;
};
