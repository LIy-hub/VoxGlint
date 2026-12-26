#include "BridgeEndSky.h"
#include "BridgeEndSkyContract.h"
#include "Camera/CameraComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"

DEFINE_LOG_CATEGORY_STATIC(LogBridgeEndSky, Log, All);

namespace
{
    constexpr float SupernovaReferenceDurationSec = 3.5f;
    constexpr float SupernovaMinRetriggerIntervalSec = 4.0f;
    constexpr float SupernovaFlashArmThreshold = 0.002f;
    constexpr float SupernovaFlashTriggerThreshold = 0.005f;
    constexpr float SupernovaWaveStartAngleRad = 0.05f;
    constexpr float SupernovaWaveEndAngleRad = 1.70f;

    uint64 GSupernovaManualTriggerSerial = 0;
    uint64 GSupernovaConsumedTriggerSerial = 0;

    class FMcEndOrbitCS final : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FMcEndOrbitCS);
        SHADER_USE_PARAMETER_STRUCT(FMcEndOrbitCS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(float, ObserverRadius)
            SHADER_PARAMETER(uint32, StepBudget)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float2>, OutOrbit)
        END_SHADER_PARAMETER_STRUCT()
        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Params)
        {
            return IsFeatureLevelSupported(Params.Platform, ERHIFeatureLevel::SM5);
        }
    };
    IMPLEMENT_GLOBAL_SHADER(FMcEndOrbitCS, "/MinecraftUEViewer/Private/McEndOrbitTable.usf", "MainCS", SF_Compute);

    TAutoConsoleVariable<int32> CVarEndOrbitCache(TEXT("mcue.End.BlackHole.OrbitCache"), 1,
        TEXT("Reuse GPU-integrated Schwarzschild orbits in raster primary views. 0 forces per-ray integration."));
    TAutoConsoleVariable<int32> CVarEndEnabled(TEXT("mcue.End.BlackHole.Enabled"), 1,
        TEXT("Show the black hole sky in the End."));
    TAutoConsoleVariable<float> CVarEndRadius(TEXT("mcue.End.BlackHole.Radius"), BridgeEndSkyContract::SchwarzschildRadius,
        TEXT("Schwarzschild radius in Minecraft blocks."));
    TAutoConsoleVariable<int32> CVarEndLensEnable(TEXT("r.VoxGlint.End.LensEnable"), 0,
        TEXT("Enable the terrain-only screen-space lens in the End."));
    TAutoConsoleVariable<float> CVarEndLensStrength(TEXT("mcue.End.BlackHole.LensStrength"), 1.0f,
        TEXT("Strength of the optional End terrain lens."));
    TAutoConsoleVariable<float> CVarEndTilt(TEXT("mcue.End.BlackHole.Tilt"), float(BridgeEndSkyContract::DiskTilt),
        TEXT("Disk plane tilt from horizontal in degrees."));
    TAutoConsoleVariable<float> CVarEndAzimuth(TEXT("mcue.End.BlackHole.Azimuth"), 0.0f,
        TEXT("Disk normal yaw offset from the shared grazing-angle orientation, in UE degrees."));
    TAutoConsoleVariable<float> CVarEndBrightness(TEXT("mcue.End.BlackHole.Brightness"), 1.0f,
        TEXT("Accretion disk radiance multiplier."));
    TAutoConsoleVariable<float> CVarEndRotationSpeed(TEXT("mcue.End.BlackHole.RotationSpeed"), 1.0f,
        TEXT("Keplerian pattern speed multiplier; zero freezes the disk."));
    TAutoConsoleVariable<int32> CVarEndPalette(TEXT("mcue.End.BlackHole.Palette"), 0,
        TEXT("0: cinematic Gargantua gold flame, 1: cold End plasma, 2: physical blue-gold blackbody."));
    TAutoConsoleVariable<int32> CVarEndSteps(TEXT("mcue.End.BlackHole.Steps"), 56,
        TEXT("Main-view geodesic step budget (44-64). Sky capture uses a reduced budget."));
    TAutoConsoleVariable<int32> CVarEndSupernovaEnable(TEXT("r.VoxGlint.End.SupernovaEnable"), 1,
        TEXT("Enable End Flash black hole supernova eruptions in The End."));
    TAutoConsoleVariable<float> CVarEndSupernovaIntensity(TEXT("r.VoxGlint.End.SupernovaIntensity"), 1.0f,
        TEXT("Master intensity multiplier for End black hole supernova eruptions."));
    TAutoConsoleVariable<float> CVarEndSupernovaJetIntensity(TEXT("r.VoxGlint.End.SupernovaJetIntensity"), 1.0f,
        TEXT("Relativistic polar jet intensity multiplier during End supernova eruptions."));
    TAutoConsoleVariable<float> CVarEndSupernovaShellSweepIntensity(TEXT("r.VoxGlint.End.SupernovaShellSweepIntensity"), 1.0f,
        TEXT("40% End island spherical shell sweep intensity multiplier during supernova eruptions."));
    TAutoConsoleVariable<float> CVarEndSupernovaDurationSec(TEXT("r.VoxGlint.End.SupernovaDurationSec"),
        SupernovaReferenceDurationSec,
        TEXT("Total duration in seconds of an End supernova eruption and afterglow."));

