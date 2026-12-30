#include "BridgeFluidFallsOptics.h"

#if !UE_BUILD_SHIPPING
#include "BridgeFluidFrame.h"
#include "Components/DirectionalLightComponent.h"
#include "HAL/IConsoleManager.h"
#include "HAL/FileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "UObject/UObjectIterator.h"

namespace BridgeFluidFalls::Optics
{
    // Fixed in the renderer's EV100 override path, after the bridge has computed
    // its own day/night, cave and underwater adjustments. QA process only.
    class FFixedExposure final : public FSceneViewExtensionBase
    {
        TWeakObjectPtr<UDirectionalLightComponent> Sun;
    public:
        const int32 EV;
        double LastEV = -1.;
        uint64 LastFrame = 0;
        FVector Forward = FVector::ZeroVector;
        FVector Light = FVector::ZeroVector;
        FFixedExposure(const FAutoRegister& AutoRegister, int32 InEV)
            : FSceneViewExtensionBase(AutoRegister), EV(InEV) {}

        void SetupView(FSceneViewFamily& Family, FSceneView& View) override
        {
            if (View.bIsSceneCapture || !Family.Scene) return;
            auto* World = Family.Scene->GetWorld();
            if (!World) return;
            if (!Sun.IsValid() || Sun->GetWorld() != World)
            {
                Sun.Reset();
                for (TObjectIterator<UDirectionalLightComponent> It; It; ++It)
                {
                    if (It->GetWorld() == World && It->GetFName() == TEXT("MinecraftSun"))
                    {
                        Sun = *It;
                        break;
                    }
                }
            }
            if (!Sun.IsValid()) return;
            Family.ExposureSettings.bFixed = true;
            Family.ExposureSettings.FixedEV100 = EV;
            auto& Post = View.FinalPostProcessSettings;
            Post.LocalExposureHighlightContrastScale = 1.f;
            Post.LocalExposureShadowContrastScale = 1.f;
            Post.LocalExposureDetailStrength = 1.f;
            Post.MotionBlurAmount = 0.f;
            Forward = View.GetViewDirection();
            Light = -Sun->GetDirection();
        }

        void BeginRenderViewFamily(FSceneViewFamily& Family) override
        {
            if (Family.Views.IsEmpty() || Family.Views[0]->bIsSceneCapture) return;
            LastEV = Family.ExposureSettings.bFixed ? double(Family.ExposureSettings.FixedEV100) : -1.;
            LastFrame = GFrameCounter;
        }
    };

    static bool SetSwitch(const TCHAR* Name, int32 Value)
    {
        auto* Var = IConsoleManager::Get().FindConsoleVariable(Name);
        if (!Var) return false;
        Var->Set(Value, ECVF_SetByConsole);
        return Var->GetInt() == Value;
    }

    static TSharedPtr<FFixedExposure, ESPMode::ThreadSafe> Start()
    {
        FString Directory, Profile;
        if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeRippleProbe="), Directory) ||
            Directory.IsEmpty()) return nullptr;
        const FString Path = Directory / TEXT("r05-profile.txt");
        if (!IFileManager::Get().FileExists(*Path) || !FFileHelper::LoadFileToString(Profile, *Path)) return nullptr;

        TArray<FString> Fields;
        if (Profile.ParseIntoArrayWS(Fields) != 2) return nullptr;
        int32 EV = 0, Mist = -1;
        if (!LexTryParseString(EV, *Fields[0]) || EV < 1 || EV > 12 ||
            !LexTryParseString(Mist, *Fields[1]) || Mist < -2 || Mist > 2) return nullptr;

        bool bReady = SetSwitch(TEXT("mc.Water.P3.SurfaceParticles"), Mist == -2 ? 0 : 1);
        if (Mist >= 0)
        {
            bReady &= SetSwitch(TEXT("mc.Fluid.Impacts"), 1);
            bReady &= SetSwitch(TEXT("mc.Fluid.Impacts.Mist"), Mist);
            bReady &= SetSwitch(TEXT("mc.Fluid.Impacts.Trace"), 1);
        }
        else if (IConsoleManager::Get().FindConsoleVariable(TEXT("mc.Fluid.Impacts")))
        {
            bReady &= SetSwitch(TEXT("mc.Fluid.Impacts"), 0);
        }
        UE_LOG(LogTemp, Display, TEXT("FallsOpticsProfile ev=%d mist=%d ready=%d"), EV, Mist, bReady);
        if (!bReady) return nullptr;
        return FSceneViewExtensions::NewExtension<FFixedExposure>(EV);
    }

    void Record(const BridgeFluid::FFrame& Frame, uint64 Snapshot)
    {
        static const auto Fixed = Start();
        if (!Fixed) return;
        const auto& D = Fixed->Forward;
        const auto& L = Fixed->Light;
        UE_LOG(LogTemp, Display,
            TEXT("FallsOptics snap=%llu wet=%d view=%llu age=%llu ev=%.4f forward=%.6f,%.6f,%.6f sun=%.6f,%.6f,%.6f"),
            Snapshot, Frame.bWet, Fixed->LastFrame, uint64(GFrameCounter)-Fixed->LastFrame,
            Fixed->LastEV, D.X, D.Y, D.Z, L.X, L.Y, L.Z);
    }
}
#endif
