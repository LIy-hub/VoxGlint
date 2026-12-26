#include "BridgeSurfaceWetness.h"

#include "BridgeWire.h"

namespace
{
    constexpr float WetnessIntervalSeconds = 0.2f;
    constexpr float SoakPerSecond = 0.22f;
    constexpr float PuddleThreshold = 0.35f;
    constexpr float FillPerSecond = 0.18f;
    constexpr float DryPerSecond = 0.028f;
    constexpr float DrainPerSecond = 0.055f;
    constexpr float SnowPerSecond = 0.048f;
    constexpr float SnowMeltPerSecond = 0.039f;
    constexpr float MeltFilmDryPerSecond = 0.032f;

    uint16 WeatherSurface(uint16 Cell)
    {
        const uint8 Type = BridgeWire::PrecipType(Cell);
        const uint16 Height = Cell & BridgeWire::PrecipHeightMask;
        return (Cell & BridgeWire::PrecipValidBit) != 0 && Type != 0 && Type != 3 && Height != 0
            ? Height | (uint16(Type) << 12) : 0;
    }
}

bool FBridgeSurfaceWetness::ReplaceChunk(FIntPoint Position, TConstArrayView<uint16> Precipitation)
{
    check(Precipitation.Num() == ColumnsPerChunk);
    FChunk* History = Chunks.Find(Position);
    bool bHasSurfaces = false;
    bool bClearedMoisture = false;
    const bool bPrecipitationPending = !PendingIntervals.IsEmpty() &&
        PendingIntervals.ContainsByPredicate([](const FInterval& Interval) { return Interval.RainOrDryingSeconds > 0.0f; });
    if (History)
    {
        History->bHasRainHistory = false;
        History->bHasSnowHistory = false;
        History->bCanSoak = false;
        History->bCanAccumulateSnow = false;
    }
    for (int32 Index = 0; Index < ColumnsPerChunk; ++Index)
    {
        const uint16 Column = WeatherSurface(Precipitation[Index]);
        if (!History && Column != 0)
        {
            History = &Chunks.Add(Position, FChunk{});
        }
        if (!History)
        {
            continue;
        }
        FSurface& Surface = History->Surfaces[Index];
        if (Surface.Column != Column)
        {
            bClearedMoisture |= Surface.Moisture != FMoisture{};
            Surface = {{}, Column, bPrecipitationPending};
        }
        bHasSurfaces |= Column != 0;
        TrackSurface(*History, Surface);
    }
    if (!bHasSurfaces)
    {
        Chunks.Remove(Position);
    }
    return bClearedMoisture;
}

bool FBridgeSurfaceWetness::DropChunk(FIntPoint Position)
{
    const FChunk* History = Chunks.Find(Position);
    const bool bClearedMoisture = History && (History->bHasRainHistory || History->bHasSnowHistory);
    Chunks.Remove(Position);
    return bClearedMoisture;
}

void FBridgeSurfaceWetness::Reset()
{
    Chunks.Reset();
    PendingIntervals.Reset();
    PendingSeconds = 0.0f;
    GlobalMoisture = {};
}

void FBridgeSurfaceWetness::ResetMoisture()
{
    PendingIntervals.Reset();
    PendingSeconds = 0.0f;
    GlobalMoisture = {};
    for (auto& Entry : Chunks)
    {
        FChunk& Chunk = Entry.Value;
        Chunk.bHasRainHistory = false;
        Chunk.bHasSnowHistory = false;
        Chunk.bCanSoak = false;
        Chunk.bCanAccumulateSnow = false;
        for (FSurface& Surface : Chunk.Surfaces)
        {
            Surface.Moisture = {};
            Surface.bNewThisInterval = false;
            TrackSurface(Chunk, Surface);
        }
    }
}

void FBridgeSurfaceWetness::IntegrateRain(FMoisture& Moisture, float RainOrDryingSeconds)
{
    if (RainOrDryingSeconds > 0.0f)
    {
        // Only the part of this interval after the soil or rock has soaked starts filling shallow depressions.
        const float UntilPuddles = FMath::Max(0.0f, PuddleThreshold - Moisture.Wetness) / SoakPerSecond;
        Moisture.Wetness = FMath::Min(1.0f, Moisture.Wetness + SoakPerSecond * RainOrDryingSeconds);
        Moisture.Puddles = FMath::Min(1.0f, Moisture.Puddles + FillPerSecond * FMath::Max(0.0f, RainOrDryingSeconds - UntilPuddles));
    }
    else
    {
        Moisture.Wetness = FMath::Max(0.0f, Moisture.Wetness + DryPerSecond * RainOrDryingSeconds);
        Moisture.Puddles = FMath::Max(0.0f, Moisture.Puddles + DrainPerSecond * RainOrDryingSeconds);
    }
}

void FBridgeSurfaceWetness::IntegrateSnow(FMoisture& Moisture, const FInterval& Interval)
{
    const float Before = Moisture.SnowCover;
    const float Rate = Interval.SnowOrMeltSeconds > 0.0f ? SnowPerSecond : SnowMeltPerSecond;
    Moisture.SnowCover = FMath::Clamp(Before + Rate * Interval.SnowOrMeltSeconds, 0.0f, 1.0f);
    const float Melt = FMath::Max(0.0f, Before - Moisture.SnowCover);
    // The film dries even when new snow falls, and is driven only by the snow that actually melted.
    Moisture.SnowMelt = FMath::Clamp(Moisture.SnowMelt + 2.6f * Melt -
        MeltFilmDryPerSecond * Interval.FilmDryingSeconds, 0.0f, 1.0f);
}