#if !UE_BUILD_SHIPPING
    FAutoConsoleCommand CCmdEndTriggerSupernova(
        TEXT("r.VoxGlint.End.TriggerSupernova"),
        TEXT("Manually trigger a complete End black hole supernova eruption immediately (The End dimension only)."),
        FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
        {
            if (!Args.IsEmpty())
            {
                int32 Flag = 1;
                if (LexTryParseString(Flag, *Args[0]) && Flag == 0)
                {
                    return;
                }
            }
            if (CVarEndSupernovaEnable.GetValueOnGameThread() == 0)
            {
                UE_LOG(LogBridgeEndSky, Display, TEXT("End supernova trigger ignored: r.VoxGlint.End.SupernovaEnable=0"));
                return;
            }
            ++GSupernovaManualTriggerSerial;
            UE_LOG(LogBridgeEndSky, Display, TEXT("End supernova manual trigger requested (serial=%llu)"),
                static_cast<unsigned long long>(GSupernovaManualTriggerSerial));
        }));
#endif

    float ComputeBurstSeed(uint32 Counter)
    {
        uint32 Hash = Counter * 0x9e3779b1u ^ uint32(FPlatformTime::Cycles());
        Hash ^= Hash >> 16;
        Hash *= 0x7feb352du;
        Hash ^= Hash >> 15;
        Hash *= 0x846ca68bu;
        Hash ^= Hash >> 16;
        return float(Hash & 0x00FFFFFFu) / float(0x01000000u);
    }

    void ClearSupernovaMpc(UMaterialParameterCollectionInstance& Parameters)
    {
        const FLinearColor Zero(0.0f, 0.0f, 0.0f, 0.0f);
        Parameters.SetVectorParameterValue(TEXT("EndSupernovaEnvelope"), Zero);
        Parameters.SetVectorParameterValue(TEXT("EndSupernovaDynamics"), Zero);
        Parameters.SetVectorParameterValue(TEXT("EndSupernovaScale"), Zero);
    }

    void SetCenter(UMaterialParameterCollectionInstance& Parameters, FName HighName, FName LowName, const FVector& Center)
    {
        const FVector High = FVector(FVector3f(Center));
        const FVector Low = Center - High;
        Parameters.SetVectorParameterValue(HighName, FLinearColor(High.X, High.Y, High.Z, 0.0f));
        Parameters.SetVectorParameterValue(LowName, FLinearColor(Low.X, Low.Y, Low.Z, 0.0f));
    }
}

FBridgeEndSky::FBridgeEndSky(UObject* Outer)
{
    if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McEndSkyDome.M_McEndSkyDome")))
    {
        Base->EnsureIsComplete();
        Material.Reset(UMaterialInstanceDynamic::Create(Base, Outer));
        Material->SetScalarParameterValue(TEXT("EndBlackHoleScreenLens"), 0.0f);
    }
    ShellParameters.Reset(LoadObject<UMaterialParameterCollection>(nullptr,
        TEXT("/Game/Bridge/MPC_McEndShell.MPC_McEndShell")));
}

