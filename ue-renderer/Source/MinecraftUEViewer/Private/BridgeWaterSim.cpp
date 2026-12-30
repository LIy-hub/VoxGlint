#include "BridgeWaterSim.h"
#include "BridgeFluidLeaseMonitor.h"
#include "BridgeFluidMaterial.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/App.h"
#include "PixelFormat.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "SceneViewExtension.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

DECLARE_GPU_STAT_NAMED(McWaterFFT, TEXT("Minecraft Water FFT"));
DECLARE_GPU_STAT_NAMED(McWaterCaustics, TEXT("Minecraft Water Caustics"));
DECLARE_GPU_STAT_NAMED(McWaterRipples, TEXT("Minecraft Shallow Water Ripples"));

namespace
{
    constexpr int32 WaveSize = 128;
    constexpr int32 Cascades = 3;
    constexpr int32 CausticSize = 256;
    constexpr int32 TileSize = 8;
    constexpr ETextureCreateFlags OutputFlags = TexCreate_UAV | TexCreate_ShaderResource;
    static_assert(FMath::IsPowerOfTwo(WaveSize) && FMath::IsPowerOfTwo(CausticSize));

    TAutoConsoleVariable<int32> CVarWaterFFT(TEXT("mc.WaterFFT"), 1,
        TEXT("Run the shared near/far water spectrum and its caustics. Does not disable local P3 ripples."));

    TAutoConsoleVariable<int32> CVarWaterSmoothing(TEXT("mc.Water.Smoothing"), 0,
        TEXT("Attenuate fine waves and soften water refraction. 0: original detail, 1: smooth."));

    TAutoConsoleVariable<float> CVarWaterLabPbrNormalWeight(TEXT("mcue.Water.LabPbrNormalWeight"), 0.0f,
        TEXT("Blend weight [0,1] for high-resolution LabPBR water normals."));

    class FWaterTextureResource final : public FTextureResource
    {
    public:
        FWaterTextureResource(const UBridgeWaterTexture& Owner, int32 InSize, int32 InHeight, int32 Slices, EPixelFormat Format, int32 Mips)
            : Size(InSize)
            , Height(InHeight)
            , Desc((Slices ? FRHITextureCreateDesc::Create2DArray(TEXT("MinecraftWater.MaterialTexture"), Size, Height, Slices, Format)
                           : FRHITextureCreateDesc::Create2D(TEXT("MinecraftWater.RippleSurface"), Size, Height, Format))
                .SetNumMips(Mips)
                .SetFlags(OutputFlags)
                .SetInitialState(ERHIAccess::SRVMask))
        {
            SetOwnerName(Owner.GetFName());
        }

        void InitRHI(FRHICommandListBase& RHICmdList) override
        {
            TextureRHI = RHICmdList.CreateTexture(Desc);
            SamplerStateRHI = Desc.IsTextureArray()
                ? TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap, AM_Clamp>::GetRHI()
                : TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
            DeferredPassSamplerStateRHI = SamplerStateRHI;
            RHICmdList.UpdateTextureReference(TextureReferenceRHI, TextureRHI);
        }

        void ReleaseRHI() override
        {
            RHIClearTextureReference(TextureReferenceRHI);
            FTextureResource::ReleaseRHI();
        }

        uint32 GetSizeX() const override { return Size; }
        uint32 GetSizeY() const override { return Height; }

    private:
        int32 Size, Height;
        FRHITextureCreateDesc Desc;
    };

    class FWaterShader : public FGlobalShader
    {
    public:
        FWaterShader() = default;
        FWaterShader(const ShaderMetaType::CompiledShaderInitializerType& Initializer) : FGlobalShader(Initializer) {}

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }

        static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters,
            FShaderCompilerEnvironment& Environment)
        {
            FGlobalShader::ModifyCompilationEnvironment(Parameters, Environment);
            Environment.SetDefine(TEXT("WATER_FFT_SIZE"), WaveSize);
            Environment.SetDefine(TEXT("WATER_CAUSTIC_SIZE"), CausticSize);
            Environment.SetDefine(TEXT("WATER_TILE_SIZE"), TileSize);
        }
    };

    class FWaterSpectrumCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FWaterSpectrumCS);
        SHADER_USE_PARAMETER_STRUCT(FWaterSpectrumCS, FWaterShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(float, SimulationTime)
            SHADER_PARAMETER(float, WindStrength)
            SHADER_PARAMETER(FVector2f, WindDirection)
            SHADER_PARAMETER(uint32, WaterSmoothing)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, OutSpectrum)
        END_SHADER_PARAMETER_STRUCT()
    };

    class FWaterStockhamCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FWaterStockhamCS);
        SHADER_USE_PARAMETER_STRUCT(FWaterStockhamCS, FWaterShader);

        class FVertical : SHADER_PERMUTATION_BOOL("WATER_FFT_VERTICAL");
        using FPermutationDomain = TShaderPermutationDomain<FVertical>;

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2DArray<float4>, FFTInput)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, FFTOutput)
        END_SHADER_PARAMETER_STRUCT()
    };

    class FWaterResolveCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FWaterResolveCS);
        SHADER_USE_PARAMETER_STRUCT(FWaterResolveCS, FWaterShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(float, SimulationTime)
            SHADER_PARAMETER(float, WindStrength)
            SHADER_PARAMETER(float, FoamDecay)
            SHADER_PARAMETER(float, Rain)
            SHADER_PARAMETER(uint32, ResetHistory)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2DArray<float4>, FFTInput)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, FoamHistory)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, OutDisplacement)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, OutDerivatives)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, OutMoments)
        END_SHADER_PARAMETER_STRUCT()
    };

    class FWaterMipCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FWaterMipCS);
        SHADER_USE_PARAMETER_STRUCT(FWaterMipCS, FWaterShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FIntPoint, MipExtent)
            SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float4>, InDisplacement)
            SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float4>, InDerivatives)
            SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float4>, InMoments)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, OutDisplacement)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, OutDerivatives)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, OutMoments)
        END_SHADER_PARAMETER_STRUCT()
    };

    class FWaterCausticsCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FWaterCausticsCS);
        SHADER_USE_PARAMETER_STRUCT(FWaterCausticsCS, FWaterShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FVector3f, SunDirection)
            SHADER_PARAMETER(float, Rain)
            SHADER_PARAMETER_SAMPLER(SamplerState, WaveSampler)
            SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float4>, InDerivatives)
            SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float4>, InMoments)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, OutCaustics)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip1)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip2)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip3)
        END_SHADER_PARAMETER_STRUCT()
    };

    class FWaterCausticMipCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FWaterCausticMipCS);
        SHADER_USE_PARAMETER_STRUCT(FWaterCausticMipCS, FWaterShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float>, InCaustics)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip4)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip5)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip6)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip7)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, CausticMip8)
        END_SHADER_PARAMETER_STRUCT()
    };

    BEGIN_SHADER_PARAMETER_STRUCT(FRippleGridParameters, )
        SHADER_PARAMETER(FIntPoint, OriginInGridUnits)
        SHADER_PARAMETER(int32, TexelUnits)
        SHADER_PARAMETER(int32, RippleSize)
        SHADER_PARAMETER(int32, TopologyLayers)
        SHADER_PARAMETER(uint32, RippleGroup)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, RippleTopology)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, RippleWaterGrid)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, RippleWaterField)
    END_SHADER_PARAMETER_STRUCT()

    class FRippleForcesCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FRippleForcesCS);
        SHADER_USE_PARAMETER_STRUCT(FRippleForcesCS, FWaterShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_INCLUDE(FRippleGridParameters, Grid)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, TileOffsets)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, TileImpulseIndices)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FRippleImpulse>, RippleImpulses)
            SHADER_PARAMETER(FVector4f, PlungePhase)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutForcing)
        END_SHADER_PARAMETER_STRUCT()
    };

    class FRippleStepCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FRippleStepCS);
        SHADER_USE_PARAMETER_STRUCT(FRippleStepCS, FWaterShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_INCLUDE(FRippleGridParameters, Grid)
            SHADER_PARAMETER(FIntPoint, GridShift)
            SHADER_PARAMETER(float, RipplePressureStep)
            SHADER_PARAMETER(float, RippleDriftStep)
            SHADER_PARAMETER(uint32, ResetRipple)
            SHADER_PARAMETER(FIntPoint, TopologyShift)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, PreviousTopology)
            SHADER_PARAMETER(uint32, CheckHistory)
            SHADER_PARAMETER(uint32, ApplyForcing)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float2>, PreviousRipple)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, RippleForcing)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float2>, OutRipple)
        END_SHADER_PARAMETER_STRUCT()
    };

    class FRippleResolveCS : public FWaterShader
    {
        DECLARE_GLOBAL_SHADER(FRippleResolveCS);
        SHADER_USE_PARAMETER_STRUCT(FRippleResolveCS, FWaterShader);
        class FAge : SHADER_PERMUTATION_BOOL("MC_FOAM_AGE");
        using FPermutationDomain = TShaderPermutationDomain<FAge>;

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_INCLUDE(FRippleGridParameters, Grid)
            SHADER_PARAMETER(FIntPoint, GridShift)
            SHADER_PARAMETER(uint32, ResetRipple)
            SHADER_PARAMETER(FIntPoint, TopologyShift)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, PreviousTopology)
            SHADER_PARAMETER(float, RippleFrameSeconds)
            SHADER_PARAMETER(uint32, TransportMode)
            SHADER_PARAMETER(uint32, TransportGroup)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, TransportFlow)
            SHADER_PARAMETER(uint32, ClearAge)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, PreviousAge)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float>, OutAge)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float2>, CurrentRipple)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, RippleForcing)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, PreviousSurface)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutSurface)
        END_SHADER_PARAMETER_STRUCT()
    };

    IMPLEMENT_GLOBAL_SHADER(FWaterSpectrumCS, "/MinecraftUEViewer/Private/McWaterFFT.usf", "SpectrumCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FWaterStockhamCS, "/MinecraftUEViewer/Private/McWaterFFT.usf", "StockhamCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FWaterResolveCS, "/MinecraftUEViewer/Private/McWaterFFT.usf", "ResolveWavesCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FWaterMipCS, "/MinecraftUEViewer/Private/McWaterFFT.usf", "WaveMipCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FWaterCausticsCS, "/MinecraftUEViewer/Private/McWaterCaustics.usf", "CausticsCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FWaterCausticMipCS, "/MinecraftUEViewer/Private/McWaterCaustics.usf", "CausticMipCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FRippleForcesCS, "/MinecraftUEViewer/Private/McShallowWaterRipple.usf", "RippleForcesCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FRippleStepCS, "/MinecraftUEViewer/Private/McShallowWaterRipple.usf", "RippleStepCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FRippleResolveCS, "/MinecraftUEViewer/Private/McShallowWaterRipple.usf", "RippleResolveCS", SF_Compute);
    static_assert(FBridgeRippleDomain::TileSize == TileSize && sizeof(FBridgeRippleImpulse) == 32);

    // A variable pressure timestep can amplify a free wave when GPU stalls
    // alternate with short frames, even if each update satisfies CFL. Apply
    // pressure on a fixed clock and split only the linear drift at frame edges.
    // No height interpolation or deferred input is needed for fast displays.
    struct FRippleStepClock
    {
        struct FInterval
        {
            float Pressure;
            float Drift;
        };
        using FIntervals = TArray<FInterval, TInlineAllocator<7>>;

        double DriftLeft = 0.0;

        FIntervals Advance(double Seconds, int32 TexelUnits, bool bReset)
        {
            // At 4 m/s the Courant number is at most 0.534 on all three grids.
            const double Period = 1.0 / (TexelUnits <= 2 ? 120.0 : 80.0);
            if (bReset) DriftLeft = 0.0;
            FIntervals Result;
            if (Seconds <= 0.0)
            {
                // The domain and the layer mapping can move while time is paused.
                Result.Add({0.0f, 0.0f});
                return Result;
            }
            // A 50 ms frame needs at most six pressure updates and one
            // fractional drift carried from the previous frame. Snap float
            // rounding at a boundary to avoid an extra pressure impulse.
            constexpr double Tolerance = 1.e-7;
            while (Seconds > 0.0)
            {
                const double Pressure = DriftLeft == 0.0 ? Period : 0.0;
                const double Available = DriftLeft + Pressure;
                const double Drift = Seconds <= Available + Tolerance ? Seconds : Available;
                Result.Add({float(Pressure), float(Drift)});
                Seconds -= Drift;
                DriftLeft = Available - Drift > Tolerance ? Available - Drift : 0.0;
            }
            return Result;
        }
    };

    struct FWaterFrame
    {
        float Time = 0.0f;
        float WindStrength = 0.0f;
        FVector2f WindDirection{1.0f, 0.0f};
        float Rain = 0.0f;
        float DeltaSeconds = 0.0f;
        FVector3f SunDirection{0.0f, 0.0f, 1.0f};
        bool bSmoothing = false;
        bool bSunlit = false;
        bool bActive = false;
    };

    FRDGTextureSRVRef ReadMip(FRDGBuilder& Graph, FRDGTextureRef Texture, int32 Mip)
    {
        return Graph.CreateSRV(FRDGTextureSRVDesc::CreateForMipLevel(Texture, Mip));
    }

    FRDGTextureUAVRef WriteMip(FRDGBuilder& Graph, FRDGTextureRef Texture, int32 Mip)
    {
        return Graph.CreateUAV(FRDGTextureUAVDesc(Texture, Mip));
    }

    FIntVector TileGroups(int32 Size, int32 Slices)
    {
        return FIntVector(FMath::DivideAndRoundUp(Size, TileSize), FMath::DivideAndRoundUp(Size, TileSize), Slices);
    }

    FRDGTextureRef StockhamTransform(FRDGBuilder& Graph, FGlobalShaderMap* Shaders, FRDGTextureRef Input,
        bool bVertical)
    {
        FRDGTextureRef Output = Graph.CreateTexture(Input->Desc,
            bVertical ? TEXT("MinecraftWater.Spatial") : TEXT("MinecraftWater.FFTRows"));
        auto* Parameters = Graph.AllocParameters<FWaterStockhamCS::FParameters>();
        Parameters->FFTInput = Input;
        Parameters->FFTOutput = WriteMip(Graph, Output, 0);
        FWaterStockhamCS::FPermutationDomain Permutation;
        Permutation.Set<FWaterStockhamCS::FVertical>(bVertical);
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterStockham %s", bVertical ? TEXT("Y") : TEXT("X")),
            TShaderMapRef<FWaterStockhamCS>(Shaders, Permutation), Parameters, FIntVector(WaveSize, Cascades, 1));
        return Output;
    }

    void BinRippleImpulses(const FBridgeRippleFrame& Frame, TArray<uint32>& Offsets, TArray<uint32>& Indices)
    {
        const int32 Tiles = Frame.Domain.Size / TileSize;
        const float InvTileMeters = 1.0f / (Frame.Domain.GetTexelMeters() * TileSize);
        Offsets.SetNumZeroed(Tiles * Tiles + 1);
        TArray<FIntRect, TInlineAllocator<128>> Bounds;
        Bounds.Reserve(Frame.Impulses.Num());
        for (const FBridgeRippleImpulse& Impulse : Frame.Impulses)
        {
            const FVector2f Pad(Impulse.Shape.X);
            const FVector2f Lo = (Impulse.Position - Pad) * InvTileMeters;
            const FVector2f Hi = (Impulse.Position + Pad) * InvTileMeters;
            const auto Limit = [Tiles](float X) { return FMath::Clamp(FMath::FloorToInt32(X), 0, Tiles - 1); };
            const FIntRect Rect(Limit(Lo.X), Limit(Lo.Y), Limit(Hi.X) + 1, Limit(Hi.Y) + 1);
            Bounds.Add(Rect);
            for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
                for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
                    ++Offsets[Y * Tiles + X + 1];
        }
        for (int32 I = 1; I < Offsets.Num(); ++I) Offsets[I] += Offsets[I - 1];
        Indices.SetNumUninitialized(Offsets.Last());
        TArray<uint32> Cursors = Offsets;
        for (int32 I = 0; I < Bounds.Num(); ++I)
        {
            const FIntRect& Rect = Bounds[I];
            for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
                for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
                    Indices[Cursors[Y * Tiles + X]++] = uint32(I);
        }
    }
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeRippleClockTest, "MinecraftUEViewer.Water.RippleClock",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeRippleClockTest::RunTest(const FString&)
{
    for (int32 Units : {2, 3, 4})
    {
        const double Period = 1.0 / (Units == 2 ? 120.0 : 80.0);
        FRippleStepClock Clock;
        Clock.Advance(0.003, Units, true);
        const double BeforePause = Clock.DriftLeft;
        const auto Paused = Clock.Advance(0.0, Units, false);
        TestTrue(TEXT("Paused remap does not advance or kick"), Paused.Num() == 1 &&
            Paused[0].Pressure == 0.f && Paused[0].Drift == 0.f && Clock.DriftLeft == BeforePause);
        const auto Restart = Clock.Advance(0.002, Units, true);
        TestTrue(TEXT("A cut starts a fresh pressure interval"), Restart.Num() == 1 && Restart[0].Pressure > 0.f);
        TestTrue(TEXT("A short frame continues the existing drift"), Clock.Advance(0.002, Units, false)[0].Pressure == 0.f);

        // Compare the same 15.2 seconds at even pacing and at the alternating
        // frame times that excited standing waves in the 1024 grid.
        for (double Mode : {0.125, 1.927, 5.813, 8.0})
        {
            const double Omega = 4.0 * 32.0 / Units * FMath::Sqrt(Mode);
            FVector2d End[2];
            for (int32 Run = 0; Run < 2; ++Run)
            {
                double H = 1.0, V = 0.0;
                bool bSchedule = true;
                const int32 Frames = Run ? 400 : 304;
                int32 Kicks = 0;
                for (int32 I = 0; I < Frames; ++I)
                {
                    const float Dt = (Run && (I & 1)) ? 0.026f : 0.05f;
                    const auto Intervals = Clock.Advance(Dt, Units, I == 0);
                    bSchedule &= Intervals.Num() >= 1 && Intervals.Num() <= 7;
                    double Drift = 0.0;
                    for (const auto& Interval : Intervals)
                    {
                        const double P = Interval.Pressure;
                        if (P > 0.0)
                        {
                            ++Kicks;
                            bSchedule &= FMath::Abs(P - Period) < 1.e-8;
                        }
                        Drift += Interval.Drift;
                        V = (V - Omega * H * P) * FMath::Exp(-0.5 * P);
                        H = H * FMath::Exp(-0.07 * P) + Omega * V * Interval.Drift;
                    }
                    bSchedule &= FMath::Abs(Drift - Dt) < 1.e-7;
                }
                TestTrue(TEXT("Bounded dispatches conserve elapsed time"), bSchedule &&
                    Kicks == FMath::RoundToInt(15.2 / Period));
                End[Run] = FVector2d(H, V);
                TestTrue(TEXT("Unforced mode decays"), End[Run].Size() < 0.04);
            }
            TestTrue(TEXT("Free wave is independent of frame boundaries"), End[0].Equals(End[1], 1.e-5));
        }
    }
    return true;
}
#endif