void FBridgeSurfaceWetness::TrackSurface(FChunk& Chunk, const FSurface& Surface)
{
    const uint8 Type = BridgeWire::PrecipType(Surface.Column);
    const FMoisture& Moisture = Surface.Moisture;
    Chunk.bHasRainHistory |= Moisture.Wetness > 0.0f || Moisture.Puddles > 0.0f;
    Chunk.bHasSnowHistory |= Moisture.SnowCover > 0.0f || Moisture.SnowMelt > 0.0f;
    Chunk.bCanSoak |= Type == 1 && Moisture.Puddles < 1.0f;
    Chunk.bCanAccumulateSnow |= Type == 2 && Moisture.SnowCover < 1.0f;
}

bool FBridgeSurfaceWetness::AdvanceChunk(FChunk& Chunk) const
{
    if (PendingIntervals.Num() == 1)
    {
        const bool bPrecipitating = PendingIntervals[0].RainOrDryingSeconds > 0.0f;
        const bool bRainChanges = bPrecipitating ? Chunk.bCanSoak : Chunk.bHasRainHistory;
        const bool bSnowChanges = bPrecipitating ? Chunk.bCanAccumulateSnow || Chunk.bHasSnowHistory : Chunk.bHasSnowHistory;
        if (!bRainChanges && !bSnowChanges)
        {
            return false;
        }
    }
    bool bChanged = false;
    Chunk.bHasRainHistory = false;
    Chunk.bHasSnowHistory = false;
    Chunk.bCanSoak = false;
    Chunk.bCanAccumulateSnow = false;
    for (FSurface& Surface : Chunk.Surfaces)
    {
        if (Surface.Column == 0)
        {
            continue;
        }
        if (Surface.bNewThisInterval)
        {
            // The previous surface owned the accumulated precipitation in this interval.
            Surface.bNewThisInterval = false;
        }
        else
        {
            const FMoisture Before = Surface.Moisture;
            if (BridgeWire::PrecipType(Surface.Column) == 1)
            {
                for (const FInterval& Interval : PendingIntervals)
                {
                    IntegrateRain(Surface.Moisture, Interval.RainOrDryingSeconds);
                }
            }
            else
            {
                for (const FInterval& Interval : PendingIntervals)
                {
                    IntegrateSnow(Surface.Moisture, Interval);
                }
            }
            bChanged |= Before != Surface.Moisture;
        }
        TrackSurface(Chunk, Surface);
    }
    return bChanged;
}

bool FBridgeSurfaceWetness::Advance(float DeltaSeconds, float PrecipitationRate, float DryingScale,
    float SnowMeltScale, const FIntRect& ProjectedChunks)
{
    if (DeltaSeconds <= 0.0f)
    {
        return false;
    }
    const bool bPrecipitating = PrecipitationRate > 0.0f;
    const FInterval Interval{
        DeltaSeconds * (bPrecipitating ? PrecipitationRate : -DryingScale),
        DeltaSeconds * (bPrecipitating ? PrecipitationRate : -SnowMeltScale),
        DeltaSeconds * DryingScale,
    };
    IntegrateRain(GlobalMoisture, Interval.RainOrDryingSeconds);
    if (!PendingIntervals.IsEmpty() && (PendingIntervals.Last().RainOrDryingSeconds > 0.0f) == bPrecipitating)
    {
        FInterval& Last = PendingIntervals.Last();
        Last.RainOrDryingSeconds += Interval.RainOrDryingSeconds;
        Last.SnowOrMeltSeconds += Interval.SnowOrMeltSeconds;
        Last.FilmDryingSeconds += Interval.FilmDryingSeconds;
    }
    else
    {
        PendingIntervals.Add(Interval);
    }
    PendingSeconds += DeltaSeconds;
    if (PendingSeconds < WetnessIntervalSeconds)
    {
        return false;
    }

    bool bVisibleChanged = false;
    for (auto& Entry : Chunks)
    {
        bVisibleChanged |= AdvanceChunk(Entry.Value) && ProjectedChunks.Contains(Entry.Key);
    }
    PendingIntervals.Reset();
    PendingSeconds = 0.0f;
    return bVisibleChanged;
}

FBridgeSurfaceWetness::FMoisture FBridgeSurfaceWetness::Sample(FIntPoint Block) const
{
    const FChunk* History = Chunks.Find(FIntPoint(Block.X >> 4, Block.Y >> 4));
    return History ? History->Surfaces[(Block.Y & 15) * 16 + (Block.X & 15)].Moisture : FMoisture{};
}

bool FBridgeSurfaceWetness::ReadChunk(FIntPoint Position, TArrayView<FMoisture> Destination) const
{
    check(Destination.Num() == ColumnsPerChunk);
    if (const FChunk* History = Chunks.Find(Position))
    {
        for (int32 Index = 0; Index < ColumnsPerChunk; ++Index)
        {
            Destination[Index] = History->Surfaces[Index].Moisture;
        }
        return true;
    }
    return false;
}
