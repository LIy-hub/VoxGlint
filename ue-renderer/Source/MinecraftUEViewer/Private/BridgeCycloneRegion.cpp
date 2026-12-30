#include "BridgeCycloneRegion.h"
#include "BridgeAtmosphereBus.h"
#include "BridgeCycloneField.h"
#include "BridgeEnvironmentLog.h"
#include "Async/Async.h"
#include "HAL/IConsoleManager.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UObject/StrongObjectPtr.h"

CSV_DEFINE_CATEGORY(McStorm, true);

namespace
{
    TAutoConsoleVariable<int32> CVarCyclone(TEXT("mcue.Weather.Cyclone"), -1,
        TEXT("-1 natural, 0 off, 1 depression, 2 typhoon, 3 mature, 4 decay. Overrides are visual only."));
    TAutoConsoleVariable<float> CVarCycloneChance(TEXT("mcue.Weather.CycloneChance"), .003f,
        TEXT("Probability per eligible regional storm window. No per-frame rolls."));
    TAutoConsoleVariable<float> CVarCycloneLatitude(TEXT("mcue.Weather.CycloneLatitude"), 18.f,
        TEXT("Latitude in degrees for a forced storm. Negative = clockwise."));
    using namespace BridgeCyclone;
    using FKnot = TSharedPtr<const FAtlas, ESPMode::ThreadSafe>;
    struct FInterval
    {
        int32 Step = 0;
        FKnot A, B;
    };
    using FGrid = TSharedPtr<const FInterval, ESPMode::ThreadSafe>;
    struct FCloudUpload
    {
        FUpdateTextureRegion2D Region{0, 0, 0, 0, FieldSide, FieldSide};
        int32 Frame = 0;
        float Alpha = 0;
        FGrid Grid;
        FColor Pixels[FieldSize];
    };
    using FUpload = TSharedPtr<FCloudUpload, ESPMode::ThreadSafe>;

    // The atlas stores condensate and ice, rain, and the cached column top.
    // Build the upload off the game thread. No worker sees a texture, an
    // actor or mutable simulation state. Surface water uses this exact knot.
    FUpload PrepareUpload(FGrid Grid, int32 Frame)
    {
        auto Data = MakeShared<FCloudUpload, ESPMode::ThreadSafe>();
        const float T = Saturate(float(.5 * Frame / StepS - Grid->Step));
        Data->Frame = Frame;
        Data->Grid = Grid;
        Data->Alpha = T;
        auto Mix = [T](float A, float B) { return uint8(255.f * FMath::Lerp(A, B, T) + .5f); };
        for (int32 I = 0; I < FieldSize; ++I)
        {
            const auto& A = Grid->A->Columns[I];
            const auto& B = Grid->B->Columns[I];
            Data->Pixels[I] = FColor(Mix(A.Density, B.Density), Mix(A.Ice, B.Ice), Mix(A.Rain, B.Rain), Mix(A.Top, B.Top));
        }
        return Data;
    }
}

struct FBridgeCycloneRegion::FState
{
    BridgeCyclone::FEvent Event;
    FFlow Wind;
    FGrid Current;
    TFuture<FGrid> Future;
    int32 QueuedStep = INDEX_NONE;
    TFuture<FUpload> Packing;
    FUpload Published;
    TStrongObjectPtr<UTexture2D> Atlas;
    float Rain = 0, Blend = 0;
    float EastM = 0, NorthM = 0;

    float RainAt(double E, double N) const
    {
        const auto Sample = Lookup(E / CellM + .5 * (FieldSide - 1), N / CellM + .5 * (FieldSide - 1));
        const auto& Grid = *Published->Grid;
        const auto Read = [&](int I)
        {
            return FMath::Lerp(Grid.A->Columns[I].Rain, Grid.B->Columns[I].Rain, Published->Alpha);
        };
        const int I = Sample.Index;
        return FMath::Lerp(FMath::Lerp(Read(I), Read(I + 1), Sample.Tx),
            FMath::Lerp(Read(I + FieldSide), Read(I + FieldSide + 1), Sample.Tx), Sample.Ty);
    }
};

void FBridgeCycloneRegion::Unbind()
{
    if (UMaterialInstanceDynamic* Old = Bound.Get())
    {
        Old->SetVectorParameterValue(TEXT("RegionalCyclone"), FLinearColor::Transparent);
        Old->SetTextureParameterValue(TEXT("StormAtlas"), nullptr);
    }
    Bound.Reset();
}

