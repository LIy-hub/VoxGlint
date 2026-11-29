#include "BridgeAurora.h"

#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GenerateMips.h"
#include "GlobalShader.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/Float16Color.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/ScopeLock.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"
#include "RHIGPUReadback.h"
#include "RHIStaticStates.h"
#include "SceneViewExtension.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftAurora, Log, All);

namespace
{
    DECLARE_GPU_STAT_NAMED(McAuroraProjectSH, TEXT("Minecraft Aurora SH projection"));
    DECLARE_GPU_STAT_NAMED(McAuroraCloudReadback, TEXT("Minecraft Aurora SH readback"));

    TAutoConsoleVariable<int32> CVarAuroraEnabled(TEXT("mcue.Aurora.Enabled"), 1,
        TEXT("Enables visible Overworld aurora and includes its radiance in the world light field."));
    TAutoConsoleVariable<float> CVarAuroraIntensity(TEXT("mcue.Aurora.Intensity"), 8.0f,
        TEXT("Aurora emission scale for a 60 km reference path."));
    TAutoConsoleVariable<int32> CVarAuroraPalette(TEXT("mcue.Aurora.Palette"), 0,
        TEXT("Aurora palette: 0 artistic, 1 physical reference."));
    TAutoConsoleVariable<int32> CVarAuroraPerformance(TEXT("mcue.Aurora.Performance"), 1,
        TEXT("Enables the six-step aurora in the Performance preset."));
    TAutoConsoleVariable<int32> CVarAuroraInSkyLightCapture(TEXT("mcue.Aurora.InSkyLightCapture"), 0,
        TEXT("Include aurora in realtime SkyLight captures. Disabled for the sealed illumination calibration."));
    TAutoConsoleVariable<float> CVarSkyLightCaptureScale(TEXT("mcue.Aurora.SkyLightCaptureScale"), 0.15f,
        TEXT("Radiance scale for the lightweight aurora pass in realtime SkyLight captures."));
    TAutoConsoleVariable<float> CVarWaterNightSkyScale(TEXT("mcue.Water.NightSkyReflectionScale"), 2.1f,
        TEXT("Aurora and galaxy radiance scale for the directional water reflection."));
    TAutoConsoleVariable<float> CVarAuroraFilaments(TEXT("mcue.Aurora.FilamentStrength"), 0.63f,
        TEXT("Aurora filament contrast."));
    TAutoConsoleVariable<float> CVarAuroraColorShiftStrength(TEXT("mcue.Aurora.ColorShiftStrength"), 0.86f,
        TEXT("Blend strength of the three artistic aurora spectra."));
    TAutoConsoleVariable<float> CVarAuroraColorShiftSpeed(TEXT("mcue.Aurora.ColorShiftSpeed"), 0.010f,
        TEXT("Artistic aurora color phase travel, in cycles per second."));
    TAutoConsoleVariable<float> CVarAuroraOffset(TEXT("mcue.Aurora.BeltOffsetKm"), 0.0f,
        TEXT("World-space offset along the aurora field cross axis, in kilometres."));
#if !UE_BUILD_SHIPPING
    TAutoConsoleVariable<float> CVarAuroraClock(TEXT("mcue.Aurora.Clock"), -1.0f,
        TEXT("Test-only fixed aurora animation time in seconds, or -1 for the world clock."));
#endif

    constexpr int32 CoefficientCount = 9;
    constexpr int32 WaterProjectionSize = 384;

    struct FAuroraFrame
    {
        FVector4f Geometry{65.0f, 125.0f, 1620.0f, 25.0f};
        FVector4f Motion{0.57357644f, 0.81915204f, 0.78f, 0.0f};
        FVector4f Light{0.0f, 0.0f, 0.63f, 0.04361939f};
        FVector2f ColorShift{0.86f, 0.010f};
        FVector3f Twilight = FVector3f::ZeroVector;
        FVector3f Moonrise = FVector3f::ZeroVector;
        FVector4f NightSky{78.0f, 0.014f, 0.0f, 0.0f};
        FVector3f RadiiAndAnchorHeight{6360.0f, 6420.0f, 2.0f};
        FVector2f NightRotation{1.0f, 0.0f};
        float Clock = 0.0f;
        float QualityTier = 2.0f;
        FTextureResource* Galaxy = nullptr;
        FTextureResource* Field = nullptr;
        FTextureResource* Target = nullptr;
        FTextureResource* WaterTarget = nullptr;
        FVector3f WaterSky = FVector3f::ZeroVector;
        float WaterAuroraGain = 0.0f;
        bool bNight = false;
        uint32 CloudEpoch = 0;
    };

