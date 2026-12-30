#include "BridgeWeatherPresentation.h"
#include "BridgeProxySpecular.h"
#include "BridgePrecipitationCodes.h"
#include "BridgeAtmosphereBus.h"
#include "BridgeScenePresentation.h"
#include "BridgeQuality.h"
#include "BridgeUdwWeather.h"
#include "Camera/CameraActor.h"
#include "Components/PointLightComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
    float Hash01(uint32 Seed)
    {
        Seed = (Seed ^ 61u) ^ (Seed >> 16);
        Seed *= 9u;
        Seed ^= Seed >> 4;
        Seed *= 0x27d4eb2du;
        Seed ^= Seed >> 15;
        return float(Seed & 0x00FFFFFFu) / float(0x01000000u);
    }

}

void FBridgeWeatherPresentation::SeedParticles()
{
    constexpr int32 MaxRainPool = 2000;
    constexpr int32 MaxSnowPool = 1400;
    RainParticles.Reset(MaxRainPool);
    for (int32 I = 0; I < MaxRainPool; ++I)
    {
        const float Angle = Hash01(uint32(I * 3 + 11)) * 2.0f * UE_PI;
        const float Radius = FMath::Sqrt(Hash01(uint32(I * 3 + 17))) * 2600.0f; // 26m radius
        const float HeightZ = (Hash01(uint32(I * 3 + 23)) - 0.35f) * 2800.0f;
        RainParticles.Add({
            FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, HeightZ),
            0.82f + 0.38f * Hash01(uint32(I * 5 + 31)),
            Hash01(uint32(I * 7 + 43)) * 6.283185f
        });
    }
    SnowParticles.Reset(MaxSnowPool);
    for (int32 I = 0; I < MaxSnowPool; ++I)
    {
        const float Angle = Hash01(uint32(I * 3 + 101)) * 2.0f * UE_PI;
        const float Radius = FMath::Sqrt(Hash01(uint32(I * 3 + 107))) * 3000.0f; // 30m radius
        const float HeightZ = (Hash01(uint32(I * 3 + 113)) - 0.35f) * 2600.0f;
        SnowParticles.Add({
            FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, HeightZ),
            0.70f + 0.60f * Hash01(uint32(I * 5 + 127)),
            Hash01(uint32(I * 7 + 139)) * 6.283185f
        });
    }

}

bool FBridgeWeatherPresentation::AddOrRefreshStrike(uint32 EntityId, const FVector& PositionMC, uint32 Seed, float Remaining)
{
    for (BridgeWire::FLightningStrike& Existing : ActiveLightningStrikes)
    {
        if (Existing.EntityId == EntityId)
        {
            Existing.PositionMC = PositionMC;
            Existing.Seed = Seed;
            Existing.RemainingSeconds = Remaining;
            Existing.TotalSeconds = FMath::Max(0.12f, Remaining);
            Existing.bUdwVisual = false;
            return false;
        }
    }
    if (ActiveLightningStrikes.Num() >= 8)
    {
        ActiveLightningStrikes.RemoveAt(0);
    }
    ActiveLightningStrikes.Add({EntityId, PositionMC, Seed, Remaining, FMath::Max(0.12f, Remaining)});
    return true;
}

void FBridgeWeatherPresentation::QueueUdwLightning(const FMinecraftLightningEvent& Event)
{
    if (PendingUdwLightning.Num() == 8)
    {
        PendingUdwLightning.RemoveAt(0, EAllowShrinking::No);
    }
    PendingUdwLightning.Add(Event);
}

TOptional<FVector> FBridgeWeatherPresentation::LatestPendingLocation() const
{
    if (!PendingUdwLightning.IsEmpty()) return PendingUdwLightning.Last().WorldLocation;
    return {};
}

void FBridgeWeatherPresentation::ClearUdwMarks()
{
    for (BridgeWire::FLightningStrike& Strike : ActiveLightningStrikes)
    {
        Strike.bUdwVisual = false;
    }
}

