#pragma once

namespace BridgeLightingPolicy
{
    constexpr int ResolveTracing(int Request, bool Hardware, bool Software)
    {
        if (Request == 1 && Hardware) return 1;
        return (Request == 1 || Request == 2) && Software ? 2 : 0;
    }

    struct FVoxelBudget
    {
        int Downsample;
        int DiffuseRays;
        int TraceBlocks;
        int CachePeriod;
        int ProbeRays;
        int FilterPasses;
        int DiffuseFrames;
        int GlossyFrames;
    };

    // Keep traversal precision and the world cache footprint independent of camera speed.
    constexpr FVoxelBudget VoxelBudget(int Tier, bool Travel)
    {
        if (Tier >= 4) return {2, 3, 32, 4, 4, 3, 20, 16};
        if (Tier == 3) return {2, 2, 28, 8, 3, 3, 16, 14};
        if (Travel) return {3, 1, 16, 32, 2, 2, 7, 5};
        if (Tier == 2) return {2, 1, 24, 16, 2, 3, 10, 12};
        return {3, 1, 18, 16, 2, 2, 10, 12};
    }

    // Only limit preset-driven cloud ray counts. Preserve the render target, cloud
    // layers, reprojection and any explicit quality choice during a budget change.
    constexpr bool ReduceClouds(int Tier, bool Software, bool Travel, bool PresetClouds)
    {
        return Software && Travel && PresetClouds && (Tier == 1 || Tier == 2);
    }

    // The High Metal cloud material benefits from skipping one extra step in air.
    // Do so only during the existing overload response, never on a stationary shot.
    constexpr int CloudEmptyStep(int Tier, bool Mac, bool TravelClouds)
    {
        return Mac && Tier == 2 && TravelClouds ? 2 : 1;
    }

    // Accumulate completed GPU time. Mild overload only trims default cloud samples.
    // Keep the higher-cost GI transition behind a second, independent threshold.
    struct FTravelBudget
    {
        double PressureMs = 0;
        double CloudPressureMs = 0;
        bool Limited = false;
        bool CloudsLimited = false;

        constexpr void Sample(double Speed, double GpuMs, double TargetMs, bool AllowClouds = false)
        {
            if (!(GpuMs > 0 && GpuMs < 250 && TargetMs > 0)) return;
            if (!AllowClouds)
            {
                CloudPressureMs = 0;
                CloudsLimited = false;
            }
            else if (Speed >= 10 && GpuMs > TargetMs)
            {
                CloudPressureMs += GpuMs;
                if (CloudPressureMs >= 320)
                {
                    CloudsLimited = true;
                    CloudPressureMs = 320;
                }
            }
            else if (!CloudsLimited || Speed < 6 || GpuMs < TargetMs * .76)
            {
                CloudPressureMs -= GpuMs * .4;
                if (CloudPressureMs <= 0)
                {
                    CloudPressureMs = 0;
                    CloudsLimited = false;
                }
            }
            if (Speed >= 10 && GpuMs > TargetMs * (CloudsLimited ? 1.04 : 1.1))
            {
                PressureMs += GpuMs;
                if (PressureMs >= 400)
                {
                    Limited = true;
                    PressureMs = 400;
                }
            }
            else if (!Limited || Speed < 6 || GpuMs < TargetMs * 0.85)
            {
                PressureMs -= GpuMs * 0.5;
                if (PressureMs <= 0)
                {
                    PressureMs = 0;
                    Limited = false;
                }
            }
        }
    };
}