class FBridgeWaterViewExtension final : public FWorldSceneViewExtension
{
public:
    FBridgeWaterViewExtension(const FAutoRegister& AutoRegister, UWorld* World)
        : FWorldSceneViewExtension(AutoRegister, World) {}

    void PreRenderViewFamily_RenderThread(FRDGBuilder& Graph, FSceneViewFamily& Family) override
    {
        if ((!Frame.bActive && !RippleFrame.bActive) || Family.Views.IsEmpty() || LastFrame == Family.FrameNumber ||
            Family.GetFeatureLevel() < ERHIFeatureLevel::SM5)
        {
            return;
        }
        LastFrame = Family.FrameNumber;
        FGlobalShaderMap* Shaders = GetGlobalShaderMap(Family.GetShaderPlatform());
        if (Frame.bActive && Displacement) RenderFFT(Graph, Shaders);
        if (RippleFrame.bActive && Surface) RenderRipples(Graph, Shaders);
    }

    void RenderFFT(FRDGBuilder& Graph, FGlobalShaderMap* Shaders)
    {
        FRDGTextureRef Disp = Graph.RegisterExternalTexture(Displacement);
        FRDGTextureRef Deriv = Graph.RegisterExternalTexture(Derivatives);
        FRDGTextureRef Moment = Graph.RegisterExternalTexture(SlopeMoments);
        {
            RDG_EVENT_SCOPE_STAT(Graph, McWaterFFT, "MinecraftWaterFFT");
            const FRDGTextureDesc WorkDesc = FRDGTextureDesc::Create2DArray(FIntPoint(WaveSize), PF_A32B32G32R32F,
                FClearValueBinding::None, OutputFlags, Cascades);
            FRDGTextureRef Spectrum = Graph.CreateTexture(WorkDesc, TEXT("MinecraftWater.Spectrum"));
            auto* Build = Graph.AllocParameters<FWaterSpectrumCS::FParameters>();
            Build->SimulationTime = Frame.Time;
            Build->WaterSmoothing = Frame.bSmoothing;
            Build->WindStrength = Frame.WindStrength;
            Build->WindDirection = Frame.WindDirection;
            Build->OutSpectrum = WriteMip(Graph, Spectrum, 0);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterSpectrum"), TShaderMapRef<FWaterSpectrumCS>(Shaders),
                Build, TileGroups(WaveSize, Cascades));
            FRDGTextureRef Rows = StockhamTransform(Graph, Shaders, Spectrum, false);
            FRDGTextureRef Spatial = StockhamTransform(Graph, Shaders, Rows, true);

            auto* Resolve = Graph.AllocParameters<FWaterResolveCS::FParameters>();
            Resolve->SimulationTime = Frame.Time;
            Resolve->WindStrength = Frame.WindStrength;
            Resolve->Rain = Frame.Rain;
            Resolve->FoamDecay = FMath::Exp(-1.1f * Frame.DeltaSeconds);
            Resolve->ResetHistory = !bHasHistory;
            Resolve->FFTInput = Spatial;
            Resolve->FoamHistory = WriteMip(Graph, Graph.RegisterExternalTexture(FoamHistory), 0);
            Resolve->OutDisplacement = WriteMip(Graph, Disp, 0);
            Resolve->OutDerivatives = WriteMip(Graph, Deriv, 0);
            Resolve->OutMoments = WriteMip(Graph, Moment, 0);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterDisplacementDerivativesFoam"),
                TShaderMapRef<FWaterResolveCS>(Shaders), Resolve, TileGroups(WaveSize, Cascades));

