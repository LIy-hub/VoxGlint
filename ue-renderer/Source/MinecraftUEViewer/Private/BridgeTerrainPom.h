#pragma once

#include "PomHeightTexture.h"

struct FBridgeTerrainAtlasAssets;

// One optional height plane per negotiated atlas. The terrain owner keeps the MID alive.
// Reset unbinds it before releasing the standalone texture references and staging bytes.
class FBridgeTerrainPom
{
public:
    void Reset();
    void Expect(const FBridgeTerrainAtlasAssets& AtlasAssets, uint32 Scene, UMaterialInstanceDynamic* Solid);
    void Receive(uint8 Kind, const uint8* Data, int32 Size, uint32 Scene);
    void CheckPatch(uint32 Scene, int32 Mip, int32 X, int32 Y, int32 W, int32 H);

private:
    TWeakObjectPtr<UMaterialInstanceDynamic> Material;
    TUniquePtr<McPomHeight::Receiver> PomReceiver;
    FPomHeightTexture PomTextures;
    TArray<McPomHeight::Rect> PomBounds;
};
