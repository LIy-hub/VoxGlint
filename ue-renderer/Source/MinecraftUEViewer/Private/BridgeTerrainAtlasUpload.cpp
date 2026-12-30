#include "BridgeTerrainAtlasAssets.h"
#include "BridgeAtlasCache.h"
#include "BridgeAtlasInstallState.h"
#include "Engine/Texture2D.h"
#include "TextureResource.h"

FBridgeTerrainAtlasAssets::ERowResult FBridgeTerrainAtlasAssets::ApplyRows(BridgeWire::ETerrainAtlas Kind, BridgeWire::FReader Reader, int32 Size, int32 WorldHeight, TFunctionRef<void()> RejectDisk)
{
    using namespace BridgeWire;
    const int32 Index = int32(Kind);
    FBridgeTerrainAtlasUpload& Atlas = Current[Index];
    const FBridgeTerrainAtlasUpload& Albedo = Current[0];
    const bool bAlbedo = Kind == ETerrainAtlas::Albedo;
    if (IsStaging() && bAlbedo && Size >= AtlasRowsHeaderBytes &&
        Reader.Data[0] == 0 && Reader.Data[1] == 0 && Reader.Data[8] == 0 && Reader.Data[9] == 0)
    {
        ClearCurrent();
        SetStaging(false);
    }
    if (WorldHeight == 0 || Size < AtlasRowsHeaderBytes || Atlas.IsComplete() ||
        (Index > 0 && !Current[Index - 1].IsComplete()))
    {
        return ERowResult::Invalid;
    }
    const int32 Mip = Reader.U16();
    const int32 MipCount = Reader.U16();
    const int32 Width = Reader.U16();
    const int32 HeightPx = Reader.U16();
    const int32 FirstRow = Reader.U16();
    const int32 Rows = Reader.U16();
    const int64 PixelBytes = int64(Rows) * Width * 4;
    if (Width <= 0 || HeightPx <= 0 || Width > MaxAtlasEdge || HeightPx > MaxAtlasEdge ||
        MipCount < 1 || MipCount > MaxAtlasMips || Mip >= MipCount || Mip != Atlas.NextMip ||
        Rows <= 0 || FirstRow != Atlas.NextRow || FirstRow + Rows > HeightPx ||
        PixelBytes > AtlasPacketBytes || Size != AtlasRowsHeaderBytes + PixelBytes)
    {
        return ERowResult::Invalid;
    }
    if (bAlbedo && Mip == 0 && FirstRow == 0)
    {
        if (IsDiskInUse())
        {
            return ERowResult::Invalid;
        }
        RejectDisk();
    }
    if (!Atlas.Texture)
    {
        if ((FMath::Min(Width, HeightPx) >> (MipCount - 1)) == 0 ||
            (!bAlbedo && (MipCount != Albedo.MipCount || Width != Albedo.Texture->GetSizeX() ||
                HeightPx != Albedo.Texture->GetSizeY())))
        {
            return ERowResult::Invalid;
        }
        StartTerrainTexture(Atlas, Width, HeightPx, MipCount, bAlbedo);
    }

    FTexturePlatformData& Data = *Atlas.Texture->GetPlatformData();
    if (MipCount != Atlas.MipCount || Width != (Data.SizeX >> Mip) || HeightPx != (Data.SizeY >> Mip))
    {
        return ERowResult::Invalid;
    }
    if (FirstRow == 0)
    {
        Data.Mips.Add(new FTexture2DMipMap(Width, HeightPx, 1));
    }
    FByteBulkData& Pixels = Data.Mips[Mip].BulkData;
    void* Destination = Pixels.Lock(LOCK_READ_WRITE);
    const int64 Pitch = int64(Width) * 4;
    if (FirstRow == 0)
    {
        Destination = Pixels.Realloc(Pitch * HeightPx);
    }
    FMemory::Memcpy(static_cast<uint8*>(Destination) + int64(FirstRow) * Pitch, Reader.Data, PixelBytes);
    Pixels.Unlock();
    Atlas.NextRow += Rows;
    if (Atlas.NextRow < HeightPx)
    {
        return ERowResult::Partial;
    }
    Atlas.NextRow = 0;
    if (++Atlas.NextMip < Atlas.MipCount)
    {
        return ERowResult::Partial;
    }

    return ERowResult::Complete;
}

void FBridgeTerrainAtlasAssets::StartTerrainTexture(FBridgeTerrainAtlasUpload& Atlas, int32 Width, int32 HeightPx,
    int32 MipCount, bool bAlbedo)
{
    Atlas.Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
    auto* Data = new FTexturePlatformData();
    Data->SizeX = Width;
    Data->SizeY = HeightPx;
    Data->PixelFormat = PF_B8G8R8A8;
    Data->SetNumSlices(1);
    Atlas.Texture->SetPlatformData(Data);
    Atlas.Texture->bNotOfflineProcessed = true;
    Atlas.Texture->NeverStream = true;
    Atlas.Texture->SRGB = bAlbedo;
    Atlas.Texture->AddressX = TA_Clamp;
    Atlas.Texture->AddressY = TA_Clamp;
    Atlas.MipCount = MipCount;
}

bool FBridgeTerrainAtlasAssets::CopyDiskRows(const FBridgeAtlasFile& File, FBridgeAtlasInstallCursor& Cursor, int32& Budget, bool& bDidWork)
{
    FBridgeTerrainAtlasUpload& Atlas = Current[Cursor.GetIndex()];
    if (!Atlas.Texture)
    {
        StartTerrainTexture(Atlas, File.Width, File.Height, File.Mips, Cursor.GetIndex() == 0);
    }
    const int32 Width = File.Width >> Cursor.GetMip();
    const int32 HeightPx = File.Height >> Cursor.GetMip();
    const int64 Pitch = int64(Width) * 4;
    const int32 Rows = FMath::Min(HeightPx - Cursor.GetRow(), FMath::Max(1, int32(Budget / Pitch)));
    auto& Mips = Atlas.Texture->GetPlatformData()->Mips;
    if (Cursor.GetRow() == 0)
    {
        Mips.Add(new FTexture2DMipMap(Width, HeightPx, 1));
    }
    auto& Pixels = Mips[Cursor.GetMip()].BulkData;
    void* Dest = Pixels.Lock(LOCK_READ_WRITE);
    if (Cursor.GetRow() == 0)
    {
        Dest = Pixels.Realloc(Pitch * HeightPx);
    }
    const int64 CopyBytes = int64(Rows) * Pitch;
    if (!Dest || !File.ReadNext(static_cast<uint8*>(Dest) + int64(Cursor.GetRow()) * Pitch, int32(CopyBytes)))
    {
        Pixels.Unlock();
        return false;
    }
    Pixels.Unlock();
    bDidWork = true;
    Budget -= int32(CopyBytes);
    if (const int32 CompletedNextMip = Cursor.AdvanceRows(Rows, HeightPx, File.Mips, CopyBytes);
        CompletedNextMip != INDEX_NONE)
    {
        Atlas.NextMip = CompletedNextMip;
    }
    return true;
}
