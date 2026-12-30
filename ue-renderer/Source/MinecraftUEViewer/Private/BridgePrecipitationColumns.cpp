#include "BridgePrecipitationColumns.h"

TConstArrayView<uint16> FBridgePrecipitationColumns::FindChunk(FIntPoint Chunk) const
{
    const TArray<uint16>* Cells = Chunks.Find(Chunk);
    return Cells ? TConstArrayView<uint16>(*Cells) : TConstArrayView<uint16>();
}

uint16 FBridgePrecipitationColumns::GetColumnCode(int32 BlockX, int32 BlockZ) const
{
    const FIntPoint Chunk(BlockX >> 4, BlockZ >> 4);
    const TArray<uint16>* Cells = Chunks.Find(Chunk);
    return Cells ? (*Cells)[(BlockZ & 15) * 16 + (BlockX & 15)] : 0;
}

bool FBridgePrecipitationColumns::SampleColumn(int32 BlockX, int32 BlockZ, int32 MinY,
    int32& OutTopY, uint8& OutType) const
{
    const uint16 Cell = GetColumnCode(BlockX, BlockZ);
    if (Cell == 0)
    {
        return false;
    }
    OutTopY = MinY + int32(Cell & BridgeWire::PrecipHeightMask);
    OutType = BridgeWire::PrecipType(Cell);
    return true;
}

uint8 FBridgePrecipitationColumns::GetNearbyMask(FIntPoint Center, int32 RadiusInBlocks) const
{
    const int32 Radius = FMath::Clamp(RadiusInBlocks, 0, 128);
    const FIntPoint Min = Center - FIntPoint(Radius, Radius);
    const FIntPoint Max = Center + FIntPoint(Radius, Radius);
    uint8 Mask = 0;
    for (int32 Z = Min.Y >> 4; Z <= Max.Y >> 4; ++Z)
    {
        const int32 FromZ = FMath::Max(Min.Y - Z * 16, 0);
        const int32 ToZ = FMath::Min(Max.Y - Z * 16, 15);
        for (int32 X = Min.X >> 4; X <= Max.X >> 4; ++X)
        {
            const auto* Cells = Chunks.Find(FIntPoint(X, Z));
            if (!Cells)
            {
                continue;
            }
            const int32 FromX = FMath::Max(Min.X - X * 16, 0);
            const int32 ToX = FMath::Min(Max.X - X * 16, 15);
            for (int32 Lz = FromZ; Lz <= ToZ; ++Lz)
            {
                for (int32 Lx = FromX; Lx <= ToX; ++Lx)
                {
                    Mask |= BridgeWire::PrecipType((*Cells)[Lz * 16 + Lx]);
                }
                if (Mask == 3u)
                {
                    return Mask;
                }
            }
        }
    }
    return Mask;
}