TOptional<float> FBridgeWeatherPresentation::PresentedStrikeAge(int64 EntityId, int64 Seed) const
{
    if (const BridgeWire::FLightningStrike* FabStrike = ActiveLightningStrikes.FindByPredicate(
        [&](const BridgeWire::FLightningStrike& Active)
        {
            return Active.bUdwVisual && Active.EntityId == EntityId && Active.Seed == Seed;
        }))
    {
        return FabStrike->TotalSeconds - FabStrike->RemainingSeconds;
    }
    return {};
}

void FBridgeWeatherPresentation::ResetLightning()
{
    ActiveLightningStrikes.Reset();
    Flash = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
}

void FBridgeWeatherPresentation::DispatchPending(FBridgeUdwWeather& Weather)
{
    for (const FMinecraftLightningEvent& Event : PendingUdwLightning)
    {
        if (Weather.RenderLightning(Event))
        {
            for (BridgeWire::FLightningStrike& Strike : ActiveLightningStrikes)
            {
                if (Strike.EntityId == Event.EntityId && Strike.Seed == Event.Seed)
                {
                    Strike.bUdwVisual = true;
                    break;
                }
            }
        }
    }
    PendingUdwLightning.Reset();
}

void FBridgeWeatherPresentation::TickPrecipitation(float DeltaSeconds, const FPrecipitationInput& Input)
{
    using namespace BridgeWire;
    const auto& Environment = Input.Environment;
    const auto& Climate = Input.Climate;
    const auto& AtmosphereBus = Input.AtmosphereBus;
    const auto* Camera = Input.Camera;
    const int32 CameraFrames = Input.CameraFrames;
    const int32 MinY = Input.MinY;
    const bool bUdwPrecipitation = Input.bUdwPrecipitation;
    auto* RainMesh = Input.RainMesh;
    auto* SnowMesh = Input.SnowMesh;
    auto* RainMaterial = Input.RainMaterial;
    auto* SnowMaterial = Input.SnowMaterial;
    if (bUdwPrecipitation || !Environment || !BridgeScene::AllowsWeather(*Environment) ||
        Environment->Medium != BridgeWire::ECameraMedium::Other || CameraFrames == 0 || !Camera)
    {
        RainMesh->SetVisibility(false);
        SnowMesh->SetVisibility(false);
        return;
    }

    // Drive precipitation from global rain when grid data exists so biome boundaries are visible from a distance!
    const float GlobalPrecip = Climate.Overcast();
    const bool bHasGrid = Input.HasGrid();
    const bool bWantRain = (bHasGrid ? GlobalPrecip > 0.04f : Climate.LocalRain() > 0.04f) && RainMaterial != nullptr;
    const bool bWantSnow = (bHasGrid ? GlobalPrecip > 0.04f : Climate.LocalSnow() > 0.04f) && SnowMaterial != nullptr;
    if (!bWantRain && !bWantSnow)
    {
        RainMesh->SetVisibility(false);
        SnowMesh->SetVisibility(false);
        return;
    }

    const float PrecipScale = BridgeQuality::PrecipDensityScale() * AtmosphereBus.WeatherFade *
        AtmosphereBus.BelowCloud * AtmosphereBus.PrecipitationWeight;
    if (PrecipScale <= 0.001f)
    {
        RainMesh->SetVisibility(false);
        SnowMesh->SetVisibility(false);
        return;
    }
    const int32 Tier = BridgeQuality::PresetTier();
    static constexpr int32 TierRainCounts[] = {360, 750, 1950, 1950, 2000};
    static constexpr int32 TierSnowCounts[] = {240, 520, 1350, 1350, 1400};
    const int32 MaxRain = FMath::Min(RainParticles.Num(), FMath::RoundToInt(TierRainCounts[FMath::Clamp(Tier, 0, 4)] * PrecipScale));
    const int32 MaxSnow = FMath::Min(SnowParticles.Num(), FMath::RoundToInt(TierSnowCounts[FMath::Clamp(Tier, 0, 4)] * PrecipScale));

    const FVector CamUE = Camera->GetActorLocation();
    const FVector CamFwd = Camera->GetActorForwardVector();
    const FVector CamRight = Camera->GetActorRightVector();
    const FVector CamUp = Camera->GetActorUpVector();
    const double SunDay = FMath::Clamp(FMath::Cos(double(Environment->SunAngle)), 0.0, 1.0);
    // Match precipitation emissive luminance to current sky EV so streaks stay bright silver in day storms
    // and softly moonlit at night (UProceduralMeshComponent clamps vertex color to [0,1], so luminance is a material scalar).
    const float PrecipLum = FMath::Lerp(2.4f, 180.0f, FMath::Pow(float(SunDay), 0.72f) * FMath::Lerp(1.0f, 0.42f, Climate.Overcast()))
        * (1.0f + AtmosphereBus.SkyFlash * 1.25f);
    if (RainMaterial)
    {
        RainMaterial->SetScalarParameterValue(TEXT("PrecipLuminance"), PrecipLum * 0.85f);
    }
    if (SnowMaterial)
    {
        SnowMaterial->SetScalarParameterValue(TEXT("PrecipLuminance"), PrecipLum * 1.15f);
    }
    const float LightMul = 1.0f;

    const auto WrapBox = [](FVector& Offset, float XYRadius, float ZMin, float ZMax)
    {
        const float SpanZ = ZMax - ZMin;
        while (Offset.Z < ZMin) Offset.Z += SpanZ;
        while (Offset.Z > ZMax) Offset.Z -= SpanZ;
        if (Offset.X * Offset.X + Offset.Y * Offset.Y > XYRadius * XYRadius)
        {
            Offset.X = -Offset.X * 0.92;
            Offset.Y = -Offset.Y * 0.92;
        }
    };

    // --- Build roof-occluded, biome-aware Rain Streaks ---
    if (bWantRain)
    {
        const float Intensity = bHasGrid ? GlobalPrecip : Climate.LocalRain();
        const int32 ActiveCount = FMath::Clamp(FMath::RoundToInt(MaxRain * Intensity), 0, MaxRain);
        // A droplet only partially follows an intense horizontal gust over
        // its short flight. Match the wind reversal across the eye.
        const double Drift = FMath::Lerp(201.0 * AtmosphereBus.WindStrength,
            FMath::Min(2200.0, double(AtmosphereBus.CycloneWind.Size()) * 48.0), double(AtmosphereBus.CycloneWeight));
        const FVector WindDriftUE(Drift * AtmosphereBus.WindDir2D.X, Drift * AtmosphereBus.WindDir2D.Y, -2100.0);
        TArray<FVector> Verts;
        TArray<int32> Tris;
        TArray<FVector2D> UVs;
        TArray<FLinearColor> Colors;
        Verts.Reserve(ActiveCount * 4);
        Tris.Reserve(ActiveCount * 6);
        UVs.Reserve(ActiveCount * 4);
        Colors.Reserve(ActiveCount * 4);

        for (int32 I = 0; I < ActiveCount; ++I)
        {
            FPrecipParticle& P = RainParticles[I];
            P.OffsetUE += WindDriftUE * (P.SpeedScale * DeltaSeconds);
            WrapBox(P.OffsetUE, 2600.0f, -900.0f, 1900.0f);

            const FVector WorldPos = CamUE + P.OffsetUE;
            // Frustum cull behind camera for fast CPU generation
            if (FVector::DotProduct(P.OffsetUE, CamFwd) < -150.0)
            {
                continue;
            }
            const int32 McX = FMath::FloorToInt(-WorldPos.Y * 0.01);
            const int32 McZ = FMath::FloorToInt(WorldPos.X * 0.01);
            int32 TopY = MinY;
            uint8 BiomeType = Climate.LocalRain() > 0.04f ? BridgeWire::PrecipRain : BridgeWire::PrecipNone;
            if (Input.SamplePrecipColumn(McX, McZ, TopY, BiomeType))
            {
                if (BiomeType != BridgeWire::PrecipRain)
                {
                    continue; // Dry in deserts, snowing in snow biomes!
                }
                const double RoofZ = double(TopY) * BridgeWire::BlockSize;
                if (WorldPos.Z < RoofZ + 30.0)
                {
                    continue; // Stopped by roofs, glass ceilings, eaves & trees!
                }
            }
            else if (Climate.LocalRain() <= 0.04f)
            {
                continue;
            }

            const FVector Local = P.OffsetUE;
            const double Dist = Local.Size();
            const FVector StreakDir = WindDriftUE.GetSafeNormal();
            const FVector Side = FVector::CrossProduct(StreakDir, (WorldPos - CamUE).GetSafeNormal()).GetSafeNormal(0.001, CamRight);
            // Distance-compensated streak thickness keeps rain crisp under TSR without subpixel dropout.
            const double HalfW = FMath::Clamp(1.35 + Dist * 0.0009, 1.35, 3.2);
            const double HalfL = 56.0 * P.SpeedScale;
            const int32 Base = Verts.Num();
            Verts.Append({
                Local - Side * HalfW - StreakDir * HalfL,
                Local + Side * HalfW - StreakDir * HalfL,
                Local + Side * HalfW + StreakDir * HalfL,
                Local - Side * HalfW + StreakDir * HalfL
            });
            UVs.Append({FVector2D(0, 0), FVector2D(1, 0), FVector2D(1, 1), FVector2D(0, 1)});
            const float DistFade = 1.0f - FMath::SmoothStep(1500.0f, 2600.0f, float(Dist));
            const float StreakBright = 0.95f * LightMul;
            const FLinearColor Col(0.80f * StreakBright, 0.88f * StreakBright, 0.98f * StreakBright, 0.62f * Intensity * DistFade);
            Colors.Append({Col, Col, Col, Col});
            Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
        }
        if (Verts.Num() > 0)
        {
            RainMesh->SetWorldLocation(CamUE);
            RainMesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, UVs, Colors, {}, false);
            RainMesh->SetVisibility(true);
        }
        else
        {
            RainMesh->SetVisibility(false);
        }
    }
    else
    {
        RainMesh->SetVisibility(false);
    }

    // --- Build roof-occluded, biome-aware Drifting Snowflakes ---
    if (bWantSnow)
    {
        const float Intensity = bHasGrid ? GlobalPrecip : Climate.LocalSnow();
        const int32 ActiveCount = FMath::Clamp(FMath::RoundToInt(MaxSnow * Intensity), 0, MaxSnow);
        TArray<FVector> Verts;
        TArray<int32> Tris;
        TArray<FVector2D> UVs;
        TArray<FLinearColor> Colors;
        Verts.Reserve(ActiveCount * 4);
        Tris.Reserve(ActiveCount * 6);
        UVs.Reserve(ActiveCount * 4);
        Colors.Reserve(ActiveCount * 4);

        for (int32 I = 0; I < ActiveCount; ++I)
        {
            FPrecipParticle& P = SnowParticles[I];
            const float FlutterX = FMath::Sin(Climate.Clock() * 1.4f + P.Phase) * 55.0f;
            const float FlutterY = FMath::Cos(Climate.Clock() * 1.1f + P.Phase * 1.3f) * 55.0f;
            P.OffsetUE += FVector(FlutterX + 74.0 * AtmosphereBus.WindStrength * AtmosphereBus.WindDir2D.X, FlutterY + 74.0 * AtmosphereBus.WindStrength * AtmosphereBus.WindDir2D.Y, -175.0 * P.SpeedScale) * DeltaSeconds;
            WrapBox(P.OffsetUE, 3000.0f, -850.0f, 1750.0f);

            const FVector WorldPos = CamUE + P.OffsetUE;
            if (FVector::DotProduct(P.OffsetUE, CamFwd) < -150.0)
            {
                continue;
            }
            const int32 McX = FMath::FloorToInt(-WorldPos.Y * 0.01);
            const int32 McZ = FMath::FloorToInt(WorldPos.X * 0.01);
            int32 TopY = MinY;
            uint8 BiomeType = Climate.LocalSnow() > 0.04f ? BridgeWire::PrecipSnow : BridgeWire::PrecipNone;
            if (Input.SamplePrecipColumn(McX, McZ, TopY, BiomeType))
            {
                if (BiomeType != BridgeWire::PrecipSnow)
                {
                    continue;
                }
                const double RoofZ = double(TopY) * BridgeWire::BlockSize;
                if (WorldPos.Z < RoofZ + 8.0)
                {
                    continue;
                }
            }
            else if (Climate.LocalSnow() <= 0.04f)
            {
                continue;
            }

            const FVector Local = P.OffsetUE;
            const double HalfS = 3.6 + 2.4 * P.SpeedScale;
            const int32 Base = Verts.Num();
            Verts.Append({
                Local - CamRight * HalfS - CamUp * HalfS,
                Local + CamRight * HalfS - CamUp * HalfS,
                Local + CamRight * HalfS + CamUp * HalfS,
                Local - CamRight * HalfS + CamUp * HalfS
            });
            UVs.Append({FVector2D(0, 0), FVector2D(1, 0), FVector2D(1, 1), FVector2D(0, 1)});
            const float DistFade = 1.0f - FMath::SmoothStep(1800.0f, 3000.0f, float(P.OffsetUE.Size()));
            const FLinearColor Col(0.95f * LightMul, 0.97f * LightMul, 1.0f * LightMul, 0.85f * Intensity * DistFade);
            Colors.Append({Col, Col, Col, Col});
            Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
        }
        if (Verts.Num() > 0)
        {
            SnowMesh->SetWorldLocation(CamUE);
            SnowMesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, UVs, Colors, {}, false);
            SnowMesh->SetVisibility(true);
        }
        else
        {
            SnowMesh->SetVisibility(false);
        }
    }
    else
    {
        SnowMesh->SetVisibility(false);
    }
}

