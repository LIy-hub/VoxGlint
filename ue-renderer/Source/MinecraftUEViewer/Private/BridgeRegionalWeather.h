// Renderer-only choices. This layer has no dependencies on actors, assets or transport.
#pragma once

#include <cmath>
#include <string_view>

namespace BridgeRegionalWeather
{
    // Keep the numeric order in sync with McRegionalCloud.ush.
    enum class ECloud : int
    {
        Legacy = -1, Auto, Humilis, Congestus, Stratocumulus, Altocumulus,
        Nimbostratus, Cumulonimbus, Cirrus, Clear
    };

    enum class EWeather : int { Live, Clear, Rain, Storm };
    struct FControls
    {
        ECloud Cloud = ECloud::Auto;
        EWeather Weather = EWeather::Live;
        int Seed = 0;
    };

    constexpr const char* CloudNames[] = {"legacy", "auto", "humilis", "congestus", "sc", "ac", "ns", "cb", "ci", "clear"};
    constexpr const char* WeatherNames[] = {"live", "clear", "rain", "storm"};
    // MC uses metres, UE's sky components use km above the atmosphere tangent.
    // All authored profiles are in km above mean sea level.
    constexpr float GroundY = -160.f;
    constexpr float SeaY = 63.f;
    constexpr float SeaKm = (SeaY - GroundY) * .001f;
    constexpr float BaseProfileKm = 1.60f;
    constexpr float ProfileTraceKm = 50.f;
    constexpr float ViewSampleScale = 4.5f;
    // Horizontal distance is combined with signed vertical distance by max().
    constexpr float VerticalOnlyKm = -1000.f;
    struct FGeometry
    {
        bool Physical = true;
        float HeightKm = 2.35f;
        float TraceKm = ProfileTraceKm;

        constexpr float Scale() const { return Physical ? 1.f : .125f; }
        constexpr float BottomKm() const { return Physical ? SeaKm + BaseProfileKm : (192.f - GroundY) * .001f; }
        constexpr float IceKm() const { return 9.f + (Physical ? SeaKm : 0.f); }
        constexpr float AltitudeKm(float ProfileKm) const
        {
            return BottomKm() + (ProfileKm - BaseProfileKm) * Scale();
        }
        constexpr float Profile(float WorldKm) const
        {
            return BaseProfileKm + (WorldKm - BottomKm()) / Scale();
        }
        constexpr float EyeY(float ProfileKm) const { return GroundY + AltitudeKm(ProfileKm) * 1000.f; }
    };

    // Keep the 1:8 flight study available for paired comparisons. Do not start
    // the legacy orbit acceleration while the camera is in the stratosphere.
    constexpr double OrbitInputY(double Y, bool Physical)
    {
        return Physical && Y > 1000.0 ? (Y < 48000.0 ? 1000.0 : Y - 47000.0) : Y;
    }

    struct FEnvelope
    {
        float Height = 0;
        float Cooldown = 0;
        bool Physical = false;
        bool Deep = false;
        float Advance(float Required, float Dt, bool Metres = false, bool Cyclone = false)
        {
            // These changes invalidate the history. Do not retain a physical
            // shell for several seconds after returning to the flight study.
            if (Metres != Physical || (Deep && !Cyclone))
            {
                Height = Cooldown = 0;
            }
            Physical = Metres;
            Deep = Cyclone;
            // The same frame's global storm inputs determine the conservative
            // bound. Fade the material first, only then release empty volume.
            if (Required > Height) { Height = Required; Cooldown = 3.f; }
            else if (Required < Height && Dt > 0)
            {
                if (Cooldown > 0) Cooldown -= Dt;
                else Height = std::fmax(Required, Height - Dt * 0.65f);
            }
            return Height;
        }
    };

