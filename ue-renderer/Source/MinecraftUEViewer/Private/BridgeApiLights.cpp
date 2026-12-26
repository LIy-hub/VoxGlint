#include "BridgeApiLights.h"
#include "BridgeAdoptionTrace.h"

#include "BridgeQuality.h"
#include "BridgeShmProtocol.h"
#include "BridgeViewer.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "Math/RotationMatrix.h"
#include "UObject/UObjectGlobals.h"

namespace
{
    constexpr uint8 CastShadows = 1;
    constexpr uint8 Volumetric = 2;
    constexpr uint8 InverseSquared = 4;
    constexpr float VolumetricScale = 1.0f / 256.0f;

    FVector ToUnreal(const FVector& Position)
    {
        return BridgeWire::ToUnreal(Position.X, Position.Y, Position.Z);
    }

    FQuat LightRotation(const BridgeWire::FApiLightRecord& Light)
    {
        const FVector DirUE = BridgeWire::ToUnreal(double(Light.DirX), double(Light.DirY), double(Light.DirZ)).GetSafeNormal();
        return DirUE.IsNearlyZero() ? FRotator(-90, 0, 0).Quaternion() : FRotationMatrix::MakeFromX(DirUE).ToQuat();
    }
}

bool FBridgeApiLights::Validate(const BridgeWire::FApiLights& Frame)
{
    using namespace BridgeWire;
    TSet<uint32> Ids;
    if (Frame.Lights.Num() > MaxApiLights) return false;
    for (const auto& Light : Frame.Lights)
    {
        if (!Light.LightId || Ids.Contains(Light.LightId) || Light.Kind > 1 || Light.Flags > 7
            || !Light.HasFiniteValues() || Light.PositionMC.GetAbsMax() > MaxBlockCoordinate
            || Light.IntensityLumens < 0 || Light.IntensityLumens > 100000
            || Light.RadiusBlocks <= 0 || Light.RadiusBlocks > 128
            || Light.SourceRadiusCm < 0 || Light.SourceRadiusCm > 200 || Light.InnerConeHalfDeg > 89
            || Light.OuterConeHalfDeg > 89
            || (Light.Kind == 1 && (Light.OuterConeHalfDeg < 1 || Light.InnerConeHalfDeg > Light.OuterConeHalfDeg)))
        {
            return false;
        }
        Ids.Add(Light.LightId);
    }
    return true;
}

TArray<FBridgeApiLights::FSelection> FBridgeApiLights::Select(
    const TArray<BridgeWire::FApiLightRecord>& Lights, const FVector& Eye, bool bMegaLights)
{
    struct FRank { double DistanceSq; uint32 Id; bool bShadows; };
    TArray<FRank> Ranked;
    Ranked.Reserve(Lights.Num());
    for (const auto& Light : Lights)
    {
        Ranked.Add({FVector::DistSquared(Light.PositionMC, Eye), Light.LightId, (Light.Flags & CastShadows) != 0});
    }
    Ranked.Sort([](const FRank& A, const FRank& B)
    {
        return A.DistanceSq == B.DistanceSq ? A.Id < B.Id : A.DistanceSq < B.DistanceSq;
    });
    int32 ShadowsLeft = bMegaLights ? 64 : 4;
    TArray<FSelection> Selection;
    const int32 Count = FMath::Min(Ranked.Num(), bMegaLights ? 64 : 16);
    Selection.Reserve(Count);
    for (int32 I = 0; I < Count; ++I)
    {
        const bool bShadows = Ranked[I].bShadows && ShadowsLeft > 0;
        ShadowsLeft -= bShadows ? 1 : 0;
        Selection.Add({Ranked[I].Id, bShadows});
    }
    return Selection;
}

FBridgeApiLights::FSample FBridgeApiLights::FTrack::Sample() const
{
    if (Duration <= 0 || Elapsed >= Duration) return To;
    const float Alpha = Elapsed / Duration;
    return {FMath::Lerp(From.Position, To.Position, Alpha), FQuat::Slerp(From.Rotation, To.Rotation, Alpha),
        FMath::Lerp(From.Color, To.Color, Alpha), FMath::Lerp(From.Lumens, To.Lumens, Alpha)};
}

void FBridgeApiLights::Receive(BridgeWire::FApiLights&& Frame, double Now)
{
    const double Interval = LastReceive < 0 ? 0.2 : Now - LastReceive;
    LastReceive = Now;
    PresentedScene = Frame.WorldSerial;
    Targets = MoveTemp(Frame.Lights);
    TargetIndex.Reset();
    TMap<uint32, FTrack> Next;
    Next.Reserve(Targets.Num());
    for (int32 I = 0; I < Targets.Num(); ++I)
    {
        const auto& Light = Targets[I];
        TargetIndex.Add(Light.LightId, I);
        FSample To{Light.PositionMC, LightRotation(Light), FLinearColor::FromSRGBColor(Light.Color), Light.IntensityLumens};
        const FTrack* Old = Tracks.Find(Light.LightId);
        if (Old && Interval < 0.2 && FVector::DistSquared(Old->To.Position, To.Position) <= 64.0)
        {
            Next.Add(Light.LightId, FTrack{Old->Sample(), To, 0, float(FMath::Clamp(Interval, 1.0 / 120.0, 1.0 / 15.0))});
        }
        else
        {
            Next.Add(Light.LightId, FTrack{To, To, 0, 0});
        }
    }
    Tracks = MoveTemp(Next);
}