FBridgeEndSky::~FBridgeEndSky()
{
    if (UWorld* World = LastParameterWorld.Get(); World && ShellParameters)
    {
        if (UMaterialParameterCollectionInstance* Parameters = World->GetParameterCollectionInstance(ShellParameters.Get()))
        {
            ClearSupernovaMpc(*Parameters);
        }
    }
    UnbindLens();
}

bool FBridgeEndSky::IsEnabled()
{
    return CVarEndEnabled.GetValueOnGameThread() != 0;
}

bool FBridgeEndSky::IsFlashEnabled()
{
    return CVarEndSupernovaEnable.GetValueOnGameThread() != 0;
}

void FBridgeEndSky::DiscardPendingManualTriggerIfNotInEnd()
{
    if (GSupernovaManualTriggerSerial != GSupernovaConsumedTriggerSerial)
    {
        GSupernovaConsumedTriggerSerial = GSupernovaManualTriggerSerial;
        UE_LOG(LogBridgeEndSky, Display, TEXT("End supernova manual trigger ignored outside The End dimension."));
    }
}

void FBridgeEndSky::StartSupernovaBurst(const TCHAR* Source, float DurationSec)
{
    Supernova = {};
    Supernova.bActive = true;
    Supernova.BurstAge = 0.0f;
    Supernova.DurationSec = DurationSec;
    Supernova.BurstSeed = ComputeBurstSeed(++BurstCounter);
    Supernova.FlowPhase = AccumulatedSupernovaFlow;
    LastLoggedPhase = 1;
    UE_LOG(LogBridgeEndSky, Display,
        TEXT("End supernova started: source=%s seed=%.4f duration=%.2fs intensity=%.2f jets=%.2f shellSweep=%.2f"),
        Source, Supernova.BurstSeed, DurationSec,
        FMath::Clamp(CVarEndSupernovaIntensity.GetValueOnGameThread(), 0.0f, 4.0f),
        FMath::Clamp(CVarEndSupernovaJetIntensity.GetValueOnGameThread(), 0.0f, 4.0f),
        FMath::Clamp(CVarEndSupernovaShellSweepIntensity.GetValueOnGameThread(), 0.0f, 4.0f));
}

