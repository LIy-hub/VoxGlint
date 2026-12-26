#include "BridgeUpscaling.h"
#include "BridgeMetalFX.h"

#include "DynamicRHI.h"
#include "HAL/IConsoleManager.h"
#include "Modules/ModuleManager.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderingThread.h"
#include "SceneViewExtension.h"
#include "TemporalUpscaler.h"

#if MCUE_WITH_DLSS
#include "DLSSLibrary.h"
#endif

#if MCUE_WITH_XESS
#include "XeSSBlueprintLibrary.h"
#endif

namespace BridgeUpscaling
{
    namespace
    {
        constexpr const TCHAR* EnableVariables[] = {
            nullptr, TEXT("r.NGX.DLSS.Enable"), TEXT("r.FidelityFX.FSR.Enabled"), TEXT("r.XeSS.Enabled")
        };

        int32 ClosestQualityForPercentage(float Pct)
        {
            if (Pct >= 95.0f) return 4; // Native AA
            if (Pct >= 63.0f) return 0; // Quality
            if (Pct >= 55.0f) return 1; // Balanced
            if (Pct >= 45.0f) return 2; // Performance
            return 3;                   // Ultra Performance
        }

        class FUpscalerObserver final : public FSceneViewExtensionBase
        {
        public:
            explicit FUpscalerObserver(const FAutoRegister& AutoRegister) : FSceneViewExtensionBase(AutoRegister) {}

            int32 GetPriority() const override { return MIN_int32; }

#if PLATFORM_MAC
            void BeginRenderViewFamily(FSceneViewFamily& Family) override
            {
                BridgeMetalFX::Attach(Family);
            }
#endif
            void PreRenderViewFamily_RenderThread(FRDGBuilder&, FSceneViewFamily& Family) override
            {
                if (Family.Views.IsEmpty() || !Family.Views[0]->bIsGameView || Family.Views[0]->bIsSceneCapture ||
                    Family.Views[0]->bIsReflectionCapture || Family.Views[0]->bIsPlanarReflection)
                {
                    return;
                }
                EMethod Method = EMethod::TSR;
                if (const auto* Upscaler = Family.GetTemporalUpscalerInterface())
                {
                    const FStringView DebugName(Upscaler->GetDebugName());
                    for (EMethod Candidate : {EMethod::DLSS, EMethod::FSR, EMethod::XeSS})
                    {
                        if (DebugName.Contains(Name(Candidate), ESearchCase::IgnoreCase))
                        {
                            Method = Candidate;
                            break;
                        }
                    }
                }
#if PLATFORM_MAC
                const bool bEncoded = BridgeMetalFX::ConsumeEncoded();
                if (Family.Views[0]->AntiAliasingMethod == AAM_TemporalAA && !Family.GetTemporalUpscalerInterface())
                    Method = bEncoded && Family.GetPrimarySpatialUpscalerInterface() ? EMethod::MetalFXSpatial : EMethod::TemporalAA;
#endif
                PendingMethod = Method;
                if (GUsingNullRHI)
                {
                    Observed.Store(Method);
                    ObservedRevision.Store(RenderRevision);
                }
            }