    // Smoothly release a shorter near range as the eye moves away from
    // occupied layers, with a small dead band for camera bob.
    inline float TraceRange(const FGeometry& Geometry, float OutsideM, float NearKm, float PreviousKm,
                            float EyeKm = 0.f)
    {
        // UE measures the far plane from the eye. At 40 km, an oblique ray
        // can travel hundreds of kilometres before even entering the deck.
        // Only extend above the tallest ordinary cell plus the near band.
        // Marching still starts at the sphere intersection with the same cap.
        const float RiseKm = EyeKm - SeaKm - 8.5f;
        if (Geometry.Physical && RiseKm > 0.f && OutsideM >= 480.f)
        {
            const float Far = std::fmin(360.f, ProfileTraceKm + 9.f * RiseKm);
            if (PreviousKm >= ProfileTraceKm && PreviousKm <= 360.f && Far < 360.f &&
                std::abs(Far - PreviousKm) < .75f) return PreviousKm;
            return std::round(Far);
        }
        const float X = std::fmin(1.f, std::fmax(0.f, OutsideM / (480.f * Geometry.Scale())));
        const float Target = NearKm + (ProfileTraceKm - NearKm) * X * X * (3.f - 2.f * X);
        const float Last = PreviousKm / Geometry.Scale();
        if (X > 0.f && X < 1.f && Last >= NearKm && Last <= ProfileTraceKm && std::abs(Target - Last) < .75f)
            return PreviousKm;
        return std::round(Target) * Geometry.Scale();
    }

    // Selected from 160 views at the same sun, lens and weather time.
    // Keep the wet front in the same coordinates when the fair bias fades out.
    struct FLook { int Seed; float CoverBias, MiddleGain, IceGain; };
    constexpr FLook FairSky(int Seed)
    {
        if (Seed == 0 || Seed == 63) return {63, -.018f, .80f, .68f}; // separated turrets
        if (Seed == 11) return {11, -.025f, .78f, .82f};              // open sky
        if (Seed == 87) return {87, -.012f, .88f, .54f};              // layered banks
        return {Seed, 0.f, 1.f, 1.f};
    }

    constexpr float LodDistanceScale(int Tier, int Mode)
    {
        if (Mode <= 0) return 0.f;
        const float Rate = Tier <= 1 ? 1.30f : Tier == 2 ? 1.f : Tier == 3 ? .8f : .65f;
        return Mode == 1 ? Rate : Rate * 1.6f;
    }

    inline bool SetControl(FControls& Controls, std::string_view Key, std::string_view Value)
    {
        if (Key == "cloud")
        {
            int Index = -1;
            for (const char* Name : CloudNames)
            {
                if (Value == Name) { Controls.Cloud = static_cast<ECloud>(Index); return true; }
                ++Index;
            }
        }
        if (Key == "weather")
        {
            int Index = 0;
            for (const char* Name : WeatherNames)
            {
                if (Value == Name) { Controls.Weather = static_cast<EWeather>(Index); return true; }
                ++Index;
            }
        }
        if (Key == "seed" && !Value.empty())
        {
            int Seed = 0;
            for (char Digit : Value)
            {
                if (Digit < '0' || Digit > '9') return false;
                Seed = 10 * Seed + (Digit - '0');
                if (Seed > 65535) return false;
            }
            Controls.Seed = Seed;
            return true;
        }
        return false;
    }

    struct FTarget { float GlobalRain, Thunder, Rain, Snow, Surface; };

    inline FTarget ResolveTarget(EWeather Mode, bool bAllowed, FTarget Live)
    {
        if (!bAllowed || Mode == EWeather::Live) return Live;
        if (Mode == EWeather::Clear) return {};
        const float Wet = Mode == EWeather::Storm ? 1.0f : 0.80f;
        // A cold biome keeps snow. The authoritative precipitation grid still
        // decides which columns can actually receive rain or snow.
        const bool bSnow = Live.Snow > Live.Rain;
        return {Wet, Mode == EWeather::Storm ? 1.f : 0.f, bSnow ? 0.f : Wet, bSnow ? Wet : 0.f, Wet};
    }

    struct FPlan
    {
        bool bRegional;
        bool bVolume;
        bool bCirrus;
        bool bPlane;
        float TopKm;
        FGeometry Geometry;
        float WetTopProfileKm; // potential wet cells, independent of haze and envelope hysteresis
        float TowerLift;       // regional storm strength, not the player's rain column
    };