void FBridgeEndSky::UpdateSupernova(float AnimationDt, float EndFlashSignal)
{
    const float Dt = FMath::Max(0.0f, AnimationDt);
    AutoRetriggerCooldown = FMath::Max(0.0f, AutoRetriggerCooldown - Dt);

    const float Flash = FMath::IsFinite(EndFlashSignal) ? FMath::Clamp(EndFlashSignal, 0.0f, 1.0f) : 0.0f;
    if (!bHasFlashSample)
    {
        bHasFlashSample = true;
        bFlashArmed = Flash <= SupernovaFlashArmThreshold;
    }
    else if (Flash <= SupernovaFlashArmThreshold)
    {
        bFlashArmed = true;
    }

    const bool bManualTrigger = GSupernovaManualTriggerSerial != GSupernovaConsumedTriggerSerial;
    if (bManualTrigger)
    {
        GSupernovaConsumedTriggerSerial = GSupernovaManualTriggerSerial;
    }

    const bool bEnabled = IsEnabled() && IsFlashEnabled();
    const float RawDuration = CVarEndSupernovaDurationSec.GetValueOnGameThread();
    const float DurationSec = FMath::IsFinite(RawDuration) ? FMath::Clamp(RawDuration, 1.0f, 20.0f) : SupernovaReferenceDurationSec;
    const float RawIntensity = CVarEndSupernovaIntensity.GetValueOnGameThread();
    const float MasterIntensity = FMath::IsFinite(RawIntensity) ? FMath::Clamp(RawIntensity, 0.0f, 4.0f) : 1.0f;
    const float RawJet = CVarEndSupernovaJetIntensity.GetValueOnGameThread();
    const float JetMult = FMath::IsFinite(RawJet) ? FMath::Clamp(RawJet, 0.0f, 4.0f) : 1.0f;
    const float RawSweep = CVarEndSupernovaShellSweepIntensity.GetValueOnGameThread();
    const float SweepMult = FMath::IsFinite(RawSweep) ? FMath::Clamp(RawSweep, 0.0f, 4.0f) : 1.0f;

    if (!bEnabled)
    {
        Supernova = {};
        Supernova.DurationSec = DurationSec;
        Supernova.FlowPhase = AccumulatedSupernovaFlow;
        LastLoggedPhase = 0;
        return;
    }

    const bool bAutoTrigger = bFlashArmed && Flash >= SupernovaFlashTriggerThreshold && AutoRetriggerCooldown <= 0.0f;
    if (bManualTrigger || bAutoTrigger)
    {
        if (bAutoTrigger && !bManualTrigger)
        {
            bFlashArmed = false;
            AutoRetriggerCooldown = FMath::Max(SupernovaMinRetriggerIntervalSec, DurationSec * 0.95f);
        }
        StartSupernovaBurst(bManualTrigger ? TEXT("console") : TEXT("mc_end_flash"), DurationSec);
    }

    if (!Supernova.bActive)
    {
        Supernova.DurationSec = DurationSec;
        Supernova.FlowPhase = AccumulatedSupernovaFlow;
        return;
    }

    Supernova.DurationSec = DurationSec;
    Supernova.BurstAge += Dt;
    if (Supernova.BurstAge >= DurationSec)
    {
        const float FinishedSeed = Supernova.BurstSeed;
        Supernova = {};
        Supernova.DurationSec = DurationSec;
        Supernova.FlowPhase = AccumulatedSupernovaFlow;
        if (LastLoggedPhase != 0)
        {
            UE_LOG(LogBridgeEndSky, Display, TEXT("End supernova completed (seed=%.4f duration=%.2fs)"),
                FinishedSeed, DurationSec);
            LastLoggedPhase = 0;
        }
        return;
    }

    // Reference timeline [0, 3.5] scaled proportionally to SupernovaDurationSec.
    const float T = Supernova.BurstAge * (SupernovaReferenceDurationSec / DurationSec);

    // Phase 1: Ignition (0.00 ~ 0.12s explosive rise, holds into peak, subsides by 1.10s).
    const float IgnRise = FMath::Pow(FMath::SmoothStep(0.00f, 0.12f, T), 0.62f);
    const float IgnDecay = 1.0f - FMath::SmoothStep(0.22f, 1.10f, T);
    Supernova.Ignition = IgnRise * IgnDecay;

    // Phase 2: Supernova PeakFlash (0.12 ~ 0.55s blinding crest with sharp asymmetric decay).
    const float PeakRise = FMath::SmoothStep(0.09f, 0.20f, T);
    const float PeakExp = T <= 0.20f ? 1.0f : FMath::Exp(-(T - 0.20f) * 3.6f);
    const float PeakCut = 1.0f - FMath::SmoothStep(1.10f, 1.45f, T);
    Supernova.PeakFlash = PeakRise * PeakExp * PeakCut;

    // Phase 3: Shockwave (0.18 ~ 1.85s nonlinear fast-then-slow blast wave across sky & 40% shell).
    const float SwU = FMath::Clamp((T - 0.18f) / (1.85f - 0.18f), 0.0f, 1.0f);
    Supernova.ShockwaveProgress = 1.0f - FMath::Pow(1.0f - SwU, 1.85f);
    const float SwFadeIn = FMath::SmoothStep(0.18f, 0.25f, T);
    const float SwFadeOut = 1.0f - FMath::SmoothStep(1.42f, 1.92f, T);
    Supernova.ShockwaveVisibility = SwFadeIn * SwFadeOut;

    const float WaveAlpha = FMath::Lerp(SupernovaWaveStartAngleRad, SupernovaWaveEndAngleRad, Supernova.ShockwaveProgress);
    const float ArrivalDelta = WaveAlpha - UE_HALF_PI;
    Supernova.ShellArrivalPulse = FMath::Exp(-FMath::Square(ArrivalDelta / 0.16f)) * Supernova.ShockwaveVisibility;

    // Phase 4: Exponential violet-gold cooling afterglow (0.60 ~ 3.50s).
    const float GlowRise = FMath::SmoothStep(0.14f, 0.50f, T);
    const float GlowExp = T <= 0.50f ? 1.0f : FMath::Exp(-(T - 0.50f) * 1.15f);
    const float GlowCut = 1.0f - FMath::SmoothStep(2.95f, 3.50f, T);
    Supernova.Afterglow = GlowRise * GlowExp * GlowCut;

    // Relativistic polar jets: fast pierce-out in Phase 2, far-end fracture/retraction in Phase 4.
    const float JetRise = FMath::SmoothStep(0.10f, 0.22f, T);
    const float JetExp = T <= 0.34f ? 1.0f : FMath::Exp(-(T - 0.34f) * 1.45f);
    const float JetCut = 1.0f - FMath::SmoothStep(2.35f, 2.95f, T);
    Supernova.JetStrength = (JetRise * JetExp * JetCut) * JetMult * MasterIntensity;

    const float JetOut = FMath::Pow(FMath::SmoothStep(0.10f, 0.30f, T), 0.55f);
    const float JetRetract = 1.0f - 0.72f * FMath::SmoothStep(0.75f, 2.85f, T);
    Supernova.JetReach = JetOut * JetRetract;

    // Monotonic integrated flow phase (never reverses as burst cools down).
    const float FlowScale = FMath::Clamp(MasterIntensity, 0.0f, 2.0f);
    const float ExtraFlowSpeed = (2.6f * Supernova.Ignition + 6.4f * Supernova.PeakFlash + 1.8f * Supernova.Afterglow) * FlowScale;
    AccumulatedSupernovaFlow += Dt * ExtraFlowSpeed;
    Supernova.FlowPhase = AccumulatedSupernovaFlow;

    Supernova.MasterIntensity = MasterIntensity;
    Supernova.ShellSweepIntensity = SweepMult * MasterIntensity;

    const int32 Phase = T < 0.12f ? 1 : (T < 0.55f ? 2 : (T < 1.85f ? 3 : 4));
    if (Phase > LastLoggedPhase)
    {
        LastLoggedPhase = Phase;
        UE_LOG(LogBridgeEndSky, Display,
            TEXT("End supernova phase=%d age=%.3fs ign=%.2f peak=%.2f shock=%.2f glow=%.2f jet=%.2f arrival=%.2f"),
            Phase, Supernova.BurstAge, Supernova.Ignition, Supernova.PeakFlash,
            Supernova.ShockwaveProgress, Supernova.Afterglow, Supernova.JetStrength, Supernova.ShellArrivalPulse);
    }
}

