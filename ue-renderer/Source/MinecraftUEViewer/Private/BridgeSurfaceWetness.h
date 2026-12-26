#pragma once

#include "CoreMinimal.h"
#include "Containers/StaticArray.h"

class FBridgeSurfaceWetness
{
public:
    struct FMoisture
    {
        float Wetness = 0.0f;
        float Puddles = 0.0f;
        float SnowCover = 0.0f;
        float SnowMelt = 0.0f;

        bool operator==(const FMoisture&) const = default;
    };

    static constexpr int32 ColumnsPerChunk = 16 * 16;
    bool ReplaceChunk(FIntPoint Chunk, TConstArrayView<uint16> Precipitation);
    bool DropChunk(FIntPoint Chunk);
    void Reset();
    void ResetMoisture();

    bool Advance(float DeltaSeconds, float PrecipitationRate, float DryingScale, float SnowMeltScale,
        const FIntRect& ProjectedChunks);
    FMoisture Sample(FIntPoint Block) const;
    bool ReadChunk(FIntPoint Chunk, TArrayView<FMoisture> Destination) const;
    FMoisture GetLegacyMoisture() const { return GlobalMoisture; }

private:
    struct FSurface
    {
        FMoisture Moisture;
        uint16 Column = 0;
        bool bNewThisInterval = false;
    };

    struct FChunk
    {
        TStaticArray<FSurface, ColumnsPerChunk> Surfaces;
        bool bHasRainHistory = false;
        bool bHasSnowHistory = false;
        bool bCanSoak = false;
        bool bCanAccumulateSnow = false;
    };

    struct FInterval
    {
        float RainOrDryingSeconds;
        float SnowOrMeltSeconds;
        float FilmDryingSeconds;
    };

    static void IntegrateRain(FMoisture& Moisture, float RainOrDryingSeconds);
    static void IntegrateSnow(FMoisture& Moisture, const FInterval& Interval);
    static void TrackSurface(FChunk& Chunk, const FSurface& Surface);
    bool AdvanceChunk(FChunk& Chunk) const;

    TMap<FIntPoint, FChunk> Chunks;
    TArray<FInterval, TInlineAllocator<4>> PendingIntervals;
    float PendingSeconds = 0.0f;
    FMoisture GlobalMoisture;
};