    FLinearColor AsColor(FVector4f Value)
    {
        return FLinearColor(Value.X, Value.Y, Value.Z, Value.W);
    }

    FVector3f DirectionalTint(const FVector3f& Direction, float Weight)
    {
        const FVector2f Azimuth = FVector2f(Direction.X, Direction.Y).GetSafeNormal();
        return FVector3f(Azimuth.X, Azimuth.Y, Weight);
    }

    class FProjectAuroraLightFieldCS : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FProjectAuroraLightFieldCS);
        SHADER_USE_PARAMETER_STRUCT(FProjectAuroraLightFieldCS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, GalaxyTexture)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, AuroraFieldTexture)
            SHADER_PARAMETER_SAMPLER(SamplerState, GalaxySampler)
            SHADER_PARAMETER_SAMPLER(SamplerState, AuroraFieldSampler)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, LightField)
            SHADER_PARAMETER(FVector4f, AuroraGeometry)
            SHADER_PARAMETER(FVector4f, AuroraMotion)
            SHADER_PARAMETER(FVector4f, AuroraLight)
            SHADER_PARAMETER(FVector2f, AuroraColorShift)
            SHADER_PARAMETER(FVector3f, AuroraTwilight)
            SHADER_PARAMETER(FVector3f, AuroraMoonrise)
            SHADER_PARAMETER(float, AuroraClock)
            SHADER_PARAMETER(float, AuroraQualityTier)
            SHADER_PARAMETER(FVector3f, AtmosphereRadiiAndAnchorHeight)
            SHADER_PARAMETER(FVector2f, NightRotation)
            SHADER_PARAMETER(FVector4f, NightSky)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FProjectAuroraLightFieldCS, "/MinecraftUEViewer/Private/McAuroraLightField.usf",
        "ProjectAuroraLightFieldCS", SF_Compute);

    class FProjectWaterNightSkyCS : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FProjectWaterNightSkyCS);
        SHADER_USE_PARAMETER_STRUCT(FProjectWaterNightSkyCS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, GalaxyTexture)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, AuroraFieldTexture)
            SHADER_PARAMETER_SAMPLER(SamplerState, GalaxySampler)
            SHADER_PARAMETER_SAMPLER(SamplerState, AuroraFieldSampler)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, NightProjection)
            SHADER_PARAMETER(uint32, ProjectionSize)
            SHADER_PARAMETER(FVector4f, AuroraGeometry)
            SHADER_PARAMETER(FVector4f, AuroraMotion)
            SHADER_PARAMETER(FVector4f, AuroraLight)
            SHADER_PARAMETER(FVector2f, AuroraColorShift)
            SHADER_PARAMETER(FVector3f, AuroraTwilight)
            SHADER_PARAMETER(FVector3f, AuroraMoonrise)
            SHADER_PARAMETER(float, AuroraClock)
            SHADER_PARAMETER(FVector2f, AtmosphereRadii)
            SHADER_PARAMETER(FVector2f, NightRotation)
            SHADER_PARAMETER(FVector3f, WaterSky)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FProjectWaterNightSkyCS, "/MinecraftUEViewer/Private/McWaterNightProjection.usf",
        "ProjectWaterNightSkyCS", SF_Compute);
}

class FBridgeAuroraView final : public FWorldSceneViewExtension
{
public:
    FBridgeAuroraView(const FAutoRegister& AutoRegister, UWorld* World)
        : FWorldSceneViewExtension(AutoRegister, World)
    {
#if !UE_BUILD_SHIPPING
        FParse::Value(FCommandLine::Get(), TEXT("BridgeAuroraProbeDir="), ProbeDir);
#endif
    }

    void SetFrame(FAuroraFrame Frame)
    {
        Frame.CloudEpoch = GameFrame.CloudEpoch + uint32(GameFrame.bNight != Frame.bNight);
        GameFrame = Frame;
    }

    void Reset()
    {
        GameFrame.bNight = false;
        ++GameFrame.CloudEpoch;
    }

    FBridgeAuroraCloudLight GetCloudLight() const
    {
        if (!GameFrame.bNight)
            return {};

        FScopeLock Lock(&CloudLightMutex);
        return PublishedCloudEpoch == GameFrame.CloudEpoch ? PublishedCloudLight : FBridgeAuroraCloudLight{};
    }