            for (int32 Mip = 1; Mip < Disp->Desc.NumMips; ++Mip)
            {
                const int32 Size = WaveSize >> Mip;
                auto* Downsample = Graph.AllocParameters<FWaterMipCS::FParameters>();
                Downsample->MipExtent = FIntPoint(Size);
                Downsample->InDisplacement = ReadMip(Graph, Disp, Mip - 1);
                Downsample->InDerivatives = ReadMip(Graph, Deriv, Mip - 1);
                Downsample->InMoments = ReadMip(Graph, Moment, Mip - 1);
                Downsample->OutDisplacement = WriteMip(Graph, Disp, Mip);
                Downsample->OutDerivatives = WriteMip(Graph, Deriv, Mip);
                Downsample->OutMoments = WriteMip(Graph, Moment, Mip);
                FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterWaveMip %d", Mip),
                    TShaderMapRef<FWaterMipCS>(Shaders), Downsample, TileGroups(Size, Cascades));
            }
            bHasHistory = true;
        }

        if (Frame.bSunlit && Caustics)
        {
            FRDGTextureRef Focus = Graph.RegisterExternalTexture(Caustics);
            RDG_EVENT_SCOPE_STAT(Graph, McWaterCaustics, "MinecraftWaterCaustics");
            auto* Parameters = Graph.AllocParameters<FWaterCausticsCS::FParameters>();
            Parameters->SunDirection = Frame.SunDirection;
            Parameters->Rain = Frame.Rain;
            Parameters->WaveSampler = TStaticSamplerState<SF_Bilinear, AM_Wrap, AM_Wrap, AM_Clamp>::GetRHI();
            Parameters->InDerivatives = ReadMip(Graph, Deriv, 0);
            Parameters->InMoments = ReadMip(Graph, Moment, 0);
            Parameters->OutCaustics = WriteMip(Graph, Focus, 0);
            Parameters->CausticMip1 = WriteMip(Graph, Focus, 1);
            Parameters->CausticMip2 = WriteMip(Graph, Focus, 2);
            Parameters->CausticMip3 = WriteMip(Graph, Focus, 3);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterCausticFocus 256x256"),
                TShaderMapRef<FWaterCausticsCS>(Shaders), Parameters, TileGroups(CausticSize, 1));
            auto* Downsample = Graph.AllocParameters<FWaterCausticMipCS::FParameters>();
            Downsample->InCaustics = ReadMip(Graph, Focus, 3);
            Downsample->CausticMip4 = WriteMip(Graph, Focus, 4);
            Downsample->CausticMip5 = WriteMip(Graph, Focus, 5);
            Downsample->CausticMip6 = WriteMip(Graph, Focus, 6);
            Downsample->CausticMip7 = WriteMip(Graph, Focus, 7);
            Downsample->CausticMip8 = WriteMip(Graph, Focus, 8);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterCausticMipTail"),
                TShaderMapRef<FWaterCausticMipCS>(Shaders), Downsample, FIntVector(1, 1, 1));
            Graph.UseExternalAccessMode(Focus, ERHIAccess::SRVMask);
        }

        // Material texture references are bound through the mesh pass, outside RDG parameter tracking.
        FRDGViewableResource* MaterialTextures[] = {Disp, Deriv, Moment};
        Graph.UseExternalAccessMode(MaterialTextures, ERHIAccess::SRVMask);
    }

    void RenderRipples(FRDGBuilder& Graph, FGlobalShaderMap* Shaders)
    {
        RDG_EVENT_SCOPE_STAT(Graph, McWaterRipples, "MinecraftShallowWaterRipples");
        const FBridgeRippleDomain& Domain = RippleFrame.Domain;
        const FIntPoint Shift = Domain.Origin - PreviousRippleOrigin;
        const bool bReset = !bHasRippleHistory || RippleFrame.bResetHistory ||
            (Topology.IsValid() != PreviousTopology.IsValid()) || FMath::Abs(Shift.X) >= Domain.Size || FMath::Abs(Shift.Y) >= Domain.Size;
        const FIntVector Groups = TileGroups(Domain.Size, RippleFrame.Layers);
        FRippleGridParameters Grid;
        Grid.OriginInGridUnits = Domain.Origin * Domain.TexelUnits - RippleFrame.GridOrigin * FBridgeRippleDomain::UnitsPerBlock;
        Grid.TexelUnits = Domain.TexelUnits;
        Grid.RippleSize = Domain.Size;
        Grid.RippleWaterGrid = Graph.RegisterExternalTexture(ColumnGrid);
        Grid.RippleWaterField = Graph.RegisterExternalTexture(FieldGrid);
        Grid.TopologyLayers = Topology ? RippleFrame.Layers : 0;
        Grid.RippleGroup=RippleFrame.TransportGroup;
        Grid.RippleTopology = Topology ? Graph.RegisterExternalTexture(Topology) : Grid.RippleWaterGrid;
        const FIntPoint TopologyShift = RippleFrame.GridOrigin - PreviousGridOrigin;
        FRDGTextureRef OldTopology = PreviousTopology ? Graph.RegisterExternalTexture(PreviousTopology) : Grid.RippleTopology;

        const FIntPoint Extent(Domain.Size, Domain.Size * RippleFrame.Layers);
        // XY: pressure and coverage. ZW: local displacement of surface foam
        // in blocks for this step. This texture is transient and never scrolled.
        const FRDGTextureDesc ForceDesc = FRDGTextureDesc::Create2D(Extent, PF_FloatRGBA,
            FClearValueBinding::None, OutputFlags);
        FRDGTextureRef Forcing = Graph.CreateTexture(ForceDesc, TEXT("MinecraftWater.RippleForcing"));
        if (RippleFrame.Impulses.IsEmpty())
        {
            AddClearUAVPass(Graph, WriteMip(Graph, Forcing, 0), FVector4f(0.0f));
        }
        else
        {
            TArray<uint32> Offsets, Indices;
            BinRippleImpulses(RippleFrame, Offsets, Indices);
            auto* Forces = Graph.AllocParameters<FRippleForcesCS::FParameters>();
            Forces->Grid = Grid;
            Forces->PlungePhase = RippleFrame.PlungePhase;
            Forces->TileOffsets = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("MinecraftWater.RippleOffsets"), MakeConstArrayView(Offsets)));
            Forces->TileImpulseIndices = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("MinecraftWater.RippleIndices"), MakeConstArrayView(Indices)));
            Forces->RippleImpulses = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("MinecraftWater.RippleImpulses"), MakeConstArrayView(RippleFrame.Impulses)));
            Forces->OutForcing = WriteMip(Graph, Forcing, 0);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterRippleForces %d", RippleFrame.Impulses.Num()),
                TShaderMapRef<FRippleForcesCS>(Shaders), Forces, Groups);
        }

        const bool bLeased = RippleFrame.LeasePlan.Runs();
        FRDGTextureRef States[2];
        if (bLeased)
        {
            // Only the final state survives the graph. The other bank stays
            // live until its last GPU user, including an optional reduction.
            const auto Desc = FRDGTextureDesc::Create2D(Extent, PF_G16R16F, FClearValueBinding::None, OutputFlags);
            States[0] = RippleA ? Graph.RegisterExternalTexture(RippleA)
                : Graph.CreateTexture(Desc, TEXT("MinecraftWater.RippleLeaseA"));
            States[1] = Graph.CreateTexture(Desc, TEXT("MinecraftWater.RippleLeaseB"));
            if (!RippleA)
            {
                if (!GrowingState || bReset) AddClearUAVPass(Graph, WriteMip(Graph, States[0], 0), FVector4f(0.0f));
            }
        }
        else
        {
            States[0] = Graph.RegisterExternalTexture(RippleA);
            States[1] = Graph.RegisterExternalTexture(RippleB);
        }
        FRDGTextureRef MaterialSurface = Graph.RegisterExternalTexture(Surface);
        if (bLeased && BridgeFluid::Lease::Audit() && (bReset || GrowingState))
        {
            // Logical history invalidation and explicit UAV clear passes are different operations.
            const uint64 Pixels = uint64(Extent.X) * Extent.Y;
            const bool bMigrate = GrowingState && !bReset;
            const uint64 Cleared = bMigrate ? Pixels * (12u + (GrowingAge && Age && GrowingAge->GetDesc().Extent == FIntPoint(Domain.Size,Domain.Size) ? 2u : 0u))
                : (!RippleA ? Pixels * 4u : 0u);
            UE_LOG(LogTemp, Display, TEXT("FluidLeaseClear epoch=%llu reset=%d grow=%d bytes=%llu"),
                RippleFrame.LeasePlan.Epoch, bReset, bMigrate, Cleared);
        }
        if (GrowingState && !bReset)
        {
            // A always owns the last even substep. RDG retains the old RHIs
            // until both copies complete. Never expose uninitialized layer 1.
            FRHICopyTextureInfo Copy;
            Copy.Size = FIntVector(Domain.Size, Domain.Size, 1);
            AddClearUAVPass(Graph, WriteMip(Graph, States[0], 0), FVector4f(0.0f));
            AddClearUAVPass(Graph, WriteMip(Graph, MaterialSurface, 0), FVector4f(0.0f));
            AddCopyTexturePass(Graph, Graph.RegisterExternalTexture(GrowingState), States[0], Copy);
            AddCopyTexturePass(Graph, Graph.RegisterExternalTexture(GrowingSurface), MaterialSurface, Copy);
            if (GrowingAge && Age && GrowingAge->GetDesc().Extent==FIntPoint(Domain.Size,Domain.Size))
            {
                FRDGTextureRef ExpandedAge=Graph.RegisterExternalTexture(Age);
                AddClearUAVPass(Graph,WriteMip(Graph,ExpandedAge,0),FVector4f(0.f));
                AddCopyTexturePass(Graph,Graph.RegisterExternalTexture(GrowingAge),ExpandedAge,Copy);
                bClearAge=false;
            }
        }
        GrowingAge.SafeRelease();
        GrowingState.SafeRelease();
        GrowingSurface.SafeRelease();
        const float Seconds = FMath::Clamp(RippleFrame.DeltaSeconds, 0.0f, 0.050f);
        const auto Intervals = RippleClock.Advance(Seconds, Domain.TexelUnits, bReset);
        const int32 Steps = Intervals.Num();
        for (int32 Step = 0; Step < Steps; ++Step)
        {
            auto* Params = Graph.AllocParameters<FRippleStepCS::FParameters>();
            Params->Grid = Grid;
            Params->GridShift = Step == 0 ? Shift : FIntPoint::ZeroValue;
            Params->ResetRipple = Step == 0 && bReset;
            Params->PreviousTopology = OldTopology;
            Params->TopologyShift = TopologyShift;
            Params->CheckHistory = Step == 0 && Topology.IsValid();
            Params->ApplyForcing = Step == 0 && !RippleFrame.Impulses.IsEmpty();
            Params->RipplePressureStep = Intervals[Step].Pressure;
            Params->RippleDriftStep = Intervals[Step].Drift;
            Params->PreviousRipple = States[Step & 1];
            Params->RippleForcing = Forcing;
            Params->OutRipple = WriteMip(Graph, States[1 - (Step & 1)], 0);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterRippleStep %d", Step),
                TShaderMapRef<FRippleStepCS>(Shaders), Params, Groups);
        }

        // Odd step counts finish in the other bank. Keep RippleA as the next
        // history source without copying the entire grid or padding the loop.
        FRDGTextureRef FinalState = States[Steps & 1];
        if (bLeased)
        {
            if (!RippleA || (Steps & 1)) Graph.QueueTextureExtraction(FinalState, &RippleA);
        }
        else if (Steps & 1)
        {
            Swap(RippleA, RippleB);
        }
        FRDGTextureRef Resolved = Graph.CreateTexture(MaterialSurface->Desc, TEXT("MinecraftWater.RippleResolve"));
        auto* Resolve = Graph.AllocParameters<FRippleResolveCS::FParameters>();
        Resolve->Grid = Grid;
        Resolve->GridShift = Shift;
        Resolve->ResetRipple = bReset;
        Resolve->PreviousTopology = OldTopology;
        Resolve->TopologyShift = TopologyShift;
        Resolve->RippleFrameSeconds = Seconds;
        Resolve->TransportGroup = RippleFrame.TransportGroup;
        Resolve->TransportMode = Flow && RippleFrame.Transport ? (RippleFrame.Transport | (RippleFrame.bTracer ? 8 : 0)) : 0;
        Resolve->TransportFlow = Flow ? Graph.RegisterExternalTexture(Flow) : Grid.RippleTopology;
        FRippleResolveCS::FPermutationDomain Variant;
        Variant.Set<FRippleResolveCS::FAge>(Age.IsValid());
        FRDGTextureRef AgeOut = nullptr;
        Resolve->ClearAge = bReset || bClearAge;
        if (Age)
        {
            Resolve->PreviousAge = Graph.RegisterExternalTexture(Age);
            AgeOut = Graph.CreateTexture(Resolve->PreviousAge->Desc, TEXT("MinecraftWater.AgeNext"));
            Resolve->OutAge = WriteMip(Graph, AgeOut, 0);
        }
        Resolve->CurrentRipple = FinalState;
        Resolve->RippleForcing = Forcing;
        Resolve->PreviousSurface = MaterialSurface;
        Resolve->OutSurface = WriteMip(Graph, Resolved, 0);
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterRippleResolve"),
            TShaderMapRef<FRippleResolveCS>(Shaders, Variant), Resolve, Groups);
        if (bLeased)
            LeaseMonitor.Observe(Graph, Shaders, RippleFrame.LeasePlan, Seconds, Steps, FinalState, Resolved);
        if (AgeOut)
        {
            AddCopyTexturePass(Graph, AgeOut, Resolve->PreviousAge);
            Graph.UseExternalAccessMode(Resolve->PreviousAge, ERHIAccess::SRVMask);
            bClearAge = false;
        }
        if (Flow) Graph.UseExternalAccessMode(Resolve->TransportFlow, ERHIAccess::SRVMask);
        AddCopyTexturePass(Graph, Resolved, MaterialSurface);
        Graph.UseExternalAccessMode(MaterialSurface, ERHIAccess::SRVMask);
        // GPU snapshot: the producer may edit the same topology resource in-place next frame.
        if (Topology)
        {
            if (!PreviousTopology)
            {
                OldTopology = Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(256, 512),
                    PF_A32B32G32R32F, FClearValueBinding::None, TexCreate_ShaderResource), TEXT("MinecraftWater.PreviousTopology"));
            }
            AddCopyTexturePass(Graph, Grid.RippleTopology, OldTopology);
            if (!PreviousTopology) Graph.QueueTextureExtraction(OldTopology, &PreviousTopology);
            Graph.UseExternalAccessMode(Grid.RippleTopology, ERHIAccess::SRVMask);
        }
        else PreviousTopology.SafeRelease();
        PreviousGridOrigin = RippleFrame.GridOrigin;
        RippleFrame.bResetHistory = false;
        PreviousRippleOrigin = Domain.Origin;
        bHasRippleHistory = true;
        RippleFrame.Impulses.Reset();
    }

    FWaterFrame Frame;
    FRippleStepClock RippleClock;
    FBridgeRippleFrame RippleFrame;
    TRefCountPtr<IPooledRenderTarget> Displacement, Derivatives, SlopeMoments, Caustics, FoamHistory;
    TRefCountPtr<IPooledRenderTarget> RippleA, RippleB, Surface;
    BridgeFluid::Lease::FMonitor LeaseMonitor;
    TRefCountPtr<IPooledRenderTarget> GrowingState, GrowingSurface, GrowingAge;
    TRefCountPtr<IPooledRenderTarget> ColumnGrid, FieldGrid, Topology, PreviousTopology;
    TRefCountPtr<IPooledRenderTarget> Flow, Age;
    bool bClearAge = true;
    FIntPoint PreviousGridOrigin = FIntPoint::ZeroValue;
    FIntPoint PreviousRippleOrigin = FIntPoint::ZeroValue;
    uint32 LastFrame = MAX_uint32;
    bool bHasHistory = false;
    bool bHasRippleHistory = false;
};