    inline float Precipitation(float Overcast)
    {
        const float T = std::fmin(1.f, std::fmax(0.f, (Overcast - .10f) / (.95f - .10f)));
        return T * T * (3.f - 2.f * T);
    }

    // External backends and fixtures keep their own selection. Quality stays
    // authoritative for the cost of volume rendering even in an isolated view.
    inline FPlan Resolve(ECloud Mode, int Layers, bool bVolumeBudget, float Overcast, float Thunder,
                         bool Physical = true, bool Cyclone = false)
    {
        const bool bAuto = Mode == ECloud::Auto;
        const bool bVolume = bVolumeBudget && Mode < ECloud::Cirrus;
        const bool bIce = Mode == ECloud::Cirrus || (bAuto && Layers >= 3);
        const float Tops[] = {3.90f, 2.60f, 3.90f, 2.50f, 3.95f, 3.80f, 7.90f, 9.00f, 0.00f};
        float Top = Mode == ECloud::Legacy ? 3.10f : Tops[int(Mode)];
        float WetTop = 0.f;
        const float Rain = Precipitation(Overcast);
        float Lift = Mode == ECloud::Cumulonimbus ? 1.f : 0.f;
        if (bAuto)
        {
            const float Fair = Layers >= 2 ? 3.95f : 3.90f;
            // Effective deck for shadows and haze, never used for ray clipping.
            const float Wet = std::fmin(1.f, std::fmax(0.f, (Rain - .36f) / .62f));
            Lift = std::fmax(Thunder, .62f * Wet * Wet * (3.f - 2.f * Wet));
            const float Blend = std::fmin(1.f, Lift * 6.f);
            Top = Fair + (7.90f - 1.45f * (1.f - Lift) - Fair) * Blend;
            // Nimbus survives zero fair coverage. A new tower can already
            // contribute above the smoothed light height at very low lift.
            // McRegionalTower ceiling <= 7.79 km, billow + lobe <= .27 km.
            if (Overcast > 0.f) WetTop = 3.80f;
            if (Lift > 0.f) WetTop = std::fmin(7.82f, 8.061f - 1.45f * (1.f - Lift));
            if (Cyclone) WetTop = 17.8f;
        }
        FGeometry Geometry;
        Geometry.Physical = Physical;
        Geometry.TraceKm = (Cyclone ? 330.f : ProfileTraceKm) * Geometry.Scale();
        // The shader admits towers wherever the global permit is positive,
        // including cells far from the player. Bound their maximum possible
        // height, never just the local column or the mean weather deck.
        const bool CanTower = Mode == ECloud::Cumulonimbus ||
            (bAuto && (Thunder > 0.f || Rain > .36f));
        float Upper = CanTower ? 7.90f : Top;
        if (bAuto && Cyclone) Upper = Top = 17.8f;
        Geometry.HeightKm = (Physical || Cyclone ? std::fmax(.10f, Upper - BaseProfileKm) : 6.30f) * Geometry.Scale();
        if (Mode >= ECloud::Auto && Mode <= ECloud::Cumulonimbus)
            Top = Geometry.AltitudeKm(Top);
        if (Mode == ECloud::Cirrus) Top = Geometry.IceKm();
        return {Mode != ECloud::Legacy, bVolume, bIce, !bVolumeBudget && bAuto, Top, Geometry, WetTop, Lift};
    }