    void BeginRenderViewFamily(FSceneViewFamily&) override
    {
        int32 Request = INDEX_NONE;
        float RequestedClock = -1.0f;
#if !UE_BUILD_SHIPPING
        if (!ProbeDir.IsEmpty() && FPlatformTime::Seconds() >= NextProbeRead)
        {
            NextProbeRead = FPlatformTime::Seconds() + 0.05;
            const FString Path = FPaths::Combine(ProbeDir, TEXT("sh-request.txt"));
            const int64 Bytes = IFileManager::Get().FileSize(*Path);
            FString Text;
            if (Bytes > 0 && Bytes < 64 && FFileHelper::LoadFileToString(Text, *Path))
            {
                TArray<FString> Fields;
                Text.ParseIntoArrayWS(Fields);
                int32 Number;
                float Time = -1.0f;
                if ((Fields.Num() == 1 || Fields.Num() == 2) &&
                    LexTryParseString(Number, *Fields[0]) && Number >= 0 &&
                    (Fields.Num() == 1 || (LexTryParseString(Time, *Fields[1]) && FMath::IsFinite(Time) && Time >= 0.0f)))
                {
                    GameProbe = Number;
                    GameProbeClock = Time;
                }
            }
        }
        Request = GameProbe;
        RequestedClock = GameProbeClock;
#endif
        ENQUEUE_RENDER_COMMAND(MinecraftAuroraFrame)(
            [Self = StaticCastSharedRef<FBridgeAuroraView>(AsShared()), Frame = GameFrame, Request, RequestedClock](FRHICommandListImmediate&)
            {
                Self->RenderFrame = Frame;
                Self->RenderProbe = Request;
                Self->RenderProbeClock = RequestedClock;
            });
    }

    void PostRenderViewFamily_RenderThread(FRDGBuilder& Graph, FSceneViewFamily& Family) override
    {
#if !UE_BUILD_SHIPPING
        PublishProbe();
        const bool bProbe = !ProbeDir.IsEmpty() && RenderProbe != INDEX_NONE && RenderProbe != DispatchedProbe &&
                            PendingProbe == INDEX_NONE;
#else
        constexpr bool bProbe = false;
#endif
        const FAuroraFrame& Frame = RenderFrame;
        UpdateWaterNightProjection(Graph, Family, Frame);
        PublishCloudLight(Frame);
        if (!Frame.Target || !Frame.Target->TextureRHI)
            return;

        if (!Frame.bNight)
        {
            if (bHasField)
            {
                FRDGTextureRef Target = RegisterExternalTexture(Graph, Frame.Target->TextureRHI, TEXT("Minecraft.Aurora.SH"));
                AddClearUAVPass(Graph, Graph.CreateUAV(Target), FVector4f(0.0f, 0.0f, 0.0f, 0.0f));
                Graph.SetTextureAccessFinal(Target, ERHIAccess::SRVMask);
                bHasField = false;
            }
            return;
        }

        const double Now = FPlatformTime::Seconds();
        const bool bChanged = !bHasField || Frame.Light != LastLight || Frame.Motion != LastMotion ||
                              Frame.RadiiAndAnchorHeight != LastRadiiAndAnchorHeight ||
                              FMath::Abs(Frame.NightSky.Z - LastNightSky.Z) > 0.01f ||
                              FMath::Abs(Frame.NightSky.W - LastNightSky.W) > 0.01f ||
                              Frame.NightSky.X != LastNightSky.X || Frame.NightSky.Y != LastNightSky.Y ||
                              Frame.NightRotation != LastRotation;
        if (!bProbe && (Now < NextProjection || (!bChanged && Frame.Light.X <= 0.001f)))
            return;

        const FSceneView* SceneView = Family.Views.IsEmpty() ? nullptr : Family.Views[0];
        if (!SceneView || !SceneView->bIsGameView || SceneView->bIsSceneCapture || SceneView->bIsReflectionCapture ||
            !SceneView->ViewUniformBuffer || !Frame.Galaxy || !Frame.Galaxy->TextureRHI ||
            !Frame.Field || !Frame.Field->TextureRHI)
        {
            return;
        }

        FRDGTextureRef Target = RegisterExternalTexture(Graph, Frame.Target->TextureRHI, TEXT("Minecraft.Aurora.SH"));
        auto* Parameters = Graph.AllocParameters<FProjectAuroraLightFieldCS::FParameters>();
        Parameters->View = SceneView->ViewUniformBuffer;
        Parameters->GalaxyTexture = RegisterExternalTexture(Graph, Frame.Galaxy->TextureRHI, TEXT("Minecraft.Aurora.Galaxy"));
        Parameters->AuroraFieldTexture = RegisterExternalTexture(Graph, Frame.Field->TextureRHI, TEXT("Minecraft.Aurora.Noise"));
        Parameters->GalaxySampler = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Clamp>::GetRHI();
        Parameters->AuroraFieldSampler = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap>::GetRHI();
        Parameters->LightField = Graph.CreateUAV(Target);
        Parameters->AuroraGeometry = Frame.Geometry;
        Parameters->AuroraMotion = Frame.Motion;
        Parameters->AuroraLight = Frame.Light;
        Parameters->AuroraColorShift = Frame.ColorShift;
        Parameters->AuroraTwilight = Frame.Twilight;
        Parameters->AuroraMoonrise = Frame.Moonrise;
        Parameters->AuroraClock = bProbe && RenderProbeClock >= 0.0f ? RenderProbeClock : Frame.Clock;
        Parameters->AuroraQualityTier = Frame.QualityTier;
        Parameters->AtmosphereRadiiAndAnchorHeight = Frame.RadiiAndAnchorHeight;
        Parameters->NightRotation = Frame.NightRotation;
        Parameters->NightSky = Frame.NightSky;
        TShaderMapRef<FProjectAuroraLightFieldCS> Shader(GetGlobalShaderMap(SceneView->GetFeatureLevel()));
        {
            RDG_EVENT_SCOPE_STAT(Graph, McAuroraProjectSH, "Minecraft.Aurora.ProjectSH");
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("ProjectAuroraField"),
                ERDGPassFlags::Compute | ERDGPassFlags::NeverCull, Shader, Parameters, FIntVector(1, 1, 1));
        }

