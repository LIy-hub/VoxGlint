#include "BridgePrecipitationGrid.h"
#include "BridgePrecipitationColumns.h"
#include "BridgeTerrainWetnessOwner.h"
#include "BridgeWire.h"
#include "MinecraftWeatherSubsystem.h"
#include "Engine/Texture2D.h"
#include "Math/Float16Color.h"

namespace
{
    void UploadPrecipitationTexture(UTexture2D& Texture, TArray<FFloat16Color>&& Pixels)
    {
        if (!Texture.GetResource())
        {
            return;
        }
        struct FGridUpload
        {
            FUpdateTextureRegion2D Region{0, 0, 0, 0, FBridgePrecipitationGrid::PrecipGridSize, FBridgePrecipitationGrid::PrecipGridSize};
            TArray<FFloat16Color> Data;
        };
        FGridUpload* Upload = new FGridUpload;
        Upload->Data = MoveTemp(Pixels);
        Texture.UpdateTextureRegions(0, 1, &Upload->Region, FBridgePrecipitationGrid::PrecipGridSize * sizeof(FFloat16Color),
            sizeof(FFloat16Color), reinterpret_cast<uint8*>(Upload->Data.GetData()),
            [Upload](uint8*, const FUpdateTextureRegion2D*) { delete Upload; });
    }
}

void FBridgePrecipitationGrid::Initialize()
{
    // Create 256x256 FloatRGBA precipitation height + biome grid texture (512 KiB).
    PrecipGridTexture = UTexture2D::CreateTransient(PrecipGridSize, PrecipGridSize, PF_FloatRGBA);
    if (PrecipGridTexture)
    {
        PrecipGridTexture->SRGB = false;
        PrecipGridTexture->Filter = TF_Nearest;
        PrecipGridTexture->AddressX = TA_Clamp;
        PrecipGridTexture->AddressY = TA_Clamp;
        PrecipGridTexture->NeverStream = true;
        PrecipGridTexture->UpdateResource();
    }
}

void FBridgePrecipitationGrid::Update(const FVector& Position, int32 CameraFrames, int32 MinY,
    const FBridgePrecipitationColumns& PrecipitationColumns, FBridgeTerrainWetnessOwner& Wetness)
{
    if (!PrecipGridTexture || CameraFrames == 0)
    {
        return;
    }
    if (PrecipitationColumns.IsEmpty())
    {
        Invalidate(Wetness);
        return;
    }
    const int32 CenterChunkX = FMath::FloorToInt(Position.X / 16.0);
    const int32 CenterChunkZ = FMath::FloorToInt(Position.Z / 16.0);
    const FIntPoint DesiredOrigin(CenterChunkX - PrecipGridHalfChunks, CenterChunkZ - PrecipGridHalfChunks);
    if (!bPrecipGridDirty && DesiredOrigin == PrecipGridOriginChunk)
    {
        return;
    }
    Wetness.MarkProjectionChanged(!bPrecipGridReady || DesiredOrigin != PrecipGridOriginChunk);
    PrecipGridOriginChunk = DesiredOrigin;
    bPrecipGridDirty = false;
    bPrecipGridReady = true;

    TArray<FFloat16Color> Pixels;
    Pixels.SetNumZeroed(PrecipGridSize * PrecipGridSize);
    FFloat16Color* Dest = Pixels.GetData();

    for (int32 CzOff = 0; CzOff < PrecipGridHalfChunks * 2; ++CzOff)
    {
        const int32 ChunkZ = DesiredOrigin.Y + CzOff;
        for (int32 CxOff = 0; CxOff < PrecipGridHalfChunks * 2; ++CxOff)
        {
            const int32 ChunkX = DesiredOrigin.X + CxOff;
            const TConstArrayView<uint16> Cells = PrecipitationColumns.FindChunk(FIntPoint(ChunkX, ChunkZ));
            if (Cells.Num() != 256)
            {
                continue;
            }
            const uint16* Src = Cells.GetData();
            for (int32 Lz = 0; Lz < 16; ++Lz)
            {
                const int32 Py = CzOff * 16 + Lz;
                FFloat16Color* Row = Dest + Py * PrecipGridSize + CxOff * 16;
                for (int32 Lx = 0; Lx < 16; ++Lx)
                {
                    const uint16 Cell = Src[Lz * 16 + Lx];
                    if (Cell == 0)
                    {
                        continue;
                    }
                    const int32 RelY = int32(Cell & BridgeWire::PrecipHeightMask);
                    const uint8 Type = BridgeWire::PrecipType(Cell);
                    const float TopZCm = float(MinY + RelY) * float(BridgeWire::BlockSize);
                    if (FMath::Abs(TopZCm) <= 65504.0f)
                    {
                        Row[Lx] = FFloat16Color(FLinearColor(TopZCm, 0.5f * float(Type), 1.0f, 1.0f));
                    }
                }
            }
        }
    }

    UploadPrecipitationTexture(*PrecipGridTexture, MoveTemp(Pixels));
}

void FBridgePrecipitationGrid::Invalidate(FBridgeTerrainWetnessOwner& Wetness)
{
    if (bPrecipGridReady && PrecipGridTexture)
    {
        // Existing material instances may retain the texture, so clear the old columns as well as invalidating its metadata.
        TArray<FFloat16Color> Pixels;
        Pixels.SetNumZeroed(PrecipGridSize * PrecipGridSize);
        UploadPrecipitationTexture(*PrecipGridTexture, MoveTemp(Pixels));
    }
    Wetness.InvalidateTerrainWetHistory();
    PrecipGridOriginChunk = FIntPoint(INT32_MIN, INT32_MIN);
    bPrecipGridDirty = false;
    bPrecipGridReady = false;
}

FMinecraftPrecipitationGrid FBridgePrecipitationGrid::ReadWeatherGrid() const
{
    FMinecraftPrecipitationGrid Grid;
    if (bPrecipGridReady && PrecipGridTexture)
    {
        Grid.Texture = PrecipGridTexture;
        Grid.OriginXZ = PrecipGridOriginChunk * 16;
        Grid.SizeInBlocks = Grid.Texture->GetSizeX();
        Grid.bValid = true;
    }
    return Grid;
}