FBridgeApiLights::FSlot FBridgeApiLights::Acquire(AActor& Owner, bool bSpot, bool bMegaLights)
{
    auto& FreeList = bSpot ? SpotFreeList : PointFreeList;
    if (!FreeList.IsEmpty()) return {FreeList.Pop(EAllowShrinking::No), bSpot};

    const int32 Index = bSpot
        ? SpotPool.Emplace(NewObject<USpotLightComponent>(&Owner))
        : PointPool.Emplace(NewObject<UPointLightComponent>(&Owner));
    FSlot Slot{Index, bSpot};
    auto& Light = Component(Slot);
    Light.SetupAttachment(Owner.GetRootComponent());
    Light.SetMobility(EComponentMobility::Movable);
    Light.SetVisibility(false);
    Light.bAllowMegaLights = bMegaLights;
    Light.MegaLightsShadowMethod = EMegaLightsShadowMethod::RayTracing;
    Light.SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
    Light.RegisterComponent();
    return Slot;
}

UPointLightComponent& FBridgeApiLights::Component(FSlot Slot) const
{
    return Slot.bSpot ? static_cast<UPointLightComponent&>(*SpotPool[Slot.Index]) : *PointPool[Slot.Index];
}

void FBridgeApiLights::Release(FSlot Slot)
{
    Component(Slot).SetVisibility(false);
    (Slot.bSpot ? SpotFreeList : PointFreeList).Add(Slot.Index);
}

void FBridgeApiLights::Present(AActor& Owner, const FVector& Eye, float DeltaSeconds)
{
    if (Targets.IsEmpty() && Active.IsEmpty()) return;
    const bool bMegaLights = BridgeQuality::MegaLights();
    const auto Selected = Select(Targets, Eye, bMegaLights);
    TSet<uint32> SelectedIds;
    for (const auto& Pick : Selected) SelectedIds.Add(Pick.Id);
    for (auto It = Active.CreateIterator(); It; ++It)
    {
        const int32* Index = TargetIndex.Find(It.Key());
        if (!SelectedIds.Contains(It.Key()) || (Targets[*Index].Kind == 1) != It.Value().bSpot)
        {
            Release(It.Value());
            BridgeAdoptionTrace::Record(PresentedScene, TEXT("light"), It.Key(), TEXT("remove"));
            It.RemoveCurrent();
        }
    }
    for (auto& Pair : Tracks) Pair.Value.Elapsed += DeltaSeconds;
    const float LightScale = BridgeQuality::BlockLightScale();
    for (const auto& Pick : Selected)
    {
        const auto& Target = Targets[TargetIndex.FindChecked(Pick.Id)];
        const FSample Sample = Tracks.FindChecked(Pick.Id).Sample();
        const bool bNew = !Active.Contains(Pick.Id);
        if (bNew) Active.Add(Pick.Id, Acquire(Owner, Target.Kind == 1, bMegaLights));
        auto& Light = Component(Active.FindChecked(Pick.Id));
        if (Light.bAllowMegaLights != bMegaLights)
        {
            Light.bAllowMegaLights = bMegaLights;
            Light.MarkRenderStateDirty();
        }
        const bool bInverseSquared = (Target.Flags & InverseSquared) != 0;
        Light.SetUseInverseSquaredFalloff(bInverseSquared);
        Light.SetIntensityUnits(bInverseSquared ? ELightUnits::Lumens : ELightUnits::Unitless);
        Light.SetIntensity((bInverseSquared ? Sample.Lumens : Sample.Lumens / 100.0f) * LightScale);
        Light.SetLightColor(Sample.Color);
        Light.SetAttenuationRadius(Target.RadiusBlocks * BridgeWire::BlockSize);
        Light.SetSourceRadius(Target.SourceRadiusCm);
        Light.SetVolumetricScatteringIntensity((Target.Flags & Volumetric) ? Target.VolumetricScaleFixed * VolumetricScale : 0.0f);
        Light.SetCastShadows(Pick.bShadows);
        Light.SetRelativeLocationAndRotation(ToUnreal(Sample.Position) * BridgeWire::BlockSize, Sample.Rotation);
        if (auto* Spot = Cast<USpotLightComponent>(&Light))
        {
            const float Outer = FMath::Clamp(float(Target.OuterConeHalfDeg), 1.0f, 80.0f);
            Spot->SetOuterConeAngle(Outer);
            Spot->SetInnerConeAngle(FMath::Clamp(float(Target.InnerConeHalfDeg), 0.0f, Outer));
        }
        Light.SetVisibility(true);
        if (bNew) BridgeAdoptionTrace::Record(PresentedScene, TEXT("light"), Pick.Id, TEXT("add"));
    }
}

void FBridgeApiLights::Reset()
{
    for (const auto& Pair : Active)
    {
        BridgeAdoptionTrace::Record(PresentedScene, TEXT("light"), Pair.Key, TEXT("reset"));
    }
    PresentedScene = 0;
    for (auto& Light : PointPool) Light->DestroyComponent();
    for (auto& Light : SpotPool) Light->DestroyComponent();
    PointPool.Reset();
    SpotPool.Reset();
    PointFreeList.Reset();
    SpotFreeList.Reset();
    Active.Reset();
    Targets.Reset();
    TargetIndex.Reset();
    Tracks.Reset();
    LastReceive = -1;
}

bool ABridgeViewer::ApplyApiLights(BridgeWire::FReader Reader, int32 Size)
{
    BridgeWire::FApiLights Frame;
    if (!BridgeWire::DecodeApiLights(Reader, Size, Frame) || !FBridgeApiLights::Validate(Frame)) return false;
    if (Frame.WorldSerial == SceneSerial && Height != 0)
    {
        ApiLights.Receive(MoveTemp(Frame), FPlatformTime::Seconds());
    }
    return true;
}

void ABridgeViewer::PresentApiLights(float DeltaSeconds)
{
    ApiLights.Present(*this, CameraPositionMC, DeltaSeconds);
}