        bHasField = true;
        LastLight = Frame.Light;
        LastMotion = Frame.Motion;
        LastRadiiAndAnchorHeight = Frame.RadiiAndAnchorHeight;
        LastNightSky = Frame.NightSky;
        LastRotation = Frame.NightRotation;
        NextProjection = Now + 0.10;
        if (!bCloudReadPending && Parameters->AuroraClock == Frame.Clock)
        {
            RDG_EVENT_SCOPE_STAT(Graph, McAuroraCloudReadback, "Minecraft.Aurora.ReadCloudLight");
            if (!CloudReadback)
                CloudReadback = MakeUnique<FRHIGPUTextureReadback>(TEXT("Minecraft.Aurora.CloudLight"));

            AddEnqueueCopyPass(Graph, CloudReadback.Get(), Target, FResolveRect(0, 0, CoefficientCount, 1));
            PendingCloudEpoch = Frame.CloudEpoch;
            bCloudReadPending = true;
        }
#if !UE_BUILD_SHIPPING
        if (bProbe)
        {
            if (!Readback)
                Readback = MakeUnique<FRHIGPUTextureReadback>(TEXT("Minecraft.Aurora.Probe"));
            AddEnqueueCopyPass(Graph, Readback.Get(), Target, FResolveRect(0, 0, CoefficientCount, 1));
            PendingProbe = DispatchedProbe = RenderProbe;
            ProbeClock = Parameters->AuroraClock;
            ProbeDirection = SceneView->GetViewDirection();
        }
#endif
        Graph.SetTextureAccessFinal(Target, ERHIAccess::SRVMask);
    }