            void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
                FPostProcessingPassDelegateArray& Callbacks, bool) override
            {
                if (Pass == EPostProcessingPass::BeforeDOF && View.bIsGameView && !View.bIsSceneCapture &&
                    !View.bIsReflectionCapture && !View.bIsPlanarReflection)
                {
                    Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FUpscalerObserver::ReadSizes));
                }
            }

            TAtomic<EMethod> Observed{EMethod::Pending};
            TAtomic<uint32> ObservedRevision{0};
            TAtomic<uint64> Dimensions{0};
            uint32 RequestedRevision = 0;
            uint32 RenderRevision = 0;

        private:
            FScreenPassTexture ReadSizes(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
            {
                const FIntPoint Input = Inputs.GetInput(EPostProcessMaterialInput::SceneColor).ViewRect.Size();
                const FIntPoint Output = View.UnscaledViewRect.Size();
                Dimensions.Store(uint64(uint16(Input.X)) | (uint64(uint16(Input.Y)) << 16) |
                    (uint64(uint16(Output.X)) << 32) | (uint64(uint16(Output.Y)) << 48));
                Observed.Store(PendingMethod);
                ObservedRevision.Store(RenderRevision);
                return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
            }

            EMethod PendingMethod = EMethod::TSR;
        };

        TSharedPtr<FUpscalerObserver, ESPMode::ThreadSafe> Observer;

        void SetInt(const TCHAR* Name, int32 Value)
        {
            if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
                Variable && Variable->GetInt() != Value)
            {
                static const FName Tag(TEXT("MinecraftBridgeUpscaler"));
                Variable->Set(Value, ECVF_SetByGameOverride, Tag);
            }
        }
    }

    FSettings Resolve(int32 Requested, int32 Quality, int32 TargetHeight, int32 ViewportHeight)
    {
        FSettings Result;
        Result.Requested = static_cast<EMethod>(FMath::Clamp(Requested, 0, 3));
        Result.Quality = Quality == INDEX_NONE ? 0 : FMath::Clamp(Quality, 0, 4);
        const bool bHasTargetHeight = TargetHeight > 0 && ViewportHeight > 0;
        const float RawTargetPct = bHasTargetHeight ? (float(TargetHeight) * 100.0f / float(ViewportHeight)) : 0.0f;

        if (Result.Requested == EMethod::TSR || !GDynamicRHI ||
            GDynamicRHI->GetInterfaceType() != ERHIInterfaceType::D3D12 || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM6)
        {
            if (bHasTargetHeight)
            {
                Result.bCustomScale = true;
                Result.RenderPercentage = FMath::Clamp(RawTargetPct, 33.0f, 150.0f);
            }
            return Result;
        }

        const int32 Mode = Result.Quality;
        switch (Result.Requested)
        {
#if MCUE_WITH_DLSS
        case EMethod::DLSS:
        {
            if (!FModuleManager::Get().IsModuleLoaded(TEXT("DLSS")))
            {
                break;
            }
            if (bHasTargetHeight)
            {
                if (UDLSSLibrary::IsDLSSSupported())
                {
                    float MinPct = 33.34f, MaxPct = 100.0f;
                    UDLSSLibrary::GetDLSSScreenPercentageRange(MinPct, MaxPct);
                    MinPct = MinPct > 0.0f ? FMath::Max(MinPct, 33.34f) : 33.34f;
                    MaxPct = MaxPct > 0.0f ? FMath::Min(MaxPct, 100.0f) : 100.0f;
                    Result.RenderPercentage = FMath::Clamp(RawTargetPct, MinPct, MaxPct);
                    Result.Quality = ClosestQualityForPercentage(Result.RenderPercentage);
                    Result.bCustomScale = true;
                }
                break;
            }
            constexpr UDLSSMode Modes[] = {
                UDLSSMode::Quality, UDLSSMode::Balanced, UDLSSMode::Performance,
                UDLSSMode::UltraPerformance, UDLSSMode::DLAA
            };
            bool bSupported = false;
            bool bFixed = false;
            float Min = 0.0f, Max = 0.0f, Sharpness = 0.0f;
            UDLSSLibrary::GetDLSSModeInformation(Modes[Mode], FVector2D::ZeroVector, bSupported,
                Result.RenderPercentage, bFixed, Min, Max, Sharpness);
            if (!bSupported)
            {
                Result.RenderPercentage = 0.0f;
            }
            else if (Mode == 4 && Result.RenderPercentage <= 0.0f)
            {
                Result.RenderPercentage = 100.0f;
            }
            break;
        }
#endif
        case EMethod::FSR:
            if (FModuleManager::Get().IsModuleLoaded(TEXT("FFXFSRTemporalUpscaling")))
            {
                Result.Active = EMethod::FSR;
                if (bHasTargetHeight)
                {
                    Result.bCustomScale = true;
                    Result.RenderPercentage = FMath::Clamp(RawTargetPct, 33.34f, 100.0f);
                    Result.Quality = ClosestQualityForPercentage(Result.RenderPercentage);
                }
                return Result;
            }
            break;
#if MCUE_WITH_XESS
        case EMethod::XeSS:
        {
            constexpr EXeSSQualityMode Modes[] = {
                EXeSSQualityMode::Quality, EXeSSQualityMode::Balanced, EXeSSQualityMode::Performance,
                EXeSSQualityMode::UltraPerformance, EXeSSQualityMode::AntiAliasing
            };
            if (FModuleManager::Get().IsModuleLoaded(TEXT("XeSSCore")) && UXeSSBlueprintLibrary::IsXeSSSupported())
            {
                if (bHasTargetHeight)
                {
                    Result.bCustomScale = true;
                    Result.RenderPercentage = FMath::Clamp(RawTargetPct, 33.34f, 100.0f);
                    Result.Quality = ClosestQualityForPercentage(Result.RenderPercentage);
                }
                else
                {
                    UXeSSBlueprintLibrary::GetXeSSQualityModeInformation(Modes[Mode], Result.RenderPercentage);
                    if (Mode == 4 && Result.RenderPercentage <= 0.0f)
                    {
                        Result.RenderPercentage = 100.0f;
                    }
                }
            }
            break;
        }
#endif
        default:
            break;
        }
        if (Result.RenderPercentage > 0.0f)
        {
            Result.Active = Result.Requested;
        }
        else if (bHasTargetHeight)
        {
            // Fallback to TSR still honors the requested target render height.
            Result.bCustomScale = true;
            Result.RenderPercentage = FMath::Clamp(RawTargetPct, 33.0f, 150.0f);
        }
        return Result;
    }

    void Apply(const FSettings& Settings, bool bForceFsrQualityRefresh)
    {
        if (!Observer)
        {
            Observer = FSceneViewExtensions::NewExtension<FUpscalerObserver>();
        }
        // Older view families already queued on the render thread belong to the previous settings.
        const uint32 Revision = ++Observer->RequestedRevision;
        ENQUEUE_RENDER_COMMAND(BridgeUpscalerSettingsChanged)(
            [Revision, Target = Observer](FRHICommandListImmediate&)
            {
                Target->RenderRevision = Revision;
            });

        const int32 Active = int32(Settings.Active);
        const IConsoleVariable* FsrEnabled = IConsoleManager::Get().FindConsoleVariable(EnableVariables[int32(EMethod::FSR)]);
        const bool bWasFsrEnabled = FsrEnabled && FsrEnabled->GetInt() != 0;
        const bool bLeavingFsr = Settings.Active != EMethod::FSR && bWasFsrEnabled;
        for (int32 Index = 1; Index < UE_ARRAY_COUNT(EnableVariables); ++Index)
        {
            if (Index != Active)
            {
                SetInt(EnableVariables[Index], 0);
            }
        }
        if (bLeavingFsr && FsrEnabled->GetInt() == 0)
        {
            // FSR restores the previous value and flags but leaves its SetByCode history entry.
            IConsoleVariable* ScreenPercentage = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage"));
            if (ScreenPercentage && (ScreenPercentage->GetFlags() & ECVF_SetByMask) < ECVF_SetByCode)
            {
                ScreenPercentage->Unset(ECVF_SetByCode);
            }
        }
        if (Settings.Active == EMethod::FSR)
        {
            constexpr int32 FsrModes[] = {1, 2, 3, 4, 0};
            const int32 FsrMode = FsrModes[FMath::Clamp(Settings.Quality, 0, 4)];
            if (bForceFsrQualityRefresh && bWasFsrEnabled && !Settings.bCustomScale)
            {
                SetInt(TEXT("r.FidelityFX.FSR.QualityMode"), FsrMode == 0 ? 1 : 0);
            }
            SetInt(TEXT("r.FidelityFX.FSR.QualityMode"), FsrMode);
        }
        if (Settings.Active == EMethod::XeSS)
        {
            constexpr int32 XeSSModes[] = {3, 2, 1, 0, 6};
            SetInt(TEXT("r.XeSS.Quality"), XeSSModes[FMath::Clamp(Settings.Quality, 0, 4)]);
        }
        if (Active != 0)
        {
            SetInt(EnableVariables[Active], 1);
        }
    }

    EMethod ObservedMethod()
    {
        return Observer && Observer->ObservedRevision.Load() == Observer->RequestedRevision
            ? Observer->Observed.Load() : EMethod::Pending;
    }

    uint64 ObservedDimensions()
    {
        return Observer ? Observer->Dimensions.Load() : 0;
    }

    const TCHAR* Name(EMethod Method)
    {
        switch (Method)
        {
        case EMethod::TSR: return TEXT("TSR");
        case EMethod::TemporalAA: return TEXT("TAA");
        case EMethod::MetalFXSpatial: return TEXT("MetalFXSpatial");
        case EMethod::DLSS: return TEXT("DLSS");
        case EMethod::FSR: return TEXT("FSR");
        case EMethod::XeSS: return TEXT("XeSS");
        default: return TEXT("Pending");
        }
    }
}