void UBridgeWaterTexture::Init(int32 InSize, int32 InSlices, EPixelFormat InFormat, int32 InMips, int32 InHeight)
{
    Size = InSize;
    Height = InHeight > 0 ? InHeight : InSize;
    Slices = InSlices;
    Mips = InMips ? InMips : FMath::FloorLog2(Size) + 1;
    Format = InFormat;
    SRGB = false;
    NeverStream = true;
    UpdateResource();
}

FTextureResource* UBridgeWaterTexture::CreateResource()
{
    return Size > 0 ? new FWaterTextureResource(*this, Size, Height, Slices, Format, Mips) : nullptr;
}

ETextureClass UBridgeWaterTexture::GetTextureClass() const { return Slices ? ETextureClass::Array : ETextureClass::TwoD; }
EMaterialValueType UBridgeWaterTexture::GetMaterialType() const { return Slices ? MCT_Texture2DArray : MCT_Texture2D; }

FBridgeRippleDomain FBridgeRippleDomain::Around(const FVector& EyeMC, int32 Tier)
{
    FBridgeRippleDomain Domain;
    if (Tier >= 4)
    {
        Domain.Size = 1024;
        Domain.TexelUnits = 2;
    }
    else if (Tier >= 2)
    {
        Domain.Size = 512;
        Domain.TexelUnits = 3;
    }
    else
    {
        Domain.Size = 256;
        Domain.TexelUnits = 4;
    }
    const double InvTexel = double(UnitsPerBlock) / Domain.TexelUnits;
    Domain.Origin = FIntPoint(FMath::FloorToInt32(EyeMC.X * InvTexel), FMath::FloorToInt32(EyeMC.Z * InvTexel))
        - FIntPoint(Domain.Size / 2);
    return Domain;
}