private:
    void UpdateWaterNightProjection(FRDGBuilder& Graph, FSceneViewFamily& Family, const FAuroraFrame& Frame)
    {
        const FSceneView* View = Family.Views.IsEmpty() ? nullptr : Family.Views[0];
        if (!Frame.bNight || !Frame.WaterTarget || !Frame.WaterTarget->TextureRHI ||
            !Frame.Field || !Frame.Field->TextureRHI || !Frame.Galaxy || !Frame.Galaxy->TextureRHI ||
            !View || !View->bIsGameView || View->bIsSceneCapture || View->bIsReflectionCapture || !View->ViewUniformBuffer)
        {
            return;
        }

        const double ProjectionY = View->ViewMatrices.GetViewToClip().M[1][1];
        const double ViewVerticalSin = 1.0 / FMath::Sqrt(1.0 + FMath::Square(ProjectionY));
        if (View->GetViewDirection().Z > ViewVerticalSin + 0.15)
            return;

        const double Now = FPlatformTime::Seconds();
        if (Now < NextWaterProjection)
            return;

        const int64 ClockStep = FMath::FloorToInt64(double(Frame.Clock) * 30.0);
        const FVector Origin = View->ViewMatrices.GetViewOrigin();
        const FAuroraFrame& Last = LastWaterFrame;
        const bool bNeedsRefresh = ClockStep != LastWaterClockStep || Frame.WaterSky != Last.WaterSky ||
            Frame.WaterAuroraGain != Last.WaterAuroraGain || Frame.Motion != Last.Motion || Frame.Geometry != Last.Geometry ||
            Frame.Light != Last.Light || Frame.ColorShift != Last.ColorShift || Frame.NightRotation != Last.NightRotation ||
            Frame.Twilight != Last.Twilight || Frame.Moonrise != Last.Moonrise || Frame.RadiiAndAnchorHeight != Last.RadiiAndAnchorHeight ||
            Frame.Field != Last.Field || Frame.Galaxy != Last.Galaxy || Frame.WaterTarget != Last.WaterTarget ||
            FVector::DistSquared(Origin, LastWaterOrigin) > FMath::Square(500.0);
        if (!bNeedsRefresh)
            return;

        FRDGTextureRef Target = RegisterExternalTexture(Graph, Frame.WaterTarget->TextureRHI, TEXT("Minecraft.Water.NightProjection"));
        auto* Parameters = Graph.AllocParameters<FProjectWaterNightSkyCS::FParameters>();
        Parameters->View = View->ViewUniformBuffer;
        Parameters->GalaxyTexture = RegisterExternalTexture(Graph, Frame.Galaxy->TextureRHI, TEXT("Minecraft.Water.NightGalaxy"));
        Parameters->AuroraFieldTexture = RegisterExternalTexture(Graph, Frame.Field->TextureRHI, TEXT("Minecraft.Water.AuroraNoise"));
        Parameters->GalaxySampler = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Clamp>::GetRHI();
        Parameters->AuroraFieldSampler = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap>::GetRHI();
        Parameters->NightProjection = Graph.CreateUAV(FRDGTextureUAVDesc(Target, 0));
        Parameters->ProjectionSize = WaterProjectionSize;
        Parameters->AuroraGeometry = Frame.Geometry;
        Parameters->AuroraMotion = Frame.Motion;
        Parameters->AuroraLight = Frame.Light;
        Parameters->AuroraLight.X *= Frame.WaterAuroraGain;
        Parameters->AuroraColorShift = Frame.ColorShift;
        Parameters->AuroraTwilight = Frame.Twilight;
        Parameters->AuroraMoonrise = Frame.Moonrise;
        Parameters->AuroraClock = Frame.Clock;
        Parameters->AtmosphereRadii = FVector2f(Frame.RadiiAndAnchorHeight.X, Frame.RadiiAndAnchorHeight.Y);
        Parameters->NightRotation = Frame.NightRotation;
        Parameters->WaterSky = Frame.WaterSky;
        const ERHIFeatureLevel::Type FeatureLevel = View->GetFeatureLevel();
        TShaderMapRef<FProjectWaterNightSkyCS> Shader(GetGlobalShaderMap(FeatureLevel));
        RDG_EVENT_SCOPE(Graph, "Minecraft.Water.NightProjection");
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("ProjectWaterNightSky"),
            ERDGPassFlags::Compute | ERDGPassFlags::NeverCull, Shader, Parameters,
            FComputeShaderUtils::GetGroupCount(FIntPoint(WaterProjectionSize, WaterProjectionSize), 8));
        FGenerateMips::Execute(Graph, FeatureLevel, Target, TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp>::GetRHI());
        Graph.SetTextureAccessFinal(Target, ERHIAccess::SRVMask);

        NextWaterProjection = Now + 1.0 / 30.0;
        LastWaterOrigin = Origin;
        LastWaterClockStep = ClockStep;
        LastWaterFrame = Frame;
    }

    double NextWaterProjection = 0.0;
    int64 LastWaterClockStep = -1;
    FVector LastWaterOrigin = FVector::ZeroVector;
    FAuroraFrame LastWaterFrame;

    void PublishCloudLight(const FAuroraFrame& Frame)
    {
        if (!bCloudReadPending || !CloudReadback->IsReady())
            return;

        bCloudReadPending = false;
        int32 RowPitch = 0;
        const auto* Colors = static_cast<const FFloat16Color*>(CloudReadback->Lock(RowPitch));
        if (!Colors)
            return;

        FBridgeAuroraCloudLight Result;
        if (Frame.bNight && PendingCloudEpoch == Frame.CloudEpoch && RowPitch >= CoefficientCount)
        {
            // The sealed texture is orthonormal radiance SH in 0, Y, Z, X order.
            // Convolve with the cosine lobe and divide by pi for a diffuse source radiance.
            constexpr int32 Indices[] = {0, 3, 1, 2};
            constexpr float L0 = 0.2820947918f;
            constexpr float L1 = 0.4886025119f * (2.0f / 3.0f);
            for (int32 Index = 0; Index < UE_ARRAY_COUNT(Indices); ++Index)
            {
                const FLinearColor Color = Colors[Indices[Index]].GetFloats();
                Result.Bands[Index] = FVector3f(Color.R, Color.G, Color.B) * (Index == 0 ? L0 : L1);
            }
            Result.bValid = true;
        }
        CloudReadback->Unlock();

        if (Result.bValid)
        {
            FScopeLock Lock(&CloudLightMutex);
            PublishedCloudLight = Result;
            PublishedCloudEpoch = PendingCloudEpoch;
        }
    }

    mutable FCriticalSection CloudLightMutex;
    FBridgeAuroraCloudLight PublishedCloudLight;
    TUniquePtr<FRHIGPUTextureReadback> CloudReadback;
    uint32 PendingCloudEpoch = 0;
    uint32 PublishedCloudEpoch = 0;
    bool bCloudReadPending = false;