    // A deck is not necessarily filled. In particular, a camera between the
    // lower and middle layers should not inherit the nearest tier of a tower.
    inline float OutsideMetres(ECloud Mode, const FPlan& Plan, float EyeKm, float Coverage, float Middle,
                               float TowerGap = VerticalOnlyKm)
    {
        const auto& Geo = Plan.Geometry;
        const float Z = Geo.Profile(EyeKm);
        const bool All = Mode == ECloud::Auto;
        float D = 1000.f;
        auto Interval = [&](float Base, float Top, float Gap = VerticalOnlyKm)
        {
            D = std::fmin(D, std::fmax(Gap, std::fmax(Base - Z, Z - Top)));
        };
        if (Mode == ECloud::Humilis) Interval(1.70f, 2.60f);
        if (Mode == ECloud::Congestus || (All && Coverage > 0.f)) Interval(1.65f, 3.90f);
        if (Mode == ECloud::Stratocumulus || (All && Coverage > 0.f)) Interval(1.60f, 2.50f);
        if (Mode == ECloud::Altocumulus || (All && Middle > 0.f)) Interval(3.20f, 3.95f);
        if (Mode == ECloud::Nimbostratus) Interval(1.60f, 3.80f);
        if (Mode == ECloud::Cumulonimbus) Interval(1.60f, 7.90f, TowerGap);
        if (All && Plan.WetTopProfileKm > 0.f)
        {
            // Even a large gap between towers can contain a full rain deck.
            Interval(1.60f, 3.80f);
            if (Plan.WetTopProfileKm > 3.80f) Interval(1.60f, Plan.WetTopProfileKm, TowerGap);
        }
        return D * 1000.f * Geo.Scale();
    }

    // The 64³ lattice repeats at 256 km. Three UE X and one UE Y periods per
    // Minecraft clock wrap give a continuous 9.37 m/s trajectory, even on seek.
    inline double Phase(double Seconds)
    {
        const double Days = Seconds / 86400.0;
        return Days - std::floor(Days);
    }

    struct FAdvection
    {
        double XKm, YKm;
        float XMps, YMps;
    };
    inline FAdvection Wind(double Day, float SpeedMps, bool Physical)
    {
        // The environment clock wraps daily. Round the integrated distance to
        // whole lattice periods, retaining the requested speed at midnight and
        // smoothly compensating through the day. Direction is in UE XY.
        const double Angle = Day * 6.283185307179586;
        const double Wave = std::sin(Angle) / 6.283185307179586;
        const double Speed = std::fmax(0., std::fmin(60., double(SpeedMps)));
        const double RequestX = Physical ? Speed * 86.4 * (3. / std::sqrt(10.)) : 768.;
        const double RequestY = Physical ? RequestX / 3. : 256.;
        auto Axis = [&](double Requested, float& Current)
        {
            const double Base = 256.0 * std::round(Requested / 256.);
            Current = float((Base + (Requested - Base) * std::cos(Angle)) / 86.4);
            return Base * Day + (Requested - Base) * Wave;
        };
        FAdvection Flow{};
        Flow.XKm = Axis(RequestX, Flow.XMps);
        Flow.YKm = Axis(RequestY, Flow.YMps);
        return Flow;
    }