void FBridgeWeatherPresentation::TickLightning(float DeltaSeconds, const FLightningInput& Input)
{
    const auto& Environment = Input.Environment;
    const auto& AtmosphereBus = Input.AtmosphereBus;
    const auto* Camera = Input.Camera;
    const auto* UdwWeather = Input.UdwWeather;
    auto* LightningMesh = Input.LightningMesh;
    auto* LightningLight = Input.LightningLight;
    auto* LightningMaterial = Input.LightningMaterial;
    if (ActiveLightningStrikes.IsEmpty() || !Camera)
    {
        LightningMesh->SetVisibility(false);
        LightningLight->SetVisibility(false);
        Flash = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    for (int32 I = ActiveLightningStrikes.Num() - 1; I >= 0; --I)
    {
        ActiveLightningStrikes[I].RemainingSeconds -= DeltaSeconds;
        if (ActiveLightningStrikes[I].RemainingSeconds <= 0.0f)
        {
            ActiveLightningStrikes.RemoveAtSwap(I);
        }
    }
    const bool bAllowLightningVisual = Environment && BridgeScene::AllowsWeather(*Environment) &&
        AtmosphereBus.WeatherFade >= 0.02f;
    if (ActiveLightningStrikes.IsEmpty() || !Camera || !bAllowLightningVisual)
    {
        LightningMesh->SetVisibility(false);
        LightningLight->SetVisibility(false);
        Flash = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const FVector CamUE = Camera->GetActorLocation();
    TArray<FVector> Verts;
    TArray<int32> Tris;
    TArray<FVector2D> UVs;
    TArray<FLinearColor> Colors;
    FVector AnchorUE = BridgeWire::ToUnreal(ActiveLightningStrikes[0].PositionMC.X,
        ActiveLightningStrikes[0].PositionMC.Y, ActiveLightningStrikes[0].PositionMC.Z) * BridgeWire::BlockSize;

    auto EmitRibbon = [&](const TArray<FVector>& Points, float HalfWidthCm, float Alpha)
    {
        for (int32 S = 0; S + 1 < Points.Num(); ++S)
        {
            const FVector A = Points[S];
            const FVector B = Points[S + 1];
            const FVector Seg = (B - A).GetSafeNormal();
            const FVector ToCam = (CamUE - (AnchorUE + (A + B) * 0.5)).GetSafeNormal();
            const FVector Side = FVector::CrossProduct(Seg, ToCam).GetSafeNormal(0.001, FVector::RightVector);
            const float T0 = float(S) / float(Points.Num() - 1);
            const float T1 = float(S + 1) / float(Points.Num() - 1);
            const float W0 = HalfWidthCm * FMath::Lerp(0.75f, 1.35f, T0);
            const float W1 = HalfWidthCm * FMath::Lerp(0.75f, 1.35f, T1);
            const int32 Base = Verts.Num();
            Verts.Append({A - Side * W0, A + Side * W0, B + Side * W1, B - Side * W1});
            UVs.Append({FVector2D(0, T0), FVector2D(1, T0), FVector2D(1, T1), FVector2D(0, T1)});
            const FLinearColor C(1.0f, 1.0f, 1.0f, Alpha);
            Colors.Append({C, C, C, C});
            Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
        }
    };

    float StrongestFlash = 0.0f;
    FVector StrongestPosUE = AnchorUE;
    float StrongestNativeFlash = 0.0f;
    FVector StrongestLocalPosUE = AnchorUE;
    float StrongestLocalFlash = 0.0f;
    bool bFabGroundLight = false;
    const bool bUdwActive = UdwWeather && UdwWeather->IsReady();
    const bool bUdwProvidesLocalFlash = bUdwActive && UdwWeather->ProvidesLocalLightningFlash();

    for (const BridgeWire::FLightningStrike& Strike : ActiveLightningStrikes)
    {
        const FVector StrikeUE = BridgeWire::ToUnreal(Strike.PositionMC.X, Strike.PositionMC.Y, Strike.PositionMC.Z) * BridgeWire::BlockSize;
        const bool bUdwBolt = bUdwActive && Strike.bUdwVisual;
        if (bUdwBolt && UdwWeather->IsFab())
        {
            // The bus owns the optical pulse. The Minecraft entity can outlive the visible discharge.
            const float Alpha = AtmosphereBus.bSheetLightning ? 0.0f : AtmosphereBus.LightningIntensity;
            if (!bUdwProvidesLocalFlash && Alpha > StrongestLocalFlash &&
                FVector::DistSquared2D(StrikeUE, AtmosphereBus.LightningLocation) < 1.0)
            {
                StrongestLocalFlash = Alpha;
                StrongestLocalPosUE = StrikeUE;
                bFabGroundLight = true;
            }
            continue;
        }
        const float LifeFrac = FMath::Clamp(Strike.RemainingSeconds / FMath::Max(0.05f, Strike.TotalSeconds), 0.0f, 1.0f);
        // High-frequency realistic double-flicker envelope
        const float Flicker = 0.65f + 0.35f * FMath::Sin(LifeFrac * 38.0f + float(Strike.Seed & 15u));
        const float Alpha = FMath::Pow(LifeFrac, 0.55f) * Flicker;
        if (Alpha > StrongestFlash)
        {
            StrongestFlash = Alpha;
            StrongestPosUE = StrikeUE;
        }
        if ((!bUdwBolt || !bUdwProvidesLocalFlash) && Alpha > StrongestLocalFlash)
        {
            StrongestLocalFlash = Alpha;
            StrongestLocalPosUE = StrikeUE;
            bFabGroundLight = false;
        }
        if (bUdwBolt || !LightningMaterial)
        {
            continue;
        }
        StrongestNativeFlash = FMath::Max(StrongestNativeFlash, Alpha);

        // Main jagged bolt from ground impact up into cloud base (1400m ceiling)
        constexpr int32 Segments = 18;
        const FVector RelBase = StrikeUE - AnchorUE;
        TArray<FVector> MainPath;
        MainPath.Reserve(Segments + 1);
        FVector Drift = FVector::ZeroVector;
        for (int32 K = 0; K <= Segments; ++K)
        {
            const float Frac = float(K) / float(Segments);
            const float Z = Frac * 145000.0f; // 1.45 km up to cloud base
            if (K > 0 && K < Segments)
            {
                const float Jitter = 1600.0f * FMath::Sin(Frac * UE_PI);
                Drift.X += (Hash01(Strike.Seed ^ uint32(K * 73 + 1)) - 0.5f) * Jitter;
                Drift.Y += (Hash01(Strike.Seed ^ uint32(K * 97 + 3)) - 0.5f) * Jitter;
            }
            MainPath.Add(RelBase + FVector(Drift.X, Drift.Y, Z));
        }
        const float DistToCamCm = float(FVector::Dist(StrikeUE, CamUE));
        const float MainHalfW = FMath::Clamp(DistToCamCm * 0.0085f, 75.0f, 240.0f);
        EmitRibbon(MainPath, MainHalfW, Alpha);

        // 5 jagged descending branches off the upper/mid trunk
        for (int32 B = 0; B < 5; ++B)
        {
            const int32 StartIdx = 3 + int32(Hash01(Strike.Seed ^ uint32(B * 211 + 19)) * 10.0f);
            TArray<FVector> Branch;
            FVector Cur = MainPath[FMath::Clamp(StartIdx, 2, Segments - 2)];
            Branch.Add(Cur);
            const float DirAngle = Hash01(Strike.Seed ^ uint32(B * 307 + 7)) * UE_TWO_PI;
            const FVector OutDir(FMath::Cos(DirAngle), FMath::Sin(DirAngle), -0.82f);
            for (int32 Step = 1; Step <= 7; ++Step)
            {
                Cur += OutDir * (4400.0f + 1800.0f * Hash01(Strike.Seed ^ uint32(B * 401 + Step * 17)));
                Cur.X += (Hash01(Strike.Seed ^ uint32(B * 509 + Step * 31)) - 0.5f) * 1600.0f;
                Cur.Y += (Hash01(Strike.Seed ^ uint32(B * 613 + Step * 47)) - 0.5f) * 1600.0f;
                Branch.Add(Cur);
            }
            EmitRibbon(Branch, MainHalfW * 0.42f, Alpha * 0.72f);
        }
    }

    const float EnvLumScale = FMath::Exp2(FMath::Clamp(Input.EnvBaseEV, 2.0f, 12.0f) - 9.0f);
    if (!Verts.IsEmpty())
    {
        LightningMesh->SetWorldLocation(AnchorUE);
        LightningMesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, UVs, Colors, {}, false);
        LightningMaterial->SetScalarParameterValue(TEXT("LightningIntensity"),
            StrongestNativeFlash * FMath::Clamp(EnvLumScale * 1.6f, 0.25f, 3.0f));
    }
    if (StrongestLocalFlash > 0.05f)
    {
        LightningLight->SetWorldLocation(StrongestLocalPosUE + FVector(0.0, 0.0, bFabGroundLight ? 2200.0 : 1800.0));
        LightningLight->SetSourceRadius(bFabGroundLight ? 30.0f : 300.0f);
        LightningLight->SetSoftSourceRadius(bFabGroundLight ? 110.0f : 0.0f);
        LightningLight->SetVolumetricScatteringIntensity(bFabGroundLight ? 0.35f : 3.5f);
        LightningLight->SetSpecularScale(FBridgeProxySpecular::Read().Scale(bFabGroundLight ? 0.05f : 1.0f));
        LightningLight->SetIntensity((bFabGroundLight ? 300000.0f : 2400000.0f) *
            FMath::Clamp(EnvLumScale, 0.15f, 2.5f) * StrongestLocalFlash);
    }
    LightningMesh->SetVisibility(!Verts.IsEmpty());
    LightningLight->SetVisibility(StrongestLocalFlash > 0.05f);
    Flash = FVector4f(float(StrongestPosUE.X), float(StrongestPosUE.Y), float(StrongestPosUE.Z), StrongestFlash);
}


#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWeatherPresentationTest,
    "MinecraftUEViewer.Environment.WeatherPresentationState",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWeatherPresentationTest::RunTest(const FString&)
{
    FBridgeWeatherPresentation State;
    State.SeedParticles();
    TestEqual(TEXT("Original rain pool size"), State.RainParticles.Num(), 2000);
    TestEqual(TEXT("Original snow pool size"), State.SnowParticles.Num(), 1400);
    const auto FirstRain = State.RainParticles[0];
    const auto FirstSnow = State.SnowParticles[0];
    State.SeedParticles();
    TestTrue(TEXT("Rain seed is deterministic"), State.RainParticles[0].OffsetUE == FirstRain.OffsetUE
        && State.RainParticles[0].SpeedScale == FirstRain.SpeedScale && State.RainParticles[0].Phase == FirstRain.Phase);
    TestTrue(TEXT("Snow seed is deterministic"), State.SnowParticles[0].OffsetUE == FirstSnow.OffsetUE
        && State.SnowParticles[0].SpeedScale == FirstSnow.SpeedScale && State.SnowParticles[0].Phase == FirstSnow.Phase);

    TestTrue(TEXT("New bolt requests climate flash"), State.AddOrRefreshStrike(1, FVector(1, 2, 3), 8, .1f));
    TestEqual(TEXT("Minimum lifetime envelope"), State.ActiveLightningStrikes[0].TotalSeconds, .12f);
    State.ActiveLightningStrikes[0].bUdwVisual = true;
    TestTrue(TEXT("Presented age exposed read-only"), State.PresentedStrikeAge(1, 8).IsSet());
    TestFalse(TEXT("Refresh does not request climate flash"), State.AddOrRefreshStrike(1, FVector(3, 2, 1), 9, .5f));
    TestFalse(TEXT("New flash must be dispatched again"), State.PresentedStrikeAge(1, 9).IsSet());
    for (uint32 Id = 2; Id <= 9; ++Id)
        State.AddOrRefreshStrike(Id, FVector::ZeroVector, Id, .5f);
    TestEqual(TEXT("Bounded live bolt list"), State.LightningCount(), 8);
    TestEqual(TEXT("Oldest bolt displaced"), State.ActiveLightningStrikes[0].EntityId, 2u);

    for (int32 I = 0; I < 9; ++I)
    {
        FMinecraftLightningEvent Event;
        Event.WorldLocation = FVector(I, 0, 0);
        Event.EntityId = I;
        State.QueueUdwLightning(Event);
    }
    TestEqual(TEXT("Bounded pending queue"), State.PendingUdwLightning.Num(), 8);
    TestEqual(TEXT("FIFO oldest evicted"), State.PendingUdwLightning[0].EntityId, int64(1));
    TestTrue(TEXT("Last strike location is present"), State.LatestPendingLocation().IsSet());
    TestEqual(TEXT("Last location preserved"), State.LatestPendingLocation().GetValue(), FVector(8, 0, 0));
    State.ActiveLightningStrikes[0].bUdwVisual = true;
    State.ClearUdwMarks();
    TestFalse(TEXT("Fallback adapter clears presented flag"), State.ActiveLightningStrikes[0].bUdwVisual);
    State.ClearPending();
    TestFalse(TEXT("Pending location clears"), State.LatestPendingLocation().IsSet());

    State.Flash = FVector4f(1, 2, 3, 4);
    const auto ParticleBeforeReset = State.RainParticles[0];
    State.ResetLightning();
    TestEqual(TEXT("No active bolts after scene reset"), State.LightningCount(), 0);
    TestTrue(TEXT("Flash fully cleared"), State.LightningPosIntensity() == FVector4f(0, 0, 0, 0));
    TestTrue(TEXT("Rain state retained as in old scene reset"), State.RainParticles[0].OffsetUE == ParticleBeforeReset.OffsetUE);
    return !HasAnyErrors();
}
#endif
