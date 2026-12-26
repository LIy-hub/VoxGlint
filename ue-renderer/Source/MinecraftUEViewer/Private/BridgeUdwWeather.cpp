#include "BridgeUdwWeather.h"

#include "BridgeQuality.h"
#include "BridgeViewer.h"
#include "Camera/CameraActor.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "UObject/SoftObjectPath.h"
#include "VoxGlintFabWeatherAdapter.h"
#include "VoxGlintUdwAdapter.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxGlintWeather, Log, All);

namespace
{
    TAutoConsoleVariable<int32> CVarWeatherBackend(TEXT("r.VoxGlint.WeatherBackend"), 0,
        TEXT("0: built-in precipitation and lightning. 1: use the configured optional Ultra Dynamic Weather adapter."),
        ECVF_Default);

#if !UE_BUILD_SHIPPING
    bool IsTraceEnabled()
    {
        static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeTraceUDW"));
        return bEnabled;
    }
#endif
}

bool FBridgeUdwWeather::IsRequested()
{
    return CVarWeatherBackend.GetValueOnGameThread() == 1;
}

FBridgeUdwWeather::FBridgeUdwWeather(AActor& Owner, AActor& Camera, UMinecraftWeatherSubsystem& Weather)
{
    FString ConfiguredClass;
    GConfig->GetString(TEXT("VoxGlint.UDW"), TEXT("AdapterClass"), ConfiguredClass, GEngineIni);
    ConfiguredClass.TrimStartAndEndInline();
    if (ConfiguredClass.IsEmpty())
    {
        UE_LOG(LogVoxGlintWeather, Warning, TEXT("WeatherBackend effective=0: [VoxGlint.UDW] AdapterClass is empty."));
        return;
    }

    const FSoftClassPath Path(ConfiguredClass);
    UClass* Class = Path.IsValid() ? Path.TryLoadClass<AVoxGlintUdwAdapter>() : nullptr;
    if (!Class || Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
    {
        UE_LOG(LogVoxGlintWeather, Warning,
            TEXT("WeatherBackend effective=0: %s is not a loadable, concrete VoxGlintUdwAdapter class."), *ConfiguredClass);
        return;
    }

    FActorSpawnParameters Options;
    Options.Owner = &Owner;
    Options.ObjectFlags |= RF_Transient;
    Options.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    AVoxGlintUdwAdapter* Actor = Owner.GetWorld()->SpawnActor<AVoxGlintUdwAdapter>(Class, FTransform::Identity, Options);
    if (!IsValid(Actor) || !Actor->InitializeMinecraftWeather(&Weather, &Camera) || !IsValid(Actor))
    {
        if (IsValid(Actor))
        {
            Actor->Destroy();
        }
        UE_LOG(LogVoxGlintWeather, Warning,
            TEXT("WeatherBackend effective=0: %s did not initialize its local weather dependencies."), *Class->GetPathName());
        return;
    }
    Actor->AddTickPrerequisiteActor(&Owner);
    Adapter = Actor;
    UE_LOG(LogVoxGlintWeather, Display, TEXT("WeatherBackend effective=1: %s"), *Class->GetPathName());
}

FBridgeUdwWeather::~FBridgeUdwWeather()
{
    if (AVoxGlintUdwAdapter* Actor = Adapter.Get())
    {
        Actor->Destroy();
#if !UE_BUILD_SHIPPING
        UE_CLOG(IsTraceEnabled(), LogVoxGlintWeather, Display, TEXT("UDW adapter stopped"));
#endif
    }
}

bool FBridgeUdwWeather::IsReady() const
{
    return Adapter.IsValid();
}

bool FBridgeUdwWeather::IsFab() const
{
    const AVoxGlintUdwAdapter* Actor = Adapter.Get();
    return Actor && Actor->IsA<AVoxGlintFabWeatherAdapter>();
}

bool FBridgeUdwWeather::ProvidesLocalLightningFlash() const
{
    const AVoxGlintUdwAdapter* Actor = Adapter.Get();
    return Actor && Actor->ProvidesLocalLightningFlash();
}

bool FBridgeUdwWeather::Apply(const FVoxGlintUdwFrame& Frame)
{
    AVoxGlintUdwAdapter* Actor = Adapter.Get();
    const bool bOwnsPrecipitation = Actor && Actor->ApplyMinecraftWeather(Frame) && IsReady();
#if !UE_BUILD_SHIPPING
    if (IsTraceEnabled())
    {
        const double Now = FPlatformTime::Seconds();
        if (Now >= NextFrameTrace)
        {
            NextFrameTrace = Now + 0.25;
            UE_LOG(LogVoxGlintWeather, Display,
                TEXT("UDW frame scene=%lld time=%.3f condition=%d covered=%d rain=%.3f snow=%.3f overcast=%.3f thunder=%.3f scale=%.3f ownsPrecipitation=%d"),
                Frame.Weather.SceneSerial, Frame.Weather.GameTimeSeconds, int32(Frame.Weather.Condition),
                Frame.CameraWeather.bCovered, Frame.LocalRain, Frame.LocalSnow, Frame.Overcast, Frame.Thunder,
                Frame.PrecipitationScale, bOwnsPrecipitation);
        }
    }
#endif
    return bOwnsPrecipitation;
}

bool FBridgeUdwWeather::RenderLightning(const FMinecraftLightningEvent& Event)
{
    AVoxGlintUdwAdapter* Actor = Adapter.Get();
    const bool bPresented = Actor && Actor->RenderMinecraftLightning(Event) && IsReady();
#if !UE_BUILD_SHIPPING
    UE_CLOG(IsTraceEnabled(), LogVoxGlintWeather, Display,
        TEXT("UDW lightning sequence=%lld scene=%lld entity=%lld seed=%lld location=(%.3f,%.3f,%.3f) presented=%d"),
        Event.Sequence, Event.SceneSerial, Event.EntityId, Event.Seed,
        Event.WorldLocation.X, Event.WorldLocation.Y, Event.WorldLocation.Z, bPresented);
#endif
    return bPresented;
}

bool ABridgeViewer::TickUdwWeather(bool bClockPaused)
{
    using namespace BridgeWire;
    // Reconcile after creation, destruction and adapter failure, including early
    // exits. The atlas may be installed before or after any of those events.
    ON_SCOPE_EXIT { UpdateTerrainFabWeatherTextures(); };
    if (!FBridgeUdwWeather::IsRequested() || !Environment || !BridgeScene::AllowsWeather(*Environment) ||
        !Camera || CameraFrames == 0)
    {
        if (UdwWeather)
        {
            UdwWeather.Reset();
            for (FLightningStrike& Strike : ActiveLightningStrikes)
            {
                Strike.bUdwVisual = false;
            }
        }
        PendingUdwLightning.Reset();
        return false;
    }

    UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>();
    if (!Weather)
    {
        PendingUdwLightning.Reset();
        return false;
    }
    if (!UdwWeather)
    {
        UdwWeather = MakeUnique<FBridgeUdwWeather>(*this, *Camera, *Weather);
    }
    if (!UdwWeather->IsReady())
    {
        PendingUdwLightning.Reset();
        return false;
    }

    FVoxGlintUdwFrame Frame;
    Frame.Weather = Weather->GetWeatherSnapshot();
    Frame.CameraTransform = Camera->GetActorTransform();
    Frame.CameraWeather = Weather->SampleWeatherAt(Frame.CameraTransform.GetLocation());
    Frame.PrecipitationGrid = Weather->GetPrecipitationGrid();
    Frame.Overcast = WeatherSim.Overcast;
    Frame.Thunder = WeatherSim.Thunder;
    Frame.LocalRain = WeatherSim.LocalRain;
    Frame.LocalSnow = WeatherSim.LocalSnow;
    Frame.WindStrength = AtmosphereBus.WindStrength;
    Frame.PrecipitationScale = Environment->Medium == ECameraMedium::Other ? BridgeQuality::PrecipDensityScale() : 0.0f;
    Frame.bClockPaused = bClockPaused || AtmosphereBus.bPhoto;
    Frame.SunHeight = AtmosphereBus.SunDirection.Z;
    Frame.Climate = AtmosphereBus.Climate;
    Frame.WindDirection = AtmosphereBus.WindDir2D;
    Frame.SunDirection = AtmosphereBus.SunDirection;
    Frame.LightningLocation = AtmosphereBus.LightningLocation;
    Frame.GustFactor = AtmosphereBus.GustFactor;
    Frame.EnvBaseEV = AtmosphereBus.EnvBaseEV;
    Frame.GoldenHour = AtmosphereBus.GoldenHour;
    Frame.MoonPhase = AtmosphereBus.MoonPhase;
    Frame.SkyFlash = AtmosphereBus.SkyFlash;
    Frame.LightningIntensity = AtmosphereBus.LightningIntensity;
    Frame.CloudBaseCm = float(Frame.CameraTransform.GetLocation().Z +
        (AtmosphereBus.LayerBottomKm - AtmosphereBus.HeightKm) * 100000.0);
    Frame.WeatherFade = AtmosphereBus.WeatherFade;
    Frame.RecentRainEnergy = AtmosphereBus.RecentRainEnergy;
    Frame.TimeSinceRainStop = AtmosphereBus.TimeSinceRainStop;
    Frame.Dust = AtmosphereBus.Dust;
    Frame.Debris = AtmosphereBus.Debris;
    Frame.Rainbow = AtmosphereBus.Rainbow;
    Frame.DeltaSeconds = Frame.bClockPaused ? 0.0f : FMath::Clamp(GetWorld()->GetDeltaSeconds(), 0.0f, 0.1f);
    Frame.QualityTier = FMath::Clamp(BridgeQuality::PresetTier(), 0, 4);
    Frame.bSheetLightning = AtmosphereBus.bSheetLightning;
    Frame.bPhoto = AtmosphereBus.bPhoto;

    const bool bOwnsPrecipitation = UdwWeather->Apply(Frame);
    for (const FMinecraftLightningEvent& Event : PendingUdwLightning)
    {
        if (UdwWeather->RenderLightning(Event))
        {
            for (FLightningStrike& Strike : ActiveLightningStrikes)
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
    return bOwnsPrecipitation && UdwWeather->IsReady();
}
