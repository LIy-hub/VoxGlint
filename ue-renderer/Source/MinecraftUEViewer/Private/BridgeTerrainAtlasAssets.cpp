#include "BridgeTerrainAtlasAssets.h"
#include "Engine/Texture2D.h"

static_assert(FBridgeTerrainAtlasAssets::Count == 3);

UTexture2D* FBridgeTerrainAtlasAssets::Texture(int32 Index) const
{
    return Current[Index].Texture.Get();
}

bool FBridgeTerrainAtlasAssets::AllComplete() const
{
    for (const FBridgeTerrainAtlasUpload& Upload : Current)
    {
        if (!Upload.IsComplete()) return false;
    }
    return true;
}

void FBridgeTerrainAtlasAssets::SaveReusableForOffer()
{
    if (!OfferIdentity.IsEmpty())
    {
        ReusableIdentity = OfferIdentity;
        for (int32 Index = 0; Index < Count; ++Index) Reusable[Index] = Current[Index];
    }
}

void FBridgeTerrainAtlasAssets::RestoreReusable()
{
    for (int32 Index = 0; Index < Count; ++Index) Current[Index] = Reusable[Index];
}

void FBridgeTerrainAtlasAssets::ReleaseReusable()
{
    ReusableIdentity.Reset();
    for (int32 Index = 0; Index < Count; ++Index)
    {
        if (UTexture2D* ReusableTex = Reusable[Index].Texture.Get();
            ReusableTex && ReusableTex != Current[Index].Texture.Get())
        {
            ReusableTex->ReleaseResource();
        }
        Reusable[Index] = {};
    }
}

void FBridgeTerrainAtlasAssets::ClearCurrent()
{
    for (FBridgeTerrainAtlasUpload& Upload : Current) Upload = {};
}

bool FBridgeTerrainAtlasAssets::DecodeBounds(BridgeWire::FReader Reader, int32 Size, uint32 Scene)
{
    return BridgeWire::DecodeAtlasSpriteBounds(Reader, Size, Scene, BoundsSize, BoundsMips, SpriteBounds);
}

UTexture2D* FBridgeTerrainAtlasAssets::GetBoundsTexture() const { return BoundsTexture.Get(); }
void FBridgeTerrainAtlasAssets::SetBoundsTexture(UTexture2D* Texture) { BoundsTexture = Texture; }

void FBridgeTerrainAtlasAssets::ClearBoundsTextureAndSprites()
{
    BoundsTexture = nullptr;
    SpriteBounds.Empty();
}

void FBridgeTerrainAtlasAssets::ClearBoundsDimensions()
{
    BoundsSize = FIntPoint::ZeroValue;
    BoundsMips = 0;
}
