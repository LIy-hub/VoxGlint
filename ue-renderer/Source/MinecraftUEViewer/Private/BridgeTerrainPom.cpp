#include "BridgeTerrainPom.h"
#include "BridgeTerrainAtlasAssets.h"
#include "PomHeightBaseKey.h"
#include "Engine/Texture2D.h"
THIRD_PARTY_INCLUDES_START
// OpenSSL 1.1 declares a UI typedef, which collides with UE's UI namespace.
#pragma push_macro("UI")
#define UI OpenSSL_UI
#include <openssl/evp.h>
#pragma pop_macro("UI")
THIRD_PARTY_INCLUDES_END

namespace
{
bool DigestHeight(const uint8* Header, size_t HeaderBytes, const uint8* Pixels, size_t Bytes,
                  McPomHeight::Digest& Result)
{
    EVP_MD_CTX* Context = EVP_MD_CTX_new();
    if (!Context) return false;
    unsigned int Length = 0;
    const bool bOk = EVP_DigestInit_ex(Context, EVP_sha256(), nullptr) == 1 &&
        EVP_DigestUpdate(Context, Header, HeaderBytes) == 1 &&
        EVP_DigestUpdate(Context, Pixels, Bytes) == 1 &&
        EVP_DigestFinal_ex(Context, Result.data(), &Length) == 1 && Length == Result.size();
    EVP_MD_CTX_free(Context);
    return bOk;
}
}

void FBridgeTerrainPom::Reset()
{
    if (!PomBounds.IsEmpty() && Material.IsValid()) PomTextures.Bind(*Material.Get(), false);
    Material.Reset();
    PomTextures.Reset();
    PomBounds.Reset();
    PomReceiver.Reset();
}

void FBridgeTerrainPom::Expect(const FBridgeTerrainAtlasAssets& AtlasAssets, uint32 Scene, UMaterialInstanceDynamic* Solid)
{
    Reset();
    const auto& Atlas = AtlasAssets.Read(0);
    if (!AtlasAssets.IsDiskInUse() || !Atlas.Texture || !Atlas.IsComplete() ||
        !AtlasAssets.GetBoundsTexture() || !IsValid(Solid)) return;
    McPomHeight::Base Base;
    Base.Scene = Scene;
    Base.Generation = 1;
    Base.Width = Atlas.Texture->GetSizeX();
    Base.Height = Atlas.Texture->GetSizeY();
    Base.Mips = Atlas.MipCount;
    if (!McPomHeight::DecodeVerifiedCacheKey(TCHAR_TO_UTF8(*AtlasAssets.CurrentOffer()), Base.Key)) return;
    PomReceiver = MakeUnique<McPomHeight::Receiver>(&DigestHeight, 32u * 1024 * 1024);
    if (PomReceiver->Expect(Base)) Material = Solid;
    else PomReceiver.Reset();
}

void FBridgeTerrainPom::Receive(uint8 Kind, const uint8* Data, int32 Size, uint32 Scene)
{
    if (Size >= 4 && BridgeWire::FReader{Data}.U32() != Scene) return;
    if (!PomReceiver || !Material.IsValid() || !PomReceiver->Accept(Kind, Data, Size))
    {
        if (PomReceiver || !PomBounds.IsEmpty())
            UE_LOG(LogTemp, Warning, TEXT("Rejected optional terrain POM scene=%u type=%u"), Scene, Kind);
        Reset();
        return;
    }
    if (Kind == McPomHeight::BeginKind)
        for (const auto& Sprite : PomReceiver->Sprites()) PomBounds.Add(Sprite.Padded);
    if (Kind == McPomHeight::AbortKind) { Reset(); return; }
    if (const auto* Plane = PomReceiver->Ready())
    {
        if (!PomTextures.Build(*Plane))
        {
            UE_LOG(LogTemp, Warning, TEXT("Cannot build terrain POM textures scene=%u"), Scene);
            Reset();
            return;
        }
        auto& Solid = *Material.Get();
        PomTextures.Bind(Solid, true);
        if (Solid.K2_GetScalarParameterValue(TEXT("TerrainPomEnabled")) < 0.5f ||
            !Solid.K2_GetTextureParameterValue(TEXT("TerrainDepthAtlas")) ||
            !Solid.K2_GetTextureParameterValue(TEXT("TerrainPomLookup")))
        {
            UE_LOG(LogTemp, Warning, TEXT("Terrain POM parameters unavailable scene=%u"), Scene);
            Reset();
            return;
        }
        UE_LOG(LogTemp, Display, TEXT("Terrain POM bound scene=%u sprites=%d bytes=%lld"),
            Scene, PomBounds.Num(), int64(Plane->Depth.size()));
        PomReceiver.Reset(); // release staging after upload, no replay
    }
}

void FBridgeTerrainPom::CheckPatch(uint32 Scene, int32 Mip, int32 X, int32 Y, int32 W, int32 H)
{
    for (const auto& R : PomBounds)
    {
        if (X < (R.MaxX >> Mip) && Y < (R.MaxY >> Mip) &&
            X + W > (R.MinX >> Mip) && Y + H > (R.MinY >> Mip))
        {
            UE_LOG(LogTemp, Warning, TEXT("Disabling terrain POM after overlapping atlas patch scene=%u"), Scene);
            Reset();
            return;
        }
    }
}