    // A broad phase for the view budget only. Do not clip the cloud shell,
    // sun, or reflections to this estimate. Match McRegionalTower's tilted
    // 8 km grid, but admit turbulent edges without sampling a volume on CPU.
    inline float TowerGapKm(const FPlan& Plan, float EyeKm, int Seed, double McX, double McZ,
                            double Day, const FAdvection& Flow)
    {
        const float Z = Plan.Geometry.Profile(EyeKm);
        if (!Plan.bVolume || !Plan.Geometry.Physical || Plan.TowerLift <= 0.f ||
            Plan.WetTopProfileKm > 7.90f || Z < .70f || Z > 8.80f ||
            (Plan.WetTopProfileKm > 0.f && Z <= 3.80f)) return VerticalOnlyKm;
        auto Frac = [](float A) { return A - std::floor(A); };
        auto Smooth = [](float A, float B, float V)
        {
            const float T = std::fmax(0.f, std::fmin(1.f, (V - A) / (B - A)));
            return T * T * (3.f - 2.f * T);
        };
        // Radial lower bound outside an ellipse. The margin covers typical
        // displacement from the moisture and puff textures.
        auto Gap = [](float X, float Y, float Rx, float Ry)
        {
            const float U = X / Rx, V = Y / Ry;
            return std::fmin(Rx, Ry) * (std::sqrt(U * U + V * V) - 1.f) - .86f;
        };
        const float Key = float(FairSky(Seed).Seed);
        const float Tilt = (Z - BaseProfileKm) * (1.f + .72f * Plan.TowerLift);
        const float X = float(std::remainder(McZ * .001 - Flow.XKm, 256.)) + 256.f * Frac(Key * .618034f) - .112f * Tilt;
        const float Y = float(std::remainder(-McX * .001 - Flow.YKm, 256.)) + 256.f * Frac(Key * .414214f) - .032f * Tilt;
        const float Phase01 = Frac(float(86400. * Day) / 1200.f);
        const int I = int(std::round(X / 8.f)), J = int(std::round(Y / 8.f));
        float Best = 1.2f;
        // Neighbours beyond these nine nodes are at least 12 km away.
        for (int Row = J - 1; Row <= J + 1; ++Row)
        for (int Col = I - 1; Col <= I + 1; ++Col)
        {
            const float IdX = float(unsigned(Col) & 31u), IdY = float(unsigned(Row) & 31u);
            float A = Frac(IdX * .1031f + .17f), B = Frac(IdY * .1030f + .17f), C = Frac(IdX * .0973f + .17f);
            const float Dot = A * (B + 33.33f) + B * (C + 33.33f) + C * (A + 33.33f);
            A += Dot;
            B += Dot;
            C += Dot;
            const float R = Frac((A + B) * C), S = Frac((A + C) * B), T = Frac((B + C) * A);
            const float Age = Frac(Phase01 + T + .42f * (R - S));
            const float Up = Smooth(.04f, .38f, Age) * (1.f - Smooth(.66f, .96f, Age));
            const float Top = 4.60f + 2.90f * R + .29f * S - 1.55f * (1.f - Up);
            const float Peak = Top - 1.45f * (1.f - Plan.TowerLift);
            const float Vertical = std::fmax(Z - Peak - .271f, (.10f - Up) * 12.f);
            if (Vertical >= Best) continue;
            const float H = std::fmax(0.f, std::fmin(1.f, (Z - 1.60f) / (Top - 1.60f)));
            const float Lift = H * H * (3.f - 2.f * H);
            const float U = X - Col * 8.f - 3.8f * (R - .5f), V = Y - Row * 8.f - 3.8f * (S - .5f);
            const float Dx = (.27f + .86f * T) * Lift, Dy = (1.74f * S - .87f) * Lift;
            const float Width = 1.28f - .53f * Lift + .24f * Smooth(.65f, .92f, H);
            float D = Gap(U - Dx, V - Dy, (1.29f + 1.40f * S) * Width, (1.29f + 1.40f * R) * Width);
            const float Flank = 1.58f + .77f * T;
            const float Left = Gap(U + Flank - .52f * Dx, V + 2.44f * R - 1.22f - .52f * Dy, 1.76f, 1.47f);
            const float Right = Gap(U - .62f * Flank - .73f * Dx, V - 1.23f - .83f * S - .73f * Dy, 1.48f, 1.66f);
            D = std::fmin(D, std::fmax(Left, (H - .66f - .27f * S) * (Top - 1.60f)));
            D = std::fmin(D, std::fmax(Right, (H - .41f - .29f * T) * (Top - 1.60f)));
            const float Spread = Smooth(.38f, .60f, Age) * (1.f - Smooth(.65f, .89f, Age)) * Smooth(.46f, .86f, R);
            const float Shelf = Gap(U - 1.69f * Spread, V - (1.22f * S - .61f) * Spread, 3.18f + 1.16f * T, 1.41f + 1.23f * R);
            // Peak loss at the edge is .86 + .27 km. Allow another 200 m
            // under the shelf to switch sampling before crossing the rim.
            const float ShelfBase = 1.60f + .75f * (Peak - 1.60f - 1.13f) - .20f;
            D = std::fmin(D, std::fmax(Shelf, std::fmax(ShelfBase - Z, (.10f - Spread) * 12.f)));
            Best = std::fmin(Best, std::fmax(D, Vertical));
        }
        return Best;
    }

    // Command line and live console dispatch are implemented in the UE adapter.
    const FControls& ReadControls();
}
