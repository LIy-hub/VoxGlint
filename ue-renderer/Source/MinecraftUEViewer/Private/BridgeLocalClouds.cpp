#include "BridgeLocalClouds.h"
#include "BridgeAtmosphereBus.h"
#include "BridgeCycloneRegion.h"
#include "BridgeEnvironmentLog.h"
#include "BridgeWire.h"
#include "Engine/StaticMesh.h"
#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/Material.h"
#include "MaterialShared.h"
#include "ShaderCore.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"

namespace
{
    TAutoConsoleVariable<int32> CVarLocalClouds(TEXT("mcue.Clouds.Local"), 1,
        TEXT("Allow local valley clouds at real scale when native volumetric fog is enabled (default on)."));
    TAutoConsoleVariable<int32> CVarLocalFixture(TEXT("mcue.Clouds.Valley"), 0,
        TEXT("Use a single reproducible volume at ValleyX, ValleyY, ValleyZ instead of natural patches."));
    TAutoConsoleVariable<int32> CVarValleyX(TEXT("mcue.Clouds.ValleyX"), -58, TEXT("Fixture centre in MC blocks (east)."));
    TAutoConsoleVariable<int32> CVarValleyY(TEXT("mcue.Clouds.ValleyY"), 231, TEXT("Fixture height in MC blocks (up)."));
    TAutoConsoleVariable<int32> CVarValleyZ(TEXT("mcue.Clouds.ValleyZ"), -72, TEXT("Fixture centre in MC blocks (south)."));
    TAutoConsoleVariable<float> CVarLocalBounce(TEXT("mcue.Clouds.LocalBounce"), 1.f,
        TEXT("Multiple scattering approximation for low clouds, 0..3. Direct lighting remains native."));
    constexpr int32 TileMetres = 160;
    constexpr int32 Range = 4;

    BridgeLocalCloud::FSite InterpolateSite(const BridgeLocalCloud::FSite& A, const BridgeLocalCloud::FSite& B, float T)
    {
        // Fade the contribution of missing columns instead of treating them as sea level.
        if (B.Confidence == 0)
        {
            auto Next = A;
            Next.Confidence *= 1.f - T;
            return Next;
        }
        if (A.Confidence < .001f)
        {
            auto Next = B;
            Next.Confidence *= T;
            return Next;
        }
        return {FMath::Lerp(A.Height, B.Height, T), FMath::Lerp(A.Water, B.Water, T),
            FMath::Lerp(A.Wetness, B.Wetness, T), FMath::Lerp(A.Cold, B.Cold, T),
            FMath::Lerp(A.EastSlope, B.EastSlope, T), FMath::Lerp(A.SouthSlope, B.SouthSlope, T),
            FMath::Lerp(A.Confidence, B.Confidence, T)};
    }
}