FBridgeWaterSim::FBridgeWaterSim(UWorld* World)
{
    if (GMaxRHIFeatureLevel < ERHIFeatureLevel::SM5 || !FApp::CanEverRender())
    {
        return;
    }
    Extension = FSceneViewExtensions::NewExtension<FBridgeWaterViewExtension>(World);
}

void FBridgeWaterSim::EnsureFFT(bool bNeedCaustics)
{
    const auto NewTexture = [](TStrongObjectPtr<UBridgeWaterTexture>& Texture, int32 Size, int32 Layers, EPixelFormat Format)
    {
        Texture.Reset(NewObject<UBridgeWaterTexture>(GetTransientPackage(), NAME_None, RF_Transient));
        Texture->Init(Size, Layers, Format);
        return Texture->GetResource();
    };
    if (!Displacement)
    {
        FTextureResource* Disp = NewTexture(Displacement, WaveSize, Cascades, PF_FloatRGBA);
        FTextureResource* Deriv = NewTexture(Derivatives, WaveSize, Cascades, PF_FloatRGBA);
        FTextureResource* Moment = NewTexture(SlopeMoments, WaveSize, Cascades, PF_FloatRGBA);
        ENQUEUE_RENDER_COMMAND(InitMinecraftWater)([Ext = Extension, Disp, Deriv, Moment](FRHICommandListImmediate& RHICmdList)
        {
            Ext->Displacement = CreateRenderTarget(Disp->GetTextureRHI(), TEXT("MinecraftWater.DisplacementFoam"));
            Ext->Derivatives = CreateRenderTarget(Deriv->GetTextureRHI(), TEXT("MinecraftWater.Derivatives"));
            Ext->SlopeMoments = CreateRenderTarget(Moment->GetTextureRHI(), TEXT("MinecraftWater.SlopeMoments"));
            const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2DArray(TEXT("MinecraftWater.FoamHistory"),
                WaveSize, WaveSize, Cascades, PF_R32_FLOAT).SetFlags(OutputFlags).SetInitialState(ERHIAccess::UAVCompute);
            Ext->FoamHistory = CreateRenderTarget(RHICmdList.CreateTexture(Desc), TEXT("MinecraftWater.FoamHistory"));
        });
    }
    if (bNeedCaustics && !Caustics)
    {
        FTextureResource* Focus = NewTexture(Caustics, CausticSize, 1, PF_R16F);
        ENQUEUE_RENDER_COMMAND(InitMinecraftCaustics)([Ext = Extension, Focus](FRHICommandListImmediate&)
        {
            Ext->Caustics = CreateRenderTarget(Focus->GetTextureRHI(), TEXT("MinecraftWater.Caustics"));
        });
    }
}

void FBridgeWaterSim::Bind(UMaterialInstanceDynamic& Material) const
{
    if (Displacement)
    {
        Material.SetTextureParameterValue(TEXT("DisplacementFoamTex"), Displacement.Get());
        Material.SetTextureParameterValue(TEXT("DerivativesTex"), Derivatives.Get());
        Material.SetTextureParameterValue(TEXT("SlopeMomentsTex"), SlopeMoments.Get());
    }
    if (Caustics) Material.SetTextureParameterValue(TEXT("CausticsTex"), Caustics.Get());
    if (RippleSurface) Material.SetTextureParameterValue(TEXT("WaterRipple"), RippleSurface.Get());
    if (FoamAge) Material.SetTextureParameterValue(TEXT("WaterFoamAge"),FoamAge.Get());
    Material.SetScalarParameterValue(TEXT("WaterSimReady"), bNearReady ? 1.0f : 0.0f);
}