void FBridgeCycloneRegion::Reset()
{
    Unbind();
    RejectedId = 0;
    State.Reset(); // No waits: worker owns only an immutable copy of the event.
}

int32 FBridgeCycloneRegion::Stage() const
{
    return State && State->Published ? int32(State->Event.Stage) : 0;
}

BridgeLocalCloud::FForcing FBridgeCycloneRegion::LowCloudForcing(int32 X, int32 Z) const
{
    if (!State || !State->Published) return {};
    const auto& S = *State;
    const double E = double(X) - S.Event.East;
    const double N = -double(Z) - S.Event.North;
    const auto Wind = Flow(S.Event, E, N, 300.);
    const float Blend = Influence(S.Event, E, N);
    return {float(Wind.East), float(-Wind.North), FMath::Lerp(1.f, Saturate(S.RainAt(E, N) * 2.45f), Blend), Blend};
}

bool FBridgeCycloneRegion::Update(BridgeCyclone::FInputs Inputs, TFunctionRef<bool()> IsOpenSea)
{
    Inputs.Request = EStage(FMath::Clamp(CVarCyclone.GetValueOnGameThread(), -1, 4));
    Inputs.Probability = FMath::Clamp(CVarCycloneChance.GetValueOnGameThread(), 0.f, 1.f);
    Inputs.Latitude = FMath::Clamp(CVarCycloneLatitude.GetValueOnGameThread(), -60.f, 60.f);
    const BridgeCyclone::FEvent Event = Candidate(Inputs);
    if (!Event.Active())
    {
        if (State) Reset();
        return false;
    }
    if (!State || Event.Id != State->Event.Id || Event.Forced != State->Event.Forced ||
        (Event.Forced && (Event.Stage != State->Event.Stage || Event.Latitude != State->Event.Latitude)))
    {
        // Recheck newly loaded ocean columns slowly. The lottery, centre,
        // clock and lifecycle are unchanged while terrain is unavailable.
        if (!Event.Forced && RejectedId == Event.Id && Event.Age >= CheckedAt &&
            Event.Age - CheckedAt < 2.) return false;
        Reset();
        if (!Event.Forced && !IsOpenSea())
        {
            RejectedId = Event.Id;
            CheckedAt = Event.Age;
            return false;
        }
        State = MakeShared<FState>();
    }
    FState& S = *State;
    S.Event = Event;
    S.EastM = float(Inputs.East - Event.East);
    S.NorthM = float(Inputs.North - Event.North);
    S.Wind = Flow(Event, S.EastM, S.NorthM, 10.);
    S.Blend = Influence(Event, S.EastM, S.NorthM);
    const int32 Step = int32(Event.Age / StepS);
    const int32 Next = NextKnot(Step, Event.Forced);
    // A prepared interval waits in its future until the simulation arrives.
    // Never make weather time depend on when an asynchronous job finishes.
    if (S.Future.IsValid() && S.Future.IsReady() && (!S.Current || S.Current->Step != Step || S.QueuedStep != Next))
    {
        auto Ready = S.Future.Get();
        S.Future = {};
        S.QueuedStep = INDEX_NONE;
        if (Ready->Step == Step)
        {
            S.Current = MoveTemp(Ready);
            UE_LOG(LogMinecraftBridgeEnvironment, Display,
                TEXT("RegionalCyclone id=%u stage=%d age=%.2fs centerEN=(%.1f,%.1f)m Rm=%.1fm p=%.1fPa ")
                TEXT("windEN=(%.2f,%.2f)m/s up=%.3fm/s exchange=%.4g/cell advection=%.4g/cell"),
                Event.Id, int32(Event.Stage), Event.Age, Event.East, Event.North, Event.Rm, S.Wind.Pressure,
                S.Wind.East, S.Wind.North, Flow(Event, S.EastM, S.NorthM, 8250.).Up,
                S.Current->A->ExchangeError / FieldSize, S.Current->A->TransportDrift / FieldSize);
        }
    }
    if (S.Current && S.Current->Step != Step && NextKnot(S.Current->Step, Event.Forced) != Step)
    {
        S.Current.Reset();
        S.Published.Reset();
        S.Packing = {};
        Unbind();
    }
    const int32 Request = RequestedKnot(S.Current ? S.Current->Step : INDEX_NONE, Event.Age, Event.Forced);
    if (Request != INDEX_NONE && !S.Future.IsValid())
    {
        S.QueuedStep = Request;
        const FKnot Previous = S.Current && NextKnot(S.Current->Step, Event.Forced) == Request ? S.Current->B : nullptr;
        S.Future = Async(EAsyncExecution::ThreadPool, [Event, Request, Previous]() -> FGrid
        {
            auto Grid = MakeShared<FInterval, ESPMode::ThreadSafe>();
            Grid->Step = Request;
            Grid->A = Previous;
            if (!Grid->A) Grid->A = MakeShared<FAtlas, ESPMode::ThreadSafe>(Integrate(Event, Request * StepS));
            Grid->B = MakeShared<FAtlas, ESPMode::ThreadSafe>(Integrate(Event, NextKnot(Request, Event.Forced) * StepS));
            return Grid;
        });
    }
    if (!S.Current) return false;
    if (!S.Atlas.IsValid())
    {
        auto* Texture = UTexture2D::CreateTransient(FieldSide, FieldSide, PF_B8G8R8A8);
        if (!Texture) return false;
        S.Atlas.Reset(Texture);
        Texture->SRGB = false;
        Texture->Filter = TF_Bilinear;
        Texture->AddressX = TA_Clamp;
        Texture->AddressY = TA_Clamp;
        Texture->NeverStream = true;
        Texture->UpdateResource();
    }
    const int32 Frame = int32(Event.Age * 2.);
    if (S.Packing.IsValid() && S.Packing.IsReady() && S.Atlas->GetResource())
    {
        FUpload Data = S.Packing.Get();
        S.Packing = {};
        if (Data->Grid == S.Current && Data->Frame <= Frame)
        {
            // The render command also retains the staging buffer across
            // a world reset. The callback releases its reference on return.
            S.Atlas->UpdateTextureRegions(0, 1, &Data->Region, FieldSide * sizeof(FColor), sizeof(FColor),
                reinterpret_cast<uint8*>(Data->Pixels), [Data](uint8*, const FUpdateTextureRegion2D*) mutable { Data.Reset(); });
            S.Published = Data;
        }
    }
    if (S.Current->Step == Step && (!S.Published || S.Published->Frame != Frame) && !S.Packing.IsValid())
        S.Packing = Async(EAsyncExecution::ThreadPool, [Grid = S.Current, Frame] { return PrepareUpload(Grid, Frame); });
    if (!S.Published) return false;
    S.Rain = S.RainAt(S.EastM, S.NorthM);
    return true;
}

