#pragma once

#include "CoreMinimal.h"
#include "HAL/IConsoleManager.h"

// Preset policy only: no Viewer, RHI, settings file, console writes, or engine
// state. The host supplies memory snapshots and lazy read-only capabilities.
namespace BridgeQualityPreset
{
    enum EPreset : int32
    {
        PresetPerformance = 0,
        PresetBalanced = 1,
        PresetHigh = 2,
        PresetUltra = 3,
        PresetCinematic = 4,
        PresetRasterHigh = 5,
        PresetCount = 6
    };
    constexpr const TCHAR* PresetNames[] = {
        TEXT("Performance"), TEXT("Balanced"), TEXT("High"), TEXT("Ultra"), TEXT("Cinematic"), TEXT("RasterHigh")
    };
    static_assert(UE_ARRAY_COUNT(PresetNames) == PresetCount);

    // Use the resolved selection, not its visual profile. RasterHigh sorts
    // after Cinematic, and Mac Performance can borrow Cinematic effects.
    constexpr bool AllowsAutomaticLights(int32 PresetId)
    {
        return PresetId == PresetUltra || PresetId == PresetCinematic;
    }

    constexpr int32 VisualTierForPreset(int32 PresetIndex)
    {
        // Map standalone RasterHigh (5) onto High (2) visual/effect tier so weather, sky, cloud, and water
        // subsystems stay within 0..4 and never incur Cinematic (4) costs.
        if (PresetIndex == PresetRasterHigh)
        {
            return PresetHigh;
        }
        return PresetIndex < PresetPerformance ? PresetPerformance
            : (PresetIndex > PresetCinematic ? PresetCinematic : PresetIndex);
    }
    constexpr int32 Automatic = INDEX_NONE;
    constexpr int32 Invalid = -2;
    constexpr uint64 MiB = 1024ull * 1024ull;
    constexpr uint64 GiB = 1024ull * MiB;

    inline int32 Parse(const FString& Raw)
    {
        const FString Value = Raw.TrimStartAndEnd();
        if (Value.Equals(TEXT("Auto"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("Startup"), ESearchCase::IgnoreCase))
        {
            return Automatic;
        }
        // Through 0.29.x numeric 4 selected 2K_HighVisual_40Plus.
        if (Value == TEXT("4") || Value.Equals(TEXT("Baseline"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("2K_HighVisual_40Plus"), ESearchCase::IgnoreCase))
        {
            return PresetHigh;
        }
        if (Value.Equals(TEXT("Raster-High"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("Raster_High"), ESearchCase::IgnoreCase))
        {
            return PresetRasterHigh;
        }
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(PresetNames); ++Index)
        {
            if (Value.Equals(PresetNames[Index], ESearchCase::IgnoreCase) || Value == FString::FromInt(Index))
            {
                return Index;
            }
        }
        return Invalid;
    }

    // Keep the file preference out of ApplyFields. Clearing it must restore the
    // independent console/default value, even in builds without CVar history.
    constexpr bool ResolveVoxelGi(int32 Preference, int32 ConsoleValue, EConsoleVariableFlags Flags)
    {
        return (Preference == INDEX_NONE || (Flags & ECVF_SetByMask) > ECVF_SetByGameOverride
            ? ConsoleValue : Preference) != 0;
    }

    // Capability queries must remain lazy: low-memory paths never query either,
    // and software tracing is not queried when hardware tracing is available.
    template <typename THardware, typename TSoftware>
    int32 ChooseAutomaticPreset(uint64 DedicatedVideoMemory, uint64 LocalBudget,
        THardware&& HardwareTracingAvailable, TSoftware&& SoftwareTracingAvailable)
    {
        const auto AtMost = [](uint64 Bytes, uint64 Limit) { return Bytes > 0 && Bytes <= Limit; };
        if (AtMost(DedicatedVideoMemory, 4 * GiB) ||
            AtMost(LocalBudget, 3 * GiB))
        {
            return PresetPerformance;
        }
        if (!HardwareTracingAvailable())
        {
            return SoftwareTracingAvailable() && FMath::Max(DedicatedVideoMemory, LocalBudget) >= 5 * GiB
                ? PresetBalanced : PresetPerformance;
        }
        if ((DedicatedVideoMemory == 0 && LocalBudget == 0) || AtMost(DedicatedVideoMemory, 6 * GiB) ||
            AtMost(LocalBudget, 5 * GiB))
        {
            return PresetBalanced;
        }
        return PresetHigh;
    }

    struct FResolvedPreset
    {
        int32 Id = Invalid;
        int32 VisualTier = Invalid;

        bool operator==(const FResolvedPreset&) const = default;
    };

    // Keep the selection for reporting and tracing defaults. Only an explicit Mac
    // Performance request takes Cinematic visuals. Auto still has a low-memory tier.
    constexpr FResolvedPreset ResolvePreset(int32 Requested, int32 AutomaticPreset, bool bMac)
    {
        const int32 Id = Requested == Automatic ? AutomaticPreset : Requested;
        return {Id, bMac && Requested == PresetPerformance ? PresetCinematic : Id};
    }

}
