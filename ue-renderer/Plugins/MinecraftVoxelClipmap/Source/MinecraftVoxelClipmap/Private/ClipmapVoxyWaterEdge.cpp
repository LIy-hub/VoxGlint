#include "ClipmapVoxyWaterEdge.h"
#include "ClipmapBuild.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace MinecraftVoxelClipmap
{
FClipmapVoxyWaterField::FPtr FClipmapVoxyWaterField::Build(
    TConstArrayView<FClipmapVoxySurfaceTile::FPtr> Tiles, FIntPoint InCenter, int32 InRadius)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_VoxyWaterDistance);
    check(InRadius > 0 && InRadius <= MaxRadiusChunks);
    const int32 Width = InRadius * 2;
    const FIntPoint Corner = InCenter - FIntPoint(InRadius);
    auto Field = MakeShared<FClipmapVoxyWaterField, ESPMode::ThreadSafe>();
    Field->Center = InCenter;
    Field->Radius = InRadius;
    Field->Pixels.SetNumZeroed(Width * Width);
    for (const auto& Tile : Tiles)
    {
        const FIntPoint Base = Tile->OriginChunk - Corner;
        if (Base.X >= Width || Base.X <= -32) continue;
        for (int32 Z = FMath::Max(0, -Base.Y); Z < FMath::Min(Tile->RowCount, Width - Base.Y); ++Z)
        {
            for (uint32 Bits = Tile->Rows[Z]; Bits; Bits &= Bits - 1)
            {
                const int32 X = Base.X + int32(FMath::CountTrailingZeros(Bits));
                if (uint32(X) < uint32(Width)) Field->Pixels[(Base.Y + Z) * Width + X] = 1;
            }
        }
    }
    // Same outside flood fill, enclosed-hole protection and eight-chunk
    // falloff as built-in saves. A completely covered layout needs no texture.
    int64 Scratch = 0;
    Field->InnerChunks = MakeSaveEdgeDistance(Field->Pixels, Width, Scratch);
    return Field;
}

FClipmapVoxyWaterField::FPtr FClipmapVoxyWaterField::Recenter(FIntPoint NewCenter) const
{
    const FIntPoint Delta = NewCenter - Center;
    const int32 Width = Radius * 2;
    const int32 Shift = FMath::Max(FMath::Abs(Delta.X), FMath::Abs(Delta.Y));
    if (Pixels.IsEmpty() || Shift >= Width) return {};
    // Preserve only matching world texels until the worker supplies the new
    // perimeter. Newly exposed strips use the ordinary layout fade meanwhile.
    auto Field = MakeShared<FClipmapVoxyWaterField, ESPMode::ThreadSafe>();
    Field->Center = NewCenter;
    Field->Radius = Radius;
    Field->InnerChunks = FMath::Max(0, InnerChunks - Shift);
    Field->Pixels.Init(255, Width * Width);
    const int32 CopyWidth = Width - FMath::Abs(Delta.X);
    const int32 X = FMath::Max(0, -Delta.X);
    for (int32 Z = FMath::Max(0, -Delta.Y); Z < FMath::Min(Width, Width - Delta.Y); ++Z)
        FMemory::Memcpy(Field->Pixels.GetData() + Z * Width + X,
            Pixels.GetData() + (Z + Delta.Y) * Width + (X + Delta.X), CopyWidth);
    return Field;
}
}