void FBridgeLocalClouds::Prepare()
{
    if (bRequested || !CVarLocalClouds.GetValueOnGameThread()) return;
    bRequested = true;
    Hull.Reset(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Medium.Reset(LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/CloudStudy/M_LocalCloud.M_LocalCloud")));
    if (!Hull.IsValid() || !Medium.IsValid() || !Medium->GetMaterial() ||
        Medium->GetMaterial()->MaterialDomain != MD_Volume)
    {
        Medium.Reset();
        UE_LOG(LogMinecraftBridgeEnvironment, Warning, TEXT("Local cloud volume assets unavailable."));
        return;
    }
#if WITH_EDITOR
    // UE can defer compiling a material until its first draw. The hull must
    // never draw the opaque fallback, so submit its jobs before registration
    // and poll on subsequent frames. Do not FinishCompilation on a flight.
    if (auto* Resource = Medium->GetMaterialResource(GMaxRHIShaderPlatform))
    {
        if (!Resource->IsGameThreadShaderMapComplete())
            Resource->SubmitCompileJobs_GameThread(EShaderCompileJobPriority::High);
    }
#endif
    UE_LOG(LogMinecraftBridgeEnvironment, Display, TEXT("LocalCloud prepared mesh=%d material=%d"),
        int32(!Hull->IsCompiling()), int32(Medium->IsComplete()));
}

void FBridgeLocalClouds::FTile::Release()
{
    if (UStaticMeshComponent* Component = Mesh.Get()) Component->DestroyComponent();
    Mesh.Reset();
    Material.Reset();
}

void FBridgeLocalClouds::Reset()
{
    for (auto& Pair : Tiles) Pair.Value.Release();
    Tiles.Reset();
    LastCentre = FIntPoint(MAX_int32, MAX_int32);
    Count = 0;
    TimeToRefresh = 0.f;
}

int32 FBridgeLocalClouds::Update(AActor& Owner, const FBridgeAtmosphereBus& Bus, FVector CameraMC, uint64 Seed,
    bool bEnabled, float Dt, int32 Tier, const FBridgeCycloneRegion& Cyclone, FSample Sample)
{
    using namespace BridgeLocalCloud;
    static const auto* Fog = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricFog"));
    if (!bEnabled || !Fog || Fog->GetInt() <= 0 || !CVarLocalClouds.GetValueOnGameThread() ||
        CameraMC.Y > 1450. || CameraMC.Y < -250.)
    {
        if (!Tiles.IsEmpty()) Reset();
        return 0;
    }
    const int32 Fixture = CVarLocalFixture.GetValueOnGameThread() != 0;
    const FIntPoint Centre(FMath::RoundToInt(CameraMC.X / TileMetres), FMath::RoundToInt(CameraMC.Z / TileMetres));
    if (Fixture != LastFixture) { Reset(); LastFixture = Fixture; }
    TimeToRefresh -= Dt;
    const bool bRefresh = TimeToRefresh <= 0.f || Centre != LastCentre;
    if (bRefresh)
    {
        TimeToRefresh = .5f;
        LastCentre = Centre;
        for (auto It = Tiles.CreateIterator(); It; ++It)
        {
            const FIntPoint D = It.Key() - Centre;
            if (!Fixture && FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) > Range)
            {
                It.Value().Release();
                It.RemoveCurrent();
            }
        }
    }

    const float Phase = float(UE_TWO_PI * FMath::Frac(BridgeRegionalWeather::Phase(Bus.Clock) * 144.));
    const float Alpha = 1.f - FMath::Exp(-Dt * .7f);
    const auto& Wind = Bus.CloudWind;
    const float Lift = Bus.SunDirection.Z;
    const float Cooling = 1.f - FMath::SmoothStep(.04f, .46f, FMath::Abs(Lift));
    const float SkyFill = FMath::Clamp(CVarLocalBounce.GetValueOnGameThread(), 0.f, 3.f) *
        FMath::SmoothStep(-.08f, .12f, Lift) * (.18f + .82f * FMath::SmoothStep(.08f, .78f, Lift)) *
        (1.f - .68f * Bus.Overcast) * (1.f - .46f * Bus.Thunder) * Bus.OutdoorScattering;
    Count = 0;
    // A bounded set of independent, smooth-edged cells. No occupancy, no
    // volume mesh or extra fog-enable request. Native frustum and slice
    // culling operate on each box before its volume material runs.
    const int32 N = Fixture ? 0 : Range;
    for (int32 J = -N; J <= N; ++J)
    for (int32 I = -N; I <= N; ++I)
    {
        const FIntPoint Id = Fixture ? FIntPoint(0, 0) : Centre + FIntPoint(I, J);
        FTile& Tile = Tiles.FindOrAdd(Id);
        const uint32 Key = Fixture ? 3417u : Hash(Id.X, Id.Y, Seed ^ 0x95eb65d7u);
        const int32 X = Fixture ? CVarValleyX.GetValueOnGameThread() : Id.X * TileMetres + int32(Unit(Key, 16) * 90.f) - 45;
        const int32 Z = Fixture ? CVarValleyZ.GetValueOnGameThread() : Id.Y * TileMetres + int32(Unit(Key, 8) * 90.f) - 45;
        const bool bNew = !Tile.bMeasured;
        if (bRefresh || bNew)
        {
            if (!Fixture)
            {
                const auto Site = Measure(Sample(X,Z), Sample(X+32,Z), Sample(X-32,Z), Sample(X,Z+32), Sample(X,Z-32));
                Tile.Site = bNew ? Site : InterpolateSite(Tile.Site, Site, .22f);
                Tile.Forcing = Cyclone.LowCloudForcing(X, Z);
            }
            Tile.bMeasured = true;
        }
        const auto& Local = Tile.Forcing;
        const float East = FMath::Lerp(-Wind.YMps, Local.EastMps, Local.Influence);
        const float South = FMath::Lerp(Wind.XMps, Local.SouthMps, Local.Influence);
        const auto Patch = Fixture ? FPatch{float(CVarValleyY.GetValueOnGameThread()), 68.f, 139.f, 1.f} :
            Form(Tile.Site, Key, Bus.Overcast * Local.RainWeight, Bus.RecentRainEnergy, Cooling, East, South, Phase);
        const FVector CentreMC(X, Patch.CentreY, Z);
        const float Distance = float(FVector::Distance(CentreMC, CameraMC));
        const float Target = Patch.Amount * (1.f - Fade(390.f, 545.f, Distance)) * Bus.OutdoorScattering;
        Tile.Amount = bNew || Fixture ? Target : FMath::Lerp(Tile.Amount, Target, Alpha);
        if (Tile.Amount < .012f || Distance > 610.f)
        {
            if (Tile.Mesh.IsValid()) Tile.Release();
            continue;
        }
        UStaticMeshComponent* Mesh = Tile.Mesh.Get();
        UMaterialInstanceDynamic* Material = Tile.Material.Get();
        const FVector Location = Owner.GetActorTransform().TransformPosition(
            BridgeWire::ToUnreal(X, Patch.CentreY, Z) * BridgeWire::BlockSize);
        const FVector Extent(Patch.Radius, Patch.Radius * .86f, Patch.HalfHeight);
        if (!Mesh || !Material)
        {
            Tile.Release();
            Prepare();
            auto* Cube = Hull.Get();
            auto* Base = Medium.Get();
            // A missing volume shader would draw the opaque default material
            // on the injection hull. Defer registration without a render fence.
            if (!Cube || Cube->IsCompiling() || !Base || !Base->IsComplete()) continue;
            Mesh = NewObject<UStaticMeshComponent>(&Owner, NAME_None, RF_Transient);
            Mesh->SetMobility(EComponentMobility::Movable);
            Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Mesh->SetGenerateOverlapEvents(false);
            Mesh->SetCanEverAffectNavigation(false);
            Mesh->SetCastShadow(false);
            Mesh->SetAffectDistanceFieldLighting(false);
            Mesh->SetVisibleInRayTracing(false);
            Mesh->SetStaticMesh(Cube);
            Material = UMaterialInstanceDynamic::Create(Base, Mesh);
            Mesh->SetMaterial(0, Material);
            Tile.Mesh = Mesh;
            Tile.Material = Material;
            Mesh->SetWorldScale3D(Extent * 2.);
            Mesh->SetWorldLocation(Location);
            Mesh->RegisterComponentWithWorld(Owner.GetWorld());
        }
        else
        {
            if (!Mesh->GetComponentLocation().Equals(Location, 8.)) Mesh->SetWorldLocation(Location);
            // The moisture front also changes thickness. Keep voxelization
            // bounds conservative when the updraft grows.
            if (!Mesh->GetComponentScale().Equals(Extent * 2., .25)) Mesh->SetWorldScale3D(Extent * 2.);
        }
        Material->SetVectorParameterValue(TEXT("LocalBox"),
            FLinearColor(float(Location.X), float(Location.Y), float(Location.Z), float(Key % 256u)));
        Material->SetVectorParameterValue(TEXT("LocalExtent"),
            FLinearColor(float(Extent.X), float(Extent.Y), float(Extent.Z), Tile.Amount));
        Material->SetVectorParameterValue(TEXT("LocalLight"),
            FLinearColor(Bus.SunDirection.X, Bus.SunDirection.Y, Bus.SunDirection.Z, SkyFill));
        // The slowest octave spans 4 x 64 cells x 16 m. A 256 km weather
        // period advances the low layer by exactly 16 of these periods.
        Material->SetVectorParameterValue(TEXT("LocalFlow"),
            FLinearColor(float(FMath::Fmod(Wind.XKm * 256., 4096.)), float(FMath::Fmod(Wind.YKm * 256., 4096.)),
                Phase, float(Tier)));
        ++Count;
    }
    return Count;
}