void FBridgeEndSky::UnbindLens()
{
    if (UCameraComponent* Camera = LensCamera.Get())
    {
        Camera->PostProcessSettings.WeightedBlendables.Array.RemoveAll([this](const FWeightedBlendable& Blendable)
        {
            return Blendable.Object == Lens.Get();
        });
    }
    LensCamera.Reset();
}

void FBridgeEndSky::UpdateShellParameters(UCameraComponent& Camera, const BridgeEndSkyContract::FShellFrame& Frame,
    double LiveRadiusCm)
{
    UMaterialParameterCollectionInstance* Parameters = ShellParameters && Camera.GetWorld()
        ? Camera.GetWorld()->GetParameterCollectionInstance(ShellParameters.Get()) : nullptr;
    const float RequestedLens = CVarEndLensStrength.GetValueOnGameThread();
    const bool bWantLens = Parameters && Material && IsEnabled() && CVarEndLensEnable.GetValueOnGameThread() != 0 &&
        FMath::IsFinite(RequestedLens) && RequestedLens > 0.0f;
    if (bWantLens && !bLensLoadAttempted)
    {
        bLensLoadAttempted = true;
        Lens.Reset(LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McEndLens.M_McEndLens")));
        if (Lens) Lens->EnsureIsComplete();
    }
    const float Strength = bWantLens && Lens ? FMath::Min(RequestedLens, 1.5f) : 0.0f;
    if (LensCamera.Get() != &Camera || Strength <= 0.0f) UnbindLens();
    if (Strength > 0.0f && !LensCamera.IsValid())
    {
        Camera.PostProcessSettings.WeightedBlendables.Array.Emplace(1.0f, Lens.Get());
        LensCamera = &Camera;
    }
    if (Parameters)
    {
        LastParameterWorld = Camera.GetWorld();
        const FVector Center = Frame.CenterCm();
        const FLinearColor Shape(float(Frame.RadiusCm), float(Frame.BendStartCm), float(Frame.FullBendCm),
            float(Frame.MaxPolarAngle));
        const bool bFirstUpdate = !PreviousCenterCm.IsSet();
        if (bFirstUpdate || Center != *PreviousCenterCm)
        {
            // The world flushes both halves of the LWC position in one MPC update.
            SetCenter(*Parameters, TEXT("EndShellCenterHigh"), TEXT("EndShellCenterLow"), Center);
            PreviousCenterCm = Center;
        }
        if (bFirstUpdate || Shape != PreviousShape)
        {
            Parameters->SetVectorParameterValue(TEXT("EndShellShape"), Shape);
            PreviousShape = Shape;
        }
        const double MaxTerrainDistanceCm = 2.0 * Frame.RadiusCm + 50000.0;
        Parameters->SetVectorParameterValue(TEXT("EndLensOptics"), FLinearColor(
            Optics.EffectiveRsBlocks * BridgeEndSkyContract::BlockCm, Strength,
            FMath::Max(Frame.FullBendCm, LiveRadiusCm), MaxTerrainDistanceCm));
        const FVector& Normal = Optics.WorldDiskNormal;
        Parameters->SetVectorParameterValue(TEXT("EndLensDiskNormal"), FLinearColor(Normal.X, Normal.Y, Normal.Z, 0.0f));

        const FLinearColor Envelope(Supernova.Ignition, Supernova.PeakFlash, Supernova.ShockwaveProgress, Supernova.Afterglow);
        const FLinearColor Dynamics(Supernova.BurstSeed, Supernova.JetStrength, Supernova.JetReach, Supernova.FlowPhase);
        const FLinearColor Scale(Supernova.MasterIntensity, Supernova.ShellSweepIntensity,
            Supernova.ShockwaveVisibility, Supernova.ShellArrivalPulse);
        if (!bHasSupernovaMpcState || Envelope != PreviousSupernovaEnvelope)
        {
            Parameters->SetVectorParameterValue(TEXT("EndSupernovaEnvelope"), Envelope);
            PreviousSupernovaEnvelope = Envelope;
        }
        if (!bHasSupernovaMpcState || Dynamics != PreviousSupernovaDynamics)
        {
            Parameters->SetVectorParameterValue(TEXT("EndSupernovaDynamics"), Dynamics);
            PreviousSupernovaDynamics = Dynamics;
        }
        if (!bHasSupernovaMpcState || Scale != PreviousSupernovaScale)
        {
            Parameters->SetVectorParameterValue(TEXT("EndSupernovaScale"), Scale);
            PreviousSupernovaScale = Scale;
        }
        bHasSupernovaMpcState = true;
    }
}

void FBridgeEndSky::SyncOrbitTable(float ObserverRadius, int32 StepBudget)
{
    const bool bUseTable = IsEnabled() && CVarEndOrbitCache.GetValueOnGameThread() != 0 &&
        GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5 && GPixelFormats[PF_G32R32F].Supported &&
        EnumHasAllFlags(GPixelFormats[PF_G32R32F].Capabilities, EPixelFormatCapabilities::TypedUAVStore);
    Material->SetScalarParameterValue(TEXT("EndBlackHoleOrbitReady"), bUseTable ? 1.0f : 0.0f);
    if (!bUseTable)
        return;
    if (!OrbitTable.IsValid())
    {
        OrbitTable.Reset(NewObject<UTextureRenderTarget2D>(Material->GetOuter()));
        OrbitTable->ClearColor = FLinearColor::Transparent;
        OrbitTable->bSupportsUAV = true;
        OrbitTable->Filter = TF_Bilinear;
        OrbitTable->AddressX = OrbitTable->AddressY = TA_Clamp;
        OrbitTable->InitCustomFormat(1024, 130, PF_G32R32F, true);
        Material->SetTextureParameterValue(TEXT("EndBlackHoleOrbitTable"), OrbitTable.Get());
    }
    if (LastOrbitRadius == ObserverRadius && LastOrbitBudget == StepBudget)
        return;
    LastOrbitRadius = ObserverRadius;
    LastOrbitBudget = StepBudget;
    // Texture init and this dispatch precede the frame's draw on the render command queue.
    // No GPU readback. A signed radius in the table header guards the material's first use.
    FTextureRenderTargetResource* Resource = OrbitTable->GameThread_GetRenderTargetResource();
    ENQUEUE_RENDER_COMMAND(McEndUpdateOrbitTable)(
        [Resource, ObserverRadius, StepBudget](FRHICommandListImmediate& RHICmdList)
        {
            if (!Resource || !Resource->GetRenderTargetTexture())
                return;
            FRDGBuilder Graph(RHICmdList);
            FRDGTextureRef Target = RegisterExternalTexture(Graph, Resource->GetRenderTargetTexture(), TEXT("McEndOrbitTable"));
            auto* Params = Graph.AllocParameters<FMcEndOrbitCS::FParameters>();
            Params->ObserverRadius = ObserverRadius;
            Params->StepBudget = uint32(StepBudget);
            Params->OutOrbit = Graph.CreateUAV(Target);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Minecraft End Schwarzschild orbits"),
                TShaderMapRef<FMcEndOrbitCS>(GetGlobalShaderMap(GMaxRHIFeatureLevel)), Params, FIntVector(16, 1, 1));
            Graph.SetTextureAccessFinal(Target, ERHIAccess::SRVMask);
            Graph.Execute();
        });
}

