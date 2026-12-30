// World-anchored moisture and occupancy. Inputs are read-only, in Minecraft metres.
// The five surface samples are a presentation proxy, not a humidity sensor.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace BridgeLocalCloud
{
    struct FSurface
    {
        float Height = 0;
        float Water = 0;
        float Wetness = 0;
        float Snow = 0;
        bool Known = false;
    };
    struct FSite
    {
        float Height = 0;
        float Water = 0;
        float Wetness = 0;
        float Cold = 0;
        float EastSlope = 0;
        float SouthSlope = 0;
        float Confidence = 0;
    };
    struct FPatch
    {
        float CentreY = 0;
        float HalfHeight = 0;
        float Radius = 0;
        float Amount = 0;
    };
    // Storm contribution for one real-scale site, in MC horizontal axes.
    struct FForcing
    {
        float EastMps = 0, SouthMps = 0;
        float RainWeight = 1;
        float Influence = 0;
    };

    constexpr float Saturate(float X) { return std::clamp(X, 0.f, 1.f); }
    constexpr float Fade(float A, float B, float X)
    {
        const float T = Saturate((X - A) / (B - A));
        return T * T * (3.f - 2.f * T);
    }
    inline uint32_t Hash(int X, int Z, uint64_t Seed)
    {
        uint32_t H = uint32_t(X) * 0x1f123bb5u ^ uint32_t(Z) * 0x5f356495u ^ uint32_t(Seed) ^ uint32_t(Seed >> 32);
        H = (H ^ (H >> 16)) * 0x7feb352du;
        H = (H ^ (H >> 15)) * 0x846ca68bu;
        return H ^ (H >> 16);
    }
    inline float Unit(uint32_t H, int Offset) { return float((H >> Offset) & 255u) * (1.f / 255.f); }

    inline FSite Measure(const FSurface& Centre, const FSurface& East, const FSurface& West,
                         const FSurface& South, const FSurface& North)
    {
        FSite Site;
        int Count = 0;
        for (auto Sample : {Centre, East, West, South, North})
        {
            if (!Sample.Known) continue;
            ++Count;
            Site.Height += Sample.Height;
            Site.Water += Sample.Water;
            Site.Wetness += Sample.Wetness;
            Site.Cold += Sample.Snow;
        }
        if (!Count) return {};
        Site.Height /= Count;
        Site.Water /= Count;
        Site.Wetness /= Count;
        Site.Cold /= Count;
        Site.Confidence = float(Count) * .2f;
        if (East.Known && West.Known) Site.EastSlope = (East.Height - West.Height) / 64.f;
        if (South.Known && North.Known) Site.SouthSlope = (South.Height - North.Height) / 64.f;
        return Site;
    }

    inline FPatch Form(const FSite& Site, uint32_t Key, float Wet, float RainMemory, float Cooling,
                       float WindEast, float WindSouth, float Phase)
    {
        const float W = Site.Confidence;
        const float Water = W * Site.Water;
        const float WindSpeed = std::hypot(WindEast, WindSouth);
        const float Upslope = W * Saturate((Site.EastSlope * WindEast + Site.SouthSlope * WindSouth) /
            std::max(.1f, WindSpeed * .38f));
        const float Humidity = Saturate(.29f + .51f * Wet + .25f * Water - .22f * W * Site.Cold);
        const float AfterRain = std::max(W * Site.Wetness, RainMemory);
        const float Moisture = .35f * Humidity + .20f * AfterRain + .15f * Cooling + .15f * Upslope + .15f * Water;
        const float Shape = Unit(Key, 8);
        const float Lifetime = .62f + .38f * std::sin(Phase + 6.2831853f * Unit(Key, 16));
        const float Gate = Fade(.48f, .75f, Moisture + .18f * (2.f * Unit(Key, 0) - 1.f));
        // The centre follows smoothed terrain only where columns are known.
        // It can intersect a ridge. Unloaded terrain contributes no slope.
        const float Base = 63.f + W * (std::clamp(Site.Height, 45.f, 300.f) - 63.f);
        const float Layer = Unit(Key, 24);
        const float Lift = Layer < .55f ? 90.f + Shape * 102.f :
            (Layer < .91f ? 170.f + Shape * 200.f : 360.f + Shape * 310.f);
        const float Thickness = 35.f + 27.f * Layer + 15.f * Wet;
        return {Base + Lift + 4.f * std::sin(Phase + Shape * 6.28f), Thickness,
            87.f + Shape * 52.f, Gate * Lifetime};
    }
}