void FBridgeWaterSim::Update(UMaterialInstanceDynamic* Material, float EnvClock, float DeltaSeconds,
    const FVector2f& WindVector, float WindStrength, float Rain, const FVector3f& SunDirection, float SunPower,
    FBridgeWaterDemand Demand)
{
    if (!Extension) return;
    const bool bSunlit = Demand.bCaustics && SunPower > 0.0f;
    const bool bActive = CVarWaterFFT.GetValueOnGameThread() != 0 && (Demand.bNearFFT || Demand.bFarFFT || bSunlit);
    const bool bNeedBind = bActive && (!Displacement || (bSunlit && !Caustics));
    if (bActive) EnsureFFT(bSunlit);

    // A dormant spectrum retains its phase and allocations. Do not integrate a backlog on resume.
    const float ClockDelta = EnvClock - LastEnvClock;
    const float Step = bStarted && ClockDelta >= 0.0f && ClockDelta <= 0.125f ? ClockDelta : DeltaSeconds;
    LastEnvClock = EnvClock;
    if (bActive) SimulationTime += Step;
    bStarted = bActive;
    bNearReady = bActive && Demand.bNearFFT;
    bCausticsActive = bActive && bSunlit;
    FWaterFrame Frame;
    Frame.Time = float(SimulationTime);
    Frame.DeltaSeconds = Step;
    if (!WindVector.IsNearlyZero()) Frame.WindDirection = WindVector.GetSafeNormal();
    Frame.WindStrength = FMath::Clamp(WindStrength, 0.0f, 1.0f);
    Frame.Rain = FMath::Clamp(Rain, 0.0f, 1.0f);
    Frame.SunDirection = SunDirection;
    Frame.bSunlit = bCausticsActive;
    Frame.bSmoothing = CVarWaterSmoothing.GetValueOnGameThread() != 0;
    Frame.bActive = bActive;
    if (Material)
    {
        if (bNeedBind) Bind(*Material);
        Material->SetScalarParameterValue(TEXT("WaterSimReady"), bNearReady ? 1.0f : 0.0f);
        Material->SetScalarParameterValue(TEXT("WaterSmoothing"), Frame.bSmoothing ? 1.0f : 0.0f);
        Material->SetScalarParameterValue(TEXT("SunCaustics"), bCausticsActive ? SunPower : 0.0f);
        Material->SetVectorParameterValue(TEXT("WaterSunDirection"),
            FLinearColor(SunDirection.X, SunDirection.Y, SunDirection.Z));
        Material->SetScalarParameterValue(TEXT("WaterLabPbrNormalWeight"),
            FMath::Clamp(CVarWaterLabPbrNormalWeight.GetValueOnGameThread(), 0.0f, 1.0f));
    }
    ENQUEUE_RENDER_COMMAND(UpdateMinecraftWater)([Ext = Extension, Frame](FRHICommandListImmediate&)
    {
        Ext->Frame = Frame;
        if (!Frame.bActive) Ext->bHasHistory = false;
    });
}

void FBridgeWaterSim::ReleaseRippleLease()
{
    if (UMaterialInstanceDynamic* Mat = LeaseMaterial.Get())
    {
        Mat->SetScalarParameterValue(TEXT("WaterRippleLayers"), 0.f);
        Mat->SetScalarParameterValue(TEXT("WaterTrackAge"), 0.f);
        Mat->SetVectorParameterValue(TEXT("WaterRippleInfo"), FLinearColor(0,0,0,0));
        BridgeFluid::RestoreTexture(*Mat, TEXT("WaterRipple"));
        BridgeFluid::RestoreTexture(*Mat, TEXT("WaterRippleTopology"));
        if (FoamAge) BridgeFluid::RestoreTexture(*Mat, TEXT("WaterFoamAge"));
    }
    LeaseMaterial.Reset();
    RippleSurface.Reset();
    FoamAge.Reset();
    const uint64 Epoch = LeasePolicy.Current().Epoch;
    UE_CLOG(BridgeFluid::Lease::Audit(), LogTemp, Display,
        TEXT("FluidLeaseReturn epoch=%llu owned=%d us=%llu"), Epoch,
        int32(RippleSurface.IsValid() || FoamAge.IsValid() || LeaseMaterial.IsValid()),
        uint64(FPlatformTime::Seconds()*1000000.));
    ENQUEUE_RENDER_COMMAND(ReleaseMinecraftRippleLease)([Ext = Extension, Epoch](FRHICommandListImmediate&)
    {
        Ext->RippleFrame = {};
        Ext->ColumnGrid.SafeRelease();
        Ext->FieldGrid.SafeRelease();
        Ext->Topology.SafeRelease();
        Ext->PreviousTopology.SafeRelease();
        Ext->RippleA.SafeRelease();
        Ext->RippleB.SafeRelease();
        Ext->Surface.SafeRelease();
        Ext->Age.SafeRelease();
        Ext->Flow.SafeRelease();
        Ext->GrowingState.SafeRelease();
        Ext->GrowingSurface.SafeRelease();
        Ext->GrowingAge.SafeRelease();
        Ext->LeaseMonitor.Release();
        Ext->bClearAge = true;
        Ext->bHasRippleHistory = false;
        UE_CLOG(BridgeFluid::Lease::Audit(), LogTemp, Display,
            TEXT("FluidLeaseRelease epoch=%llu owned=%d us=%llu"), Epoch,
            int32(Ext->RippleA || Ext->RippleB || Ext->Surface || Ext->Age || Ext->PreviousTopology || Ext->Flow ||
                Ext->ColumnGrid || Ext->FieldGrid || Ext->Topology || Ext->GrowingAge || Ext->GrowingSurface ||
                Ext->GrowingState || Ext->RippleFrame.bActive || !Ext->RippleFrame.Impulses.IsEmpty()),
            uint64(FPlatformTime::Seconds()*1000000.));
    });
}