void FBridgeEndSky::Update(UCameraComponent& Camera, float ClockSeconds, float AnimationDt, float EndFlashSignal,
    const BridgeEndSkyContract::FShellFrame& Frame, double LiveRadiusCm)
{
    using namespace BridgeEndSkyContract;
    UpdateSupernova(AnimationDt, EndFlashSignal);

    const float RequestedRadius = CVarEndRadius.GetValueOnGameThread();
    const double Radius = FMath::IsFinite(RequestedRadius)
        ? FMath::Clamp(double(RequestedRadius), 1.0, Frame.RadiusCm / (4.5 * BlockCm)) : SchwarzschildRadius;
    Optics.WorldPosition = Frame.CenterCm();
    const FVector CenterRs = (Optics.WorldPosition - Camera.GetComponentLocation()) / (Radius * BlockCm);
    const FVector ToCenter = CenterRs.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
    BlackHoleDirection = ToCenter;

    const double Tilt = FMath::DegreesToRadians(FMath::Clamp(double(CVarEndTilt.GetValueOnGameThread()), 0.0, 180.0));
    double TiltSin, TiltCos, AzimuthSin, AzimuthCos;
    FMath::SinCos(&TiltSin, &TiltCos, Tilt);
    const double Azimuth = FMath::DegreesToRadians(CVarEndAzimuth.GetValueOnGameThread() - 113.0);
    FMath::SinCos(&AzimuthSin, &AzimuthCos, Azimuth);
    const FVector Normal(TiltSin * AzimuthCos, TiltSin * AzimuthSin, TiltCos);
    const FVector Axis(-AzimuthSin, AzimuthCos, 0.0);
    Optics.WorldDiskNormal = Normal;
    Optics.EffectiveRsBlocks = float(Radius);

    // The emitting gas travels along N x radial. Its velocity points most nearly
    // toward the eye at radial = N x eye-to-center. Face-on, neither wing dominates.
    const FVector Wing = FVector::CrossProduct(Normal, ToCenter);
    constexpr double BrightRidgeRs = 3.6;
    const double WingWeight = FMath::SmoothStep(0.0, 0.04, Wing.Size());
    Optics.BrightLimbDirection = (CenterRs + BrightRidgeRs * WingWeight * Wing.GetSafeNormal()).GetSafeNormal();
    const int32 Palette = FMath::Clamp(CVarEndPalette.GetValueOnGameThread(), 0, 2);
    const FLinearColor HotColors[] = {
        FLinearColor(1.38f, 0.86f, 0.36f), FLinearColor(0.84f, 0.96f, 1.24f), FLinearColor(1.06f, 1.12f, 1.26f)};
    FLinearColor KeyColor = HotColors[Palette];
    float PulseStrength = 1.0f;
    if (Supernova.bActive && Supernova.MasterIntensity > UE_SMALL_NUMBER)
    {
        const float LightScale = FMath::Clamp(Supernova.MasterIntensity, 0.0f, 2.5f);
        // Peak channel feeds EndKeyLight intensity alongside PulseStrength; keep peak around ~1.45 so
        // foreground End Stone gets vivid cold cyan/violet directional illumination without washing out block grain.
        const FLinearColor AfterglowTint(0.92f, 0.72f, 1.24f);
        const FLinearColor PeakTint(0.42f, 1.04f, 1.48f);
        const FLinearColor ArrivalTint(0.56f, 0.28f, 1.42f);
        KeyColor = FMath::Lerp(KeyColor, AfterglowTint, FMath::Clamp(Supernova.Afterglow * 0.68f * LightScale, 0.0f, 0.80f));
        KeyColor = FMath::Lerp(KeyColor, PeakTint,
            FMath::Clamp((0.50f * Supernova.Ignition + 1.05f * Supernova.PeakFlash) * LightScale, 0.0f, 0.95f));
        KeyColor = FMath::Lerp(KeyColor, ArrivalTint, FMath::Clamp(Supernova.ShellArrivalPulse * 0.90f * LightScale, 0.0f, 0.92f));
        PulseStrength = 1.0f + LightScale * (0.28f * Supernova.Ignition + 1.10f * Supernova.PeakFlash +
            0.72f * Supernova.ShellArrivalPulse + 0.20f * Supernova.Afterglow);
    }
    Optics.DiskKeyColor = KeyColor;
    Optics.PulseStrength = PulseStrength;
    UpdateShellParameters(Camera, Frame, LiveRadiusCm);

    if (Material.IsValid())
    {
        Material->SetScalarParameterValue(TEXT("EndBlackHoleEnabled"), IsEnabled() ? 1.0f : 0.0f);
        Material->SetVectorParameterValue(TEXT("EndBlackHoleCenterRs"), FLinearColor(CenterRs.X, CenterRs.Y, CenterRs.Z));
        Material->SetVectorParameterValue(TEXT("EndBlackHoleDiskNormal"), FLinearColor(Normal.X, Normal.Y, Normal.Z));
        Material->SetVectorParameterValue(TEXT("EndBlackHoleDiskAxis"), FLinearColor(Axis.X, Axis.Y, Axis.Z));
        // Fixed in the logical disk, so walking around it reveals the other side of the same plume.
        const FVector Outflow = FVector::CrossProduct(Normal, FVector::UpVector).GetSafeNormal(UE_SMALL_NUMBER, Axis);
        Material->SetVectorParameterValue(TEXT("EndBlackHoleOutflowAxis"), FLinearColor(Outflow.X, Outflow.Y, Outflow.Z));
        // Put the Galactic centre in the gap between the open edge of the shell and the disk.
        const FVector& Core = BridgeEndSkyContract::GalacticCore;
        const FVector& Pole = BridgeEndSkyContract::GalacticPole;
        Material->SetVectorParameterValue(TEXT("EndGalaxyCore"), FLinearColor(Core.X, Core.Y, Core.Z));
        Material->SetVectorParameterValue(TEXT("EndGalaxyPole"), FLinearColor(Pole.X, Pole.Y, Pole.Z));
        Material->SetScalarParameterValue(TEXT("EndBlackHoleClock"), ClockSeconds *
            FMath::Clamp(CVarEndRotationSpeed.GetValueOnGameThread(), 0.0f, 16.0f) + AccumulatedSupernovaFlow * 0.85f);
        Material->SetScalarParameterValue(TEXT("EndBlackHoleBrightness"), FMath::Clamp(CVarEndBrightness.GetValueOnGameThread(), 0.0f, 32.0f));
        Material->SetScalarParameterValue(TEXT("EndBlackHolePalette"), Palette);
        const int32 Steps = FMath::Clamp(CVarEndSteps.GetValueOnGameThread(), 44, 64);
        Material->SetScalarParameterValue(TEXT("EndBlackHoleSteps"), Steps);
        SyncOrbitTable(float(CenterRs.Size()), Steps);
    }
}