#if !UE_BUILD_SHIPPING
    void PublishProbe()
    {
        if (PendingProbe == INDEX_NONE || !Readback || !Readback->IsReady())
            return;

        int32 RowPitch;
        const auto* Colors = static_cast<const FFloat16Color*>(Readback->Lock(RowPitch));
        if (!Colors || RowPitch < CoefficientCount)
        {
            if (Colors)
                Readback->Unlock();
            PendingProbe = INDEX_NONE;
            return;
        }
        FString Values;
        for (int32 k = 0; k < CoefficientCount; ++k)
        {
            const FLinearColor Color = Colors[k].GetFloats();
            Values += FString::Printf(TEXT("%s[%.9g,%.9g,%.9g]"), k ? TEXT(",") : TEXT(""), Color.R, Color.G, Color.B);
        }
        Readback->Unlock();
        const FString Result = FString::Printf(
            TEXT("{\"request\":%d,\"clock\":%.9g,\"direction\":[%.9g,%.9g,%.9g],\"coefficients\":[%s]}"),
            PendingProbe, ProbeClock, ProbeDirection.X, ProbeDirection.Y, ProbeDirection.Z, *Values);
        const FString Path = FPaths::Combine(ProbeDir, FString::Printf(TEXT("sh-%04d.json"), PendingProbe));
        if (!FFileHelper::SaveStringToFile(Result, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
            UE_LOG(LogMinecraftAurora, Warning, TEXT("Could not export SH probe %d."), PendingProbe);
        PendingProbe = INDEX_NONE;
    }

    FString ProbeDir;
    double NextProbeRead = 0.0;
    int32 GameProbe = INDEX_NONE;
    float GameProbeClock = -1.0f;
    int32 PendingProbe = INDEX_NONE;
    int32 DispatchedProbe = INDEX_NONE;
    float ProbeClock = 0.0f;
    FVector ProbeDirection = FVector::ZeroVector;
    TUniquePtr<FRHIGPUTextureReadback> Readback;
#endif
    int32 RenderProbe = INDEX_NONE;
    float RenderProbeClock = -1.0f;
    FAuroraFrame GameFrame;
    FAuroraFrame RenderFrame;
    FVector4f LastLight{};
    FVector4f LastMotion{};
    FVector4f LastNightSky{};
    FVector3f LastRadiiAndAnchorHeight{};
    FVector2f LastRotation{};
    double NextProjection = 0.0;
    bool bHasField = false;
};

FBridgeAurora::FBridgeAurora(UWorld* World)
    : LightField(NewObject<UTextureRenderTarget2D>(World)), WaterNightProjection(NewObject<UTextureRenderTarget2D>(World))
    , GalaxyMap(LoadObject<UTexture2D>(nullptr, TEXT("/Game/Bridge/NightSky/T_McNightGalaxy.T_McNightGalaxy")))
    , AuroraField(LoadObject<UTexture2D>(nullptr, TEXT("/Game/Bridge/NightSky/T_McAuroraField.T_McAuroraField")))
    , View(FSceneViewExtensions::NewExtension<FBridgeAuroraView>(World))
{
    LightField->ClearColor = FLinearColor::Transparent;
    LightField->bSupportsUAV = true;
    LightField->Filter = TF_Nearest;
    LightField->AddressX = LightField->AddressY = TA_Clamp;
    LightField->InitCustomFormat(CoefficientCount, 1, PF_FloatRGBA, true);

    WaterNightProjection->ClearColor = FLinearColor::Transparent;
    WaterNightProjection->bSupportsUAV = true;
    WaterNightProjection->bAutoGenerateMips = true;
    WaterNightProjection->Filter = TF_Trilinear;
    WaterNightProjection->AddressX = TA_Clamp;
    WaterNightProjection->AddressY = TA_Clamp;
    WaterNightProjection->InitCustomFormat(WaterProjectionSize, WaterProjectionSize, PF_FloatRGBA, true);
}

FBridgeAurora::~FBridgeAurora() = default;

void FBridgeAurora::Update(UMaterialInstanceDynamic& Sky, float Clock, float NightWeight, const FVector3f& SunDirection,
                           const FVector3f& MoonDirection, float MoonPhase, float Overcast,
                           int32 Tier, float PlanetRadiusKm, float AtmosphereHeightKm, UMaterialInstanceDynamic* Water)
{
    const bool bEnabled = CVarAuroraEnabled.GetValueOnGameThread() != 0;
    const float Intensity = bEnabled ? FMath::Clamp(CVarAuroraIntensity.GetValueOnGameThread(), 0.0f, 20.0f) : 0.0f;
    const bool bEnabledForTier = Tier > 0 || CVarAuroraPerformance.GetValueOnGameThread() != 0;
#if !UE_BUILD_SHIPPING
    const float Override = CVarAuroraClock.GetValueOnGameThread();
    if (FMath::IsFinite(Override) && Override >= 0.0f)
        Clock = Override;
#endif

    FAuroraFrame Frame;
    Frame.Clock = Clock;
    Frame.QualityTier = float(Tier);
    Frame.Motion.W = FMath::Clamp(CVarAuroraOffset.GetValueOnGameThread(), -800.0f, 800.0f);
    const bool bShellAboveAtmosphere = AtmosphereHeightKm < Frame.Geometry.X;
    Frame.Light.X = (bEnabledForTier && bShellAboveAtmosphere ? Intensity : 0.0f) *
                    NightWeight * (1.0f - 0.6f * Overcast);
    Frame.Light.Y = float(CVarAuroraPalette.GetValueOnGameThread() != 0);
    Frame.Light.Z = FMath::Clamp(CVarAuroraFilaments.GetValueOnGameThread(), 0.0f, 1.0f);
    Frame.bNight = NightWeight > 0.001f && AtmosphereHeightKm > 2.01f;
    if (Frame.Light.X > 0.001f)
    {
        Frame.ColorShift = FVector2f(FMath::Clamp(CVarAuroraColorShiftStrength.GetValueOnGameThread(), 0.0f, 1.0f),
                                    FMath::Clamp(CVarAuroraColorShiftSpeed.GetValueOnGameThread(), 0.0f, 0.1f));
        const float Twilight = FMath::SmoothStep(-0.20791169f, -0.11320321f, SunDirection.Z) *
            (1.0f - FMath::SmoothStep(-0.06975647f, -0.03489950f, SunDirection.Z));
        Frame.Twilight = DirectionalTint(SunDirection, Twilight);
        const float PhaseLight = MoonPhase == 4.0f ? 0.0f :
            FMath::Clamp(0.5f + 0.5f * FMath::Cos(MoonPhase * (UE_TWO_PI / 8.0f)), 0.0f, 1.0f);
        const float LowMoon = FMath::SmoothStep(-0.03489950f, 0.05233596f, MoonDirection.Z) *
                              (1.0f - FMath::SmoothStep(0.12186934f, 0.30901699f, MoonDirection.Z));
        Frame.Moonrise = DirectionalTint(MoonDirection, PhaseLight * LowMoon);
    }

    Sky.SetVectorParameterValue(TEXT("NightAuroraGeometry"), AsColor(Frame.Geometry));
    Sky.SetVectorParameterValue(TEXT("NightAuroraMotion"), AsColor(Frame.Motion));
    Sky.SetScalarParameterValue(TEXT("NightAuroraIntensity"), Frame.Light.X);
    Sky.SetScalarParameterValue(TEXT("NightAuroraPalette"), Frame.Light.Y);
    Sky.SetScalarParameterValue(TEXT("NightAuroraFilamentStrength"), Frame.Light.Z);
    Sky.SetScalarParameterValue(TEXT("NightAuroraHorizonSin"), Frame.Light.W);
    Sky.SetScalarParameterValue(TEXT("NightAuroraColorShiftStrength"), Frame.ColorShift.X);
    Sky.SetScalarParameterValue(TEXT("NightAuroraColorShiftSpeed"), Frame.ColorShift.Y);
    Sky.SetVectorParameterValue(TEXT("NightAuroraTwilight"), FLinearColor(Frame.Twilight.X, Frame.Twilight.Y, Frame.Twilight.Z));
    Sky.SetVectorParameterValue(TEXT("NightAuroraMoonrise"), FLinearColor(Frame.Moonrise.X, Frame.Moonrise.Y, Frame.Moonrise.Z));
    Sky.SetScalarParameterValue(TEXT("NightAuroraClock"), Clock);
    Sky.SetScalarParameterValue(TEXT("NightAuroraSkyLightCapture"), float(CVarAuroraInSkyLightCapture.GetValueOnGameThread() != 0));
    Sky.SetScalarParameterValue(TEXT("NightAuroraSkyLightScale"), FMath::Clamp(CVarSkyLightCaptureScale.GetValueOnGameThread(), 0.0f, 1.0f));

    if (Water)
    {
        const float ReflectionScale = FMath::Clamp(CVarWaterNightSkyScale.GetValueOnGameThread(), 0.0f, 4.0f);
        Frame.WaterTarget = WaterNightProjection->GetResource();
        Frame.WaterAuroraGain = ReflectionScale;
        Frame.WaterSky = FVector3f(Sky.K2_GetScalarParameterValue(TEXT("NightMilkyWayIntensity")) * ReflectionScale,
            Sky.K2_GetScalarParameterValue(TEXT("NightDustContrast")),
            (1.0f - FMath::SmoothStep(-0.14f, 0.08f, SunDirection.Z)) * (1.0f - 0.72f * Overcast));
        Water->SetTextureParameterValue(TEXT("WaterNightProjection"), WaterNightProjection.Get());
    }

    Frame.RadiiAndAnchorHeight = FVector3f(PlanetRadiusKm, PlanetRadiusKm + AtmosphereHeightKm, 2.0f);
    Frame.Galaxy = GalaxyMap ? GalaxyMap->GetResource() : nullptr;
    Frame.Field = AuroraField ? AuroraField->GetResource() : nullptr;
    Frame.Target = LightField->GetResource();
    if (Frame.bNight)
    {
        const FLinearColor Rotation = Sky.K2_GetVectorParameterValue(TEXT("NightSkyRotation"));
        Frame.NightRotation = FVector2f(Rotation.R, Rotation.G);
        Frame.NightSky = FVector4f(Sky.K2_GetScalarParameterValue(TEXT("NightMilkyWayIntensity")),
            Sky.K2_GetScalarParameterValue(TEXT("NightAirglowIntensity")), Overcast,
            1.0f - FMath::SmoothStep(-0.14f, 0.08f, SunDirection.Z));
    }
    View->SetFrame(Frame);
}

void FBridgeAurora::Reset()
{
    View->Reset();
    CloudLight = {};
}

const FBridgeAuroraCloudLight& FBridgeAurora::UpdateCloudLight(float DeltaSeconds)
{
    const FBridgeAuroraCloudLight Target = View->GetCloudLight();
    if (!Target.bValid || !CloudLight.bValid)
    {
        CloudLight = Target;
        return CloudLight;
    }

    const float Alpha = FMath::Clamp(DeltaSeconds * 12.0f, 0.0f, 1.0f);
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(CloudLight.Bands); ++Index)
        CloudLight.Bands[Index] = FMath::Lerp(CloudLight.Bands[Index], Target.Bands[Index], Alpha);
    return CloudLight;
}