void FBridgeWaterSim::UpdateRipples(UMaterialInstanceDynamic& Material, FBridgeRippleFrame&& Frame)
{
    if (!Extension) return;
    FTextureResource* Topology = Frame.Topology ? Frame.Topology->GetResource() : nullptr;
    const bool bReady = Frame.Grid && Frame.Field && GPixelFormats[PF_G16R16F].Supported &&
        (Frame.Topology ? Topology && (Frame.Layers == 1 || Frame.Layers == 2) : Frame.Layers == 1);
    const bool bEnable = BridgeFluid::Lease::Enabled();
    if (bLeaseMode != bEnable)
    {
        LeaseMaterial = &Material;
        LeasePolicy.Reset();
        ReleaseRippleLease();
        bLeaseMode = bEnable;
    }
    const bool bCanTrackAge = Frame.Transport == 3 && GPixelFormats[PF_R16F].Supported &&
        EnumHasAllFlags(GPixelFormats[PF_R16F].Capabilities,EPixelFormatCapabilities::UAV | EPixelFormatCapabilities::TypedUAVStore);
    if (bLeaseMode)
    {
        const bool bFlowReady = Frame.Flow && Frame.Flow->GetResource() && Topology;
        const bool bAge = bFlowReady && bCanTrackAge;
        BridgeFluid::Lease::FRequest Request;
        Request.Shape = {Frame.Domain.Size, Frame.Layers, Topology != nullptr, bAge, bFlowReady};
        Request.Scene = Frame.LeaseScene;
        Request.Group = Frame.TransportGroup;
        Request.Seconds = Frame.DeltaSeconds;
        Request.bConsumer = bReady && Frame.bHasConsumer;
        Request.bImpulse = !Frame.Impulses.IsEmpty();
        Request.bContinuous = Frame.bContinuous || Frame.bTracer;
        Request.bCut = Frame.bResetHistory;
        Frame.LeasePlan = LeasePolicy.Step(Request, Extension->LeaseMonitor.QuietEpoch());
        const auto& Plan = Frame.LeasePlan;
        BridgeFluid::Lease::LogPlan(Plan, Frame.LeaseScene, Frame.Impulses.Num(), Frame.bContinuous);
        Frame.bActive = Plan.Runs();
        if (RippleSurface) LeaseMaterial = &Material;
        if (!Plan.Owns())
        {
            if (Plan.bChange && RippleSurface) ReleaseRippleLease();
            return;
        }
        LeaseMaterial = &Material;
        if (!Plan.Runs() && !Plan.bChange) return;
        if (!Plan.Runs()) BridgeFluid::RestoreTexture(Material, TEXT("WaterRippleTopology"));
        Frame.Layers = Plan.Shape.Layers;
        Frame.bResetHistory |= Plan.bReset;
        if (Plan.bTrimmed) Frame.Transport = 2;
    }
    else Frame.bActive = Frame.bActive && bReady;
    const int32 Size = Frame.Domain.Size;
    const int32 Height = Size * Frame.Layers;
    if (Frame.bActive && (!RippleSurface || RippleSurface->GetSurfaceWidth() != Size || RippleSurface->GetSurfaceHeight() != Height))
    {
#if !UE_BUILD_SHIPPING
        if (FParse::Param(FCommandLine::Get(), TEXT("BridgeFlowAudit")))
            UE_LOG(LogTemp, Display, TEXT("FlowAllocate %d %d"), Size, Height);
#endif
        RippleSurface.Reset(NewObject<UBridgeWaterTexture>(GetTransientPackage(), NAME_None, RF_Transient));
        RippleSurface->Init(Size, 0, PF_FloatRGBA, 1, Height);
        Material.SetTextureParameterValue(TEXT("WaterRipple"), RippleSurface.Get());
        FTextureResource* Resource = RippleSurface->GetResource();
        ENQUEUE_RENDER_COMMAND(InitMinecraftRipples)([Ext = Extension, Resource, Size, Height, bLeased = bLeaseMode](FRHICommandListImmediate& RHICmdList)
        {
            const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(TEXT("MinecraftWater.RippleState"),
                Size, Height, PF_G16R16F).SetFlags(OutputFlags).SetInitialState(ERHIAccess::SRVMask);
            const bool bGrow = Ext->bHasRippleHistory && Ext->RippleA && Height == Size*2 &&
                Ext->RippleA->GetDesc().Extent == FIntPoint(Size,Size);
            if (bGrow)
            {
                Ext->GrowingAge = Ext->Age;
                Ext->GrowingState = Ext->RippleA;
                Ext->GrowingSurface = Ext->Surface;
            }
            if (bLeased)
            {
                Ext->RippleA.SafeRelease();
                Ext->RippleB.SafeRelease();
            }
            else
            {
                Ext->RippleA = CreateRenderTarget(RHICmdList.CreateTexture(Desc), TEXT("MinecraftWater.RippleA"));
                Ext->RippleB = CreateRenderTarget(RHICmdList.CreateTexture(Desc), TEXT("MinecraftWater.RippleB"));
            }
            Ext->Surface = CreateRenderTarget(Resource->GetTextureRHI(), TEXT("MinecraftWater.RippleSurface"));
            Ext->bHasRippleHistory = bGrow;
        });
    }
    if (Frame.bActive && Topology)
        Material.SetTextureParameterValue(TEXT("WaterRippleTopology"), Frame.Topology);
    Material.SetScalarParameterValue(TEXT("WaterRippleLayers"), Frame.bActive && Topology ? float(Frame.Layers) : 0.0f);
    FTextureResource* Flow = Frame.bActive && Frame.Flow ? Frame.Flow->GetResource() : nullptr;
    const bool bTrackAge = Flow && Frame.Transport == 3 && bCanTrackAge;
    if (bTrackAge && (!FoamAge || FoamAge->GetSurfaceWidth()!=Size || FoamAge->GetSurfaceHeight()!=Height))
    {
        FoamAge.Reset(NewObject<UBridgeWaterTexture>(GetTransientPackage(), NAME_None, RF_Transient));
        FoamAge->Init(Size,0,PF_R16F,1,Height);
        Material.SetTextureParameterValue(TEXT("WaterFoamAge"),FoamAge.Get());
    }
    if (!bTrackAge && FoamAge)
    {
        BridgeFluid::RestoreTexture(Material,TEXT("WaterFoamAge"));
        FoamAge.Reset();
    }
    FTextureResource* Age = FoamAge ? FoamAge->GetResource() : nullptr;
    Material.SetScalarParameterValue(TEXT("WaterTrackAge"),Age ? 1.f : 0.f);
    Frame.Flow = nullptr;
    Frame.Topology = nullptr;
    const FBridgeRippleDomain& Domain = Frame.Domain;
    const FVector2d Origin = Domain.GetOriginMeters() - FVector2d(Frame.GridOrigin.X, Frame.GridOrigin.Y);
    Material.SetVectorParameterValue(TEXT("WaterRippleInfo"), Frame.bActive && !Frame.bTracer
        ? FLinearColor(float(Origin.X), float(Origin.Y), Domain.GetWidthMeters(), Domain.GetTexelMeters())
        : FLinearColor(0, 0, 0, 0));
    ENQUEUE_RENDER_COMMAND(UpdateMinecraftRipples)([Ext = Extension, Topology, Flow, Age, Frame = MoveTemp(Frame)](FRHICommandListImmediate&) mutable
    {
        // Pin the actual RHIs across view families, never dereference stale texture resources on a later frame.
        if (Frame.bActive)
        {
            const auto Pin = [](TRefCountPtr<IPooledRenderTarget>& Target, FTextureResource* Resource, const TCHAR* Name)
            {
                if (!Resource) Target.SafeRelease();
                else if (!Target || Target->GetRHI() != Resource->GetTextureRHI())
                    Target = CreateRenderTarget(Resource->GetTextureRHI(), Name);
            };
            Pin(Ext->ColumnGrid, Frame.Grid, TEXT("MinecraftWater.ColumnGrid"));
            Pin(Ext->FieldGrid, Frame.Field, TEXT("MinecraftWater.FieldGrid"));
            Pin(Ext->Topology, Topology, TEXT("MinecraftWater.Topology"));
            Pin(Ext->Flow, Flow, TEXT("MinecraftWater.Flow"));
            if (!Age || !Ext->Age || Ext->Age->GetRHI()!=Age->GetTextureRHI()) Ext->bClearAge = true;
            Pin(Ext->Age, Age, TEXT("MinecraftWater.Age"));
        }
        else
        {
            Ext->Age.SafeRelease();
            Ext->Flow.SafeRelease();
            Ext->bClearAge = true;
            if (Frame.LeasePlan.Phase == BridgeFluid::Lease::EPhase::Sleeping)
            {
                Ext->ColumnGrid.SafeRelease();
                Ext->FieldGrid.SafeRelease();
                Ext->Topology.SafeRelease();
                Ext->PreviousTopology.SafeRelease();
                Ext->LeaseMonitor.Release();
            }
        }
        if (!Frame.bActive || Frame.bResetHistory)
        {
            Ext->bHasRippleHistory = false;
            Ext->GrowingAge.SafeRelease();
            Ext->GrowingState.SafeRelease();
            Ext->GrowingSurface.SafeRelease();
        }
        Frame.Grid = Frame.Field = nullptr;
        Ext->RippleFrame = MoveTemp(Frame);
    });
}

void FBridgeWaterSim::Reset()
{
    if (bLeaseMode)
    {
        LeasePolicy.Reset();
        ReleaseRippleLease();
    }
    SimulationTime = 0.0;
    LastEnvClock = 0.0f;
    bStarted = false;
    bNearReady = false;
    bCausticsActive = false;
    if (Extension)
    {
        ENQUEUE_RENDER_COMMAND(ResetMinecraftWater)([Ext = Extension](FRHICommandListImmediate&)
        {
            Ext->Frame = {};
            Ext->RippleFrame = {};
            Ext->ColumnGrid.SafeRelease();
            Ext->FieldGrid.SafeRelease();
            Ext->Topology.SafeRelease();
            Ext->Age.SafeRelease();
            Ext->Flow.SafeRelease();
            Ext->bClearAge = true;
            Ext->PreviousTopology.SafeRelease();
            Ext->GrowingAge.SafeRelease();
            Ext->GrowingState.SafeRelease();
            Ext->GrowingSurface.SafeRelease();
            Ext->bHasHistory = false;
            Ext->bHasRippleHistory = false;
        });
    }
}