void FBridgeCycloneRegion::Apply(FBridgeAtmosphereBus& Bus, UMaterialInstanceDynamic* Material, float Scale)
{
    Bus.CycloneWeight = 0.f;
    Bus.CycloneWind = FVector2f::ZeroVector;
    Bus.CirrusStorm = FLinearColor::Transparent;
    Bus.PrecipitationWeight = 1.f;
    if (!State || !State->Published || !Material)
    {
        if (Bound.IsValid()) Unbind();
        return;
    }
    auto& S = *State;
    if (Material != Bound.Get())
    {
        Unbind();
        Bound = Material;
        Material->SetTextureParameterValue(TEXT("StormAtlas"), S.Atlas.Get());
    }
    const auto& Event = S.Event;
    const FLinearColor Centre(
        float(Bus.CloudOriginKm.X - Event.North * Scale * .001),
        float(Bus.CloudOriginKm.Y - Event.East * Scale * .001),
        Event.Strength, float(Event.Spin() * Event.Rm * .001));
    Material->SetVectorParameterValue(TEXT("RegionalCyclone"), Centre);
    Bus.CirrusStorm = FLinearColor(Centre.R, Centre.G, Centre.B, Centre.A * Scale);
    Bus.CycloneWeight = S.Blend;
    Bus.CycloneWind = FVector2f(-S.Wind.North, -S.Wind.East);
    // Only attenuate precipitation already authorised for this column.
    Bus.PrecipitationWeight = FMath::Lerp(1.f, Saturate(S.Rain * 2.45f), S.Blend);
    Bus.Rain *= Bus.PrecipitationWeight;
    Bus.Snow *= Bus.PrecipitationWeight;
#if CSV_PROFILER
    if (FCsvProfiler::IsCapturing())
    {
        CSV_CUSTOM_STAT(McStorm, PressurePa, float(S.Wind.Pressure), ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McStorm, EastMps, float(S.Wind.East), ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McStorm, NorthMps, float(S.Wind.North), ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McStorm, Up8250Mps, float(Flow(Event, S.EastM, S.NorthM, 8250.).Up), ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McStorm, Rain, Bus.Rain, ECsvCustomStatOp::Set);
        CSV_CUSTOM_STAT(McStorm, PrecipitationWeight, Bus.PrecipitationWeight, ECsvCustomStatOp::Set);
    }
#endif
}
