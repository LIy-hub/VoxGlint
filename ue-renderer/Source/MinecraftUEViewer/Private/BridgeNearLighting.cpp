#include "BridgeNearLighting.h"
#include "BridgeEnvironmentLog.h"
#include "BridgeProxySpecular.h"
#include "BridgeQuality.h"
#include "BridgeLavaLighting.h"
#include "BridgeGlassLighting.h"
#include "BridgeNetherAtmosphere.h"
#include "BridgeWaterSun.h"
#include "Camera/CameraComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/LocalLightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLightProfile.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Math/Float16.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TextureResource.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
    constexpr uint8 FaceMask = 0x3f;
    constexpr uint8 CoveredFace = 0x80;
    constexpr int8 CenterSource = -1;
    const FIntVector FaceNormals[] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    constexpr int32 FaceCount = UE_ARRAY_COUNT(FaceNormals);

    TAutoConsoleVariable<int32> CVarPointLightBudget(TEXT("mcue.PointLights.Max"), 1024,
        TEXT("Maximum nearby Minecraft point lights with hardware MegaLights (0..2048)."));
    TAutoConsoleVariable<int32> CVarFallbackLightBudget(TEXT("mcue.PointLights.FallbackMax"), 48,
        TEXT("Maximum nearby Minecraft point lights with deferred lighting (0..128)."));
    TAutoConsoleVariable<float> CVarFaceLightSpecularScale(TEXT("mcue.PointLights.FaceSpecularScale"), -1.0f,
        TEXT("Specular contribution of terrain surface lights, including combined point proxies (-1 = auto, 0..1 = override)."));
    constexpr double BlockLightDistance = 80.0;
    constexpr float BlockLightFadeSeconds = FBridgeLightingLod::FadeSeconds;
    constexpr double MinBlockLightSelectionInterval = 0.065;
    constexpr int32 FallbackShadowBlends = 4;
    constexpr int32 FallbackShadowLights = 8;
    constexpr float MinBlockLightIntensity = 0.005f;
    constexpr float FaceRectSizeBlocks = 10.0f / 16.0f;
    constexpr int8 MergedFaceSlot = 48;
    constexpr int32 MaxMergedLightEdge = 8;
    TAutoConsoleVariable<int32> CVarMergeLightRects(TEXT("mcue.BlockLights.MergeRects"), VOXGLINT_NATIVE_LIGHTS,
        TEXT("0 off, 1 all compatible faces, 2 sampled surfaces only (smaller groups near shorelines)."));
    TAutoConsoleVariable<int32> CVarPointLightScreenImportance(TEXT("mcue.PointLights.ScreenImportance"), 1,
        TEXT("Weight local light selection by camera frustum visibility, influence sphere overlap, and solid angle."));
    TAutoConsoleVariable<float> CVarPointLightHysteresis(TEXT("mcue.PointLights.Hysteresis"), 0.82f,
        TEXT("Score multiplier (< 1 retains active lights) to prevent boundary ping-ponging in dense scenes."));

    float FaceLightRangeBlocks(uint8 Level)
    {
        return 2.4f + 8.1f * (Level / 15.0f);
    }

    float LocalShadowWeight(double Distance, int32 Range)
    {
        if (Range <= 0) return 1.0f;
        return float(1.0 - FMath::SmoothStep(FMath::Max(0.0, Range - 8.0), double(Range), Distance));
    }

    FIntVector SlotKey(const FIntVector& Block, int8 Slot)
    {
        // Height is bounded by the world message. X/Z retain the full world-border range.
        static_assert(8 + BridgeWire::MaxMaterialPatches <= 64);
        return FIntVector(Block.X, Block.Y * 64 + Slot + 1, Block.Z);
    }

}

namespace
{
    // The terrain atlas keeps its mips resident for filter changes. AtlasPatch has already applied
    // Minecraft's real frame (including interpolation) to these bytes on the game thread.
    struct FEmissionAtlasSampler
    {
        UTexture2D* Albedo;
        UTexture2D* Pbr;
        FTexture2DMipMap* ColorMip = nullptr;
        FTexture2DMipMap* MaskMip = nullptr;
        const FColor* Colors = nullptr;
        const FColor* Masks = nullptr;
        TMap<BridgeWire::FEmitterFootprint, FLinearColor> SharedSamples;

        FEmissionAtlasSampler(UTexture2D* A, UTexture2D* P) : Albedo(A), Pbr(P) {}
        ~FEmissionAtlasSampler()
        {
            if (ColorMip) ColorMip->BulkData.Unlock();
            if (MaskMip) MaskMip->BulkData.Unlock();
        }
        bool Open()
        {
            if (ColorMip) return Colors && Masks;
            auto* A = Albedo ? Albedo->GetPlatformData() : nullptr;
            auto* P = Pbr ? Pbr->GetPlatformData() : nullptr;
            if (!A || !P || A->Mips.IsEmpty() || P->Mips.IsEmpty()) return false;
            auto& C = A->Mips[0];
            auto& M = P->Mips[0];
            if (C.SizeX != M.SizeX || C.SizeY != M.SizeY || C.BulkData.GetBulkDataSize() != int64(C.SizeX)*C.SizeY*4 ||
                M.BulkData.GetBulkDataSize() != C.BulkData.GetBulkDataSize() || !C.BulkData.IsBulkDataLoaded() || !M.BulkData.IsBulkDataLoaded()) return false;
            ColorMip = &C;
            MaskMip = &M;
            Colors = static_cast<const FColor*>(C.BulkData.LockReadOnly());
            Masks = static_cast<const FColor*>(M.BulkData.LockReadOnly());
            return Colors && Masks;
        }
        FLinearColor Read(const BridgeWire::FEmitterFootprint& Key)
        {
            if (const auto* Cached = SharedSamples.Find(Key)) return *Cached;
            FVector2f UV[4];
            for (int32 I=0; I<4; ++I)
                UV[I] = FVector2f(Key.UV[I] >> 16, Key.UV[I] & 65535) / 65535.f;
            FLinearColor Sum(0,0,0,0);
            constexpr int Edge = 8;
            for (int Y=0; Y<Edge; ++Y) for (int X=0; X<Edge; ++X)
            {
                const float S = (X+.5f)/Edge, T = (Y+.5f)/Edge;
                const FVector2f At = UV[0]*(1-FMath::Max(S,T)) + UV[2]*FMath::Min(S,T) +
                    (S>T ? UV[1]*(S-T) : UV[3]*(T-S));
                const int64 Index = int64(FMath::Clamp(int32(At.Y * ColorMip->SizeY), 0, ColorMip->SizeY - 1)) * ColorMip->SizeX +
                    FMath::Clamp(int32(At.X * ColorMip->SizeX), 0, ColorMip->SizeX - 1);
                const FLinearColor RGB = FLinearColor::FromSRGBColor(Colors[Index]);
                float Mask = Key.Mode == 3 ? 1.f : Masks[Index].B / 255.f;
                if (Key.Mode >= 2)
                {
                    const float YLinear = .2126f*RGB.R + .7152f*RGB.G + .0722f*RGB.B;
                    const float Value = .5f*(FMath::Max3(RGB.R,RGB.G,RGB.B) + YLinear);
                    if (Key.Mode == 4)
                    {
                        const float Reference = FMath::Max(1.f / 255, (1.f-Mask)/.75f);
                        const float Ring = FMath::SmoothStep(.89f,1.005f,YLinear / Reference);
                        Mask = .018f + FMath::Min(1.f,4.f*Mask) * .30f * Ring * Ring;
                    }
                    else if (Key.Mode == 3)
                    {
                        Mask = FMath::SmoothStep(.032f,.74f,Value);
                    }
                    else
                    {
                        Mask *= .035f + .965f * FMath::SmoothStep(.015f,.80f,Value);
                    }
                }
                Sum += RGB * (Mask * RGB.A);
            }
            return SharedSamples.Add(Key,Sum / float(Edge*Edge));
        }
    };
}

void FBridgeNearLighting::CreateBlockLightProfiles(AActor& ResourceOwner)
{
    constexpr int32 Size = 256;

    const auto CreateProfile = [&ResourceOwner](TFunctionRef<float(float, float)> Mask) -> UTextureLightProfile*
    {
        UTextureLightProfile* Profile = NewObject<UTextureLightProfile>(&ResourceOwner, NAME_None, RF_Transient);
        if (!Profile) return nullptr;
        Profile->Brightness = -1.0f;
        Profile->SRGB = false;
        Profile->Filter = TF_Bilinear;
        Profile->AddressX = TA_Clamp;
        Profile->AddressY = TA_Wrap;
        Profile->NeverStream = true;
        Profile->LODGroup = TEXTUREGROUP_IESLightProfile;
        Profile->bNotOfflineProcessed = true;

        FTexturePlatformData* PlatformData = new FTexturePlatformData();
        PlatformData->SizeX = Size;
        PlatformData->SizeY = Size;
        PlatformData->SetNumSlices(1);
        PlatformData->PixelFormat = PF_R16F;
        FTexture2DMipMap* Mip = new FTexture2DMipMap(Size, Size, 1);
        PlatformData->Mips.Add(Mip);
        Mip->BulkData.Lock(LOCK_READ_WRITE);
        FFloat16* Dest = reinterpret_cast<FFloat16*>(Mip->BulkData.Realloc(Size * Size * sizeof(FFloat16)));
        double TotalWeight = 0.0;
        double WeightedIntensity = 0.0;
        for (int32 Y = 0; Y < Size; ++Y)
        {
            const float Phi = ((float(Y) + 0.5f) / float(Size) - 0.5f) * UE_TWO_PI;
            FFloat16* Row = Dest + Y * Size;
            for (int32 X = 0; X < Size; ++X)
            {
                const float Angle = ((float(X) + 0.5f) / float(Size) - 0.5f) * UE_PI;
                const float Weight = FMath::Cos(Angle);
                const float Value = Mask(Angle, Phi);
                TotalWeight += Weight;
                WeightedIntensity += Weight * Value;
                Row[X] = FFloat16(Value);
            }
        }
        Mip->BulkData.Unlock();
        Profile->TextureMultiplier = float(TotalWeight / WeightedIntensity);
        Profile->SetPlatformData(PlatformData);
        Profile->UpdateResource();
        return Profile;
    };
    // The axial lobe has a mean of 1 over the sphere. It directs light out and down at the same total flux.
    SmallEmitterIesProfile = CreateProfile([](float Angle, float) { return 1.0f - 0.9f * FMath::Sin(Angle); });
}

void FBridgeNearLighting::RecyclePointLight(int32 Slot, FBridgeGlassLighting& GlassLighting)
{
    ULocalLightComponent* Light = PointLightPool[Slot];
#if !VOXGLINT_NATIVE_LIGHTS
    GlassLighting.Forget(*Light);
#endif
    Light->SetVisibility(false);
    if (Light->IsA<URectLightComponent>())
    {
        FreeFaceLights.Add(Slot);
    }
    else if (Light->IESTexture != nullptr)
    {
        FreeProfiledLights.Add(Slot);
    }
    else
    {
        FreePointLights.Add(Slot);
    }
}

void FBridgeNearLighting::BuildRects(const FIntVector& Section,
    TConstArrayView<BridgeWire::FSectionLight> Lights, FSectionLightRects* LavaGroups)
{
    if (LavaGroups) *LavaGroups = {};
    else
    {
        if (!SectionLightRectMode) return;
        SectionLightRects.Remove(Section);
    }
    if (Lights.Num() < 2) return;

    // One verified surface per block and orientation. Covered and partial
    // emitters retain their original optical path and representation.
    TMap<FIntVector, int32> ByBlock;
    TArray<int32> Anchors;
    TArray<int8> Faces;
    Faces.Init(INDEX_NONE, Lights.Num());
    for (int32 Index = 0; Index < Lights.Num(); ++Index)
    {
        const auto& Light = Lights[Index];
        const uint32 Mask = Light.Flags & FaceMask;
        if (FMath::CountBits(Mask) != 1 || (Light.Flags & CoveredFace)) continue;
        const int32 Face = FMath::CountTrailingZeros(Mask);
        if (!LavaGroups && SectionLightRectMode == 2 && (!Light.bMaterial || Light.Patches.Num() != 1 ||
            Light.Patches[0].SampleArea <= 0)) continue;
        if (Light.bMaterial)
        {
            if (Light.Patches.Num() != 1) continue;
            const auto& Patch = Light.Patches[0];
            const FVector3f Normal(FaceNormals[Face]);
            // Fluid surfaces are inset. Keep their wire height and never span a step.
            const bool bInsetTop = Face == 1 && Patch.SampleArea > 0 &&
                Patch.Center.Y > 0 && Patch.Center.Y <= 1 &&
                Patch.Center.X == 0.5f && Patch.Center.Z == 0.5f;
            if (!Patch.Normal.Equals(Normal, 0.002f) ||
                (!bInsetTop && !Patch.Center.Equals(FVector3f(0.5f) + Normal * 0.5f, 0.002f)) ||
                !FMath::IsNearlyEqual(Patch.Width, 1.0f, 0.002f) ||
                !FMath::IsNearlyEqual(Patch.Height, 1.0f, 0.002f) ||
                Patch.WidthAxis.GetAbsMax() < 0.998f || Patch.Power <= 0.0f)
            {
                continue;
            }
        }
        Faces[Index] = Face;
        ByBlock.Add(SlotKey(Light.Block, Face), Index);
        Anchors.Add(Index);
    }
    if (ByBlock.Num() < 2) return;

    FSectionLightRects Result;
    Result.Membership.Init(INDEX_NONE, Lights.Num());
    Anchors.Sort([&](int32 I, int32 J)
    {
        const auto& A = Lights[I].Block;
        const auto& B = Lights[J].Block;
        if (A == B) return Faces[I] < Faces[J];
        if (A.X != B.X) return A.X < B.X;
        if (A.Y != B.Y) return A.Y < B.Y;
        return A.Z < B.Z;
    });
    for (const int32 Index : Anchors)
    {
        const FIntVector Anchor = Lights[Index].Block;
        if (Result.Membership[Index] != INDEX_NONE) continue;
        const auto& Light = Lights[Index];
        const int8 Face = Faces[Index];
        const FIntVector Normal = FaceNormals[Face];
        const FIntVector U = Normal.X ? FIntVector(0, 1, 0) : FIntVector(1, 0, 0);
        const FIntVector V = Normal.Z ? FIntVector(0, 1, 0) : FIntVector(0, 0, 1);
        const auto Matches = [&](const FIntVector& Block)
        {
            const int32* OtherIndex = ByBlock.Find(SlotKey(Block, Face));
            if (!OtherIndex || Faces[*OtherIndex] != Face || Result.Membership[*OtherIndex] != INDEX_NONE) return false;
            const auto& Other = Lights[*OtherIndex];
            if (Other.Level != Light.Level || Other.Color != Light.Color || Other.bMaterial != Light.bMaterial) return false;
            if (!FMath::IsNearlyEqual(Other.SurfaceShare, Light.SurfaceShare, .02f)) return false;
            if (!Light.bMaterial) return true;
            const auto& A = Light.Patches[0];
            const auto& B = Other.Patches[0];
            return A.Center.Equals(B.Center, 1.e-4f) && A.WidthAxis.Equals(B.WidthAxis, 0.01f) &&
                A.Color == B.Color && FMath::IsNearlyEqual(A.Power, B.Power, 1.e-4f) &&
                A.Footprint == B.Footprint && FMath::IsNearlyEqual(A.SampleArea, B.SampleArea, 1.e-4f) &&
                A.SampleTint == B.SampleTint;
        };

        const int32 Edge = !LavaGroups && SectionLightRectMode == 2 ? 4 : MaxMergedLightEdge;
        int32 Width = 1;
        while (Width < Edge && Matches(Anchor + U * Width)) ++Width;
        int32 RectHeight = 1;
        // For stepped shorelines, a narrower rectangle can cover more faces
        // than the entire first row. Never bridge a hole or a change in height.
        const int32 FirstRow = Width;
        int32 Span = FirstRow;
        for (int32 Y = 1; Y < Edge; ++Y)
        {
            int32 X = 0;
            while (X < Span && Matches(Anchor + U * X + V * Y)) ++X;
            if (!X || (!LavaGroups && X < FirstRow)) break;
            Span = X;
            if (Span * (Y + 1) > Width * RectHeight)
            {
                Width = Span;
                RectHeight = Y + 1;
            }
            if (Span * Edge <= Width * RectHeight) break;
        }
        if (Width * RectHeight < 2) continue;

        const FVector LocalCenter = Light.bMaterial ? FVector(Light.Patches[0].Center) : FVector(0.5) + FVector(Normal) * 0.5;
        const FVector Center = FVector(Anchor) + LocalCenter +
            (FVector(U * (Width - 1)) + FVector(V * (RectHeight - 1))) * 0.5;
        const int32 GroupIndex = Result.Rects.Add({Anchor, Center, FVector(U), Index, Width * RectHeight,
            uint8(Face),
            Width - 1 + FaceRectSizeBlocks, RectHeight - 1 + FaceRectSizeBlocks});
        for (int32 Y = 0; Y < RectHeight; ++Y)
        for (int32 X = 0; X < Width; ++X)
        {
            Result.Membership[ByBlock.FindChecked(SlotKey(Anchor + U * X + V * Y, Face))] = GroupIndex;
        }
    }
    if (LavaGroups) *LavaGroups = MoveTemp(Result);
    else if (!Result.Rects.IsEmpty()) SectionLightRects.Add(Section, MoveTemp(Result));
}

void FBridgeNearLighting::RebuildSectionLightRects(const FIntVector& Section, TConstArrayView<BridgeWire::FSectionLight> Lights)
{
    BuildRects(Section, Lights);
}

void FBridgeNearLighting::ResetSectionRects()
{
    SectionLightRects.Reset();
    SectionLightRectMode = CVarMergeLightRects.GetValueOnGameThread();
    bNearbyFixture = false;
    ActiveMergedLavaLightCount = 0;
}

void FBridgeNearLighting::Select(const FSelectionInput& Input)
{
    const FVector& CameraPositionMC = Input.CameraPositionMC;
    const FVector& CameraForwardMC = Input.CameraForwardMC;
    const uint32 SceneSerial = Input.SceneSerial;
    const bool bTrace = Input.bTrace;
    const auto& SectionLights = Input.SectionLights;
    const auto* LavaLighting = Input.LavaLighting;
    auto* LightingLod = Input.LightingLod;
    auto& GlassLighting = Input.GlassLighting;
    const double Now = FPlatformTime::Seconds();
    const bool bScreenImportance = CVarPointLightScreenImportance.GetValueOnGameThread() != 0;
    const bool bHasCameraForward = !CameraForwardMC.IsNearlyZero();
    const FVector CamFwdDir = bHasCameraForward ? CameraForwardMC.GetSafeNormal() : FVector::ZeroVector;
    const bool bFastTurnWake = bScreenImportance && bHasCameraForward && !LastPointLightForwardMC.IsNearlyZero() &&
        FVector::DotProduct(CamFwdDir, LastPointLightForwardMC) < 0.965;
    if (!Input.Dimension || Input.CameraFrames == 0 || (!bFastTurnWake && Now < NextPointLightUpdate) ||
        Now - LastPointLightUpdate < MinBlockLightSelectionInterval ||
        (SectionLights.IsEmpty() && (!LavaLighting || LavaLighting->IsEmpty()) && ActivePointLights.IsEmpty()))
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftUpdatePointLights);
    const int32 MergeMode = CVarMergeLightRects.GetValueOnGameThread();
    if (MergeMode != SectionLightRectMode)
    {
        SectionLightRectMode = MergeMode;
        SectionLightRects.Reset();
        if (MergeMode)
        {
            for (const auto& Pair : SectionLights) RebuildSectionLightRects(Pair.Key, Pair.Value);
        }
    }
    double TurnAlpha = 0.0;
    if (bHasCameraForward && !LastPointLightForwardMC.IsNearlyZero() && LastPointLightUpdate > 0.0)
    {
        const double DtSelection = FMath::Max(0.03, Now - LastPointLightUpdate);
        const double TurnRad = FMath::Acos(FMath::Clamp(FVector::DotProduct(CamFwdDir, LastPointLightForwardMC), -1.0, 1.0));
        const double DegPerSec = FMath::RadiansToDegrees(TurnRad) / DtSelection;
        TurnAlpha = FMath::SmoothStep(45.0, 220.0, DegPerSec);
    }
    if (bHasCameraForward) LastPointLightForwardMC = CamFwdDir;
    const UCameraComponent* CamComp = Input.ReadCameraComponent();
    const double HorizFovDeg = CamComp ? FMath::Clamp(double(CamComp->FieldOfView), 30.0, 150.0) : 90.0;
    const double Aspect = CamComp && CamComp->AspectRatio > 0.1f ? double(CamComp->AspectRatio) : (16.0 / 9.0);
    const double TanHalfH = FMath::Tan(FMath::DegreesToRadians(0.5 * HorizFovDeg));
    const double TanHalfV = TanHalfH / Aspect;
    const double HalfConeRad = FMath::Atan(FMath::Sqrt(TanHalfH * TanHalfH + TanHalfV * TanHalfV));
    const double BaseHysteresis = FMath::Clamp(double(CVarPointLightHysteresis.GetValueOnGameThread()), 0.50, 1.0);

    // Section packets can arrive on consecutive frames. Coalesce ranking work while fades tick every frame.
    LastPointLightUpdate = Now;
    NextPointLightUpdate = Now + 0.14;
    ++PointLightRevision;
    const bool bMegaLights = BridgeQuality::MegaLights();
    const bool bLod = LightingLod && LightingLod->IsEnabled();
    const int32 LocalShadowRange = BridgeQuality::HighVisualLocalShadowRange();
    const int32 Budget = bMegaLights ? FMath::Clamp(CVarPointLightBudget.GetValueOnGameThread(), 0, 2048)
        : FMath::Clamp(CVarFallbackLightBudget.GetValueOnGameThread(), 0, 128);
    const auto Specular = FBridgeProxySpecular::Read();
    const float FaceSpecularScale = Specular.WithOverride(CVarFaceLightSpecularScale.GetValueOnGameThread(),
        BridgeQuality::LumenReflectionsEnabled() || BridgeQuality::VoxelReflectionRoughness() > 0 ? 0.f : 0.55f);

    enum class ELightProxyKind : uint8
    {
        Point,
        ProfiledPoint,
        Rect
    };
    const auto LightKindOf = [](const ULocalLightComponent* Light) -> ELightProxyKind
    {
        if (Light->IsA<URectLightComponent>())
        {
            return ELightProxyKind::Rect;
        }
        return Light->IESTexture != nullptr ? ELightProxyKind::ProfiledPoint : ELightProxyKind::Point;
    };

    struct FCandidate
    {
        const BridgeWire::FSectionLight* Source;
        FIntVector Key;
        double Score;
        int8 Face;
        FLinearColor Color;
        float FluxShare;
        const FMergedLightRect* Rect;
        bool bRequiresShadow;
        bool bSculkGlow;
        bool bHandoff = false;
        int32 LavaIndex = INDEX_NONE;
    };
    const auto Better = [](const FCandidate& A, const FCandidate& B)
    {
        if (A.Score != B.Score) return A.Score < B.Score;
        if (A.Key.X != B.Key.X) return A.Key.X < B.Key.X;
        if (A.Key.Y != B.Key.Y) return A.Key.Y < B.Key.Y;
        return A.Key.Z < B.Key.Z;
    };
    const auto Worse = [&Better](const FCandidate& A, const FCandidate& B) { return Better(B, A); };
    TArray<FCandidate> Candidates;
    TArray<FLavaProxyDescriptor> LavaCandidates;
    TSet<FIntVector, DefaultKeyFuncs<FIntVector>, TInlineSetAllocator<32>> HandoffRetireKeys;
    Candidates.Reserve(Budget);
    FEmissionAtlasSampler Sampler(Input.ReadAlbedo(), Input.ReadPbr());
    constexpr float CoveredRectSizeBlocks = 0.20f;
    constexpr double CoveredSourceDepthBlocks = 0.0145;
    constexpr float CoveredRayEndBiasCm = 5.0f;
    constexpr double SurfaceOffsetBlocks = 0.005;
    constexpr double SourceInsetBlocks = 0.0015;
    const float BaseLumens = FBridgeLightingLod::Level15Lumens * BridgeQuality::BlockLightScale();
    if (Budget > 0)
    {
        const double Range = bLod ? LightingLod->NearDistance() : bMegaLights && LocalShadowRange > 0
            ? FMath::Min(double(LocalShadowRange), BlockLightDistance) : BlockLightDistance;
        const double RangeSq = FMath::Square(Range);
        constexpr double RearPenaltyRangeSq = FMath::Square(8.0);
        const bool bMergeLakeTops = *Input.Dimension != BridgeWire::EDimension::Nether ||
            FBridgeNetherAtmosphere::IsLavaMergeEnabled();
        const auto RankTile = [&](const FVector& SectionCenter, const TArray<BridgeWire::FSectionLight>& Sources,
                                  const FSectionLightRects* Rects)
        {
            const FVector Delta = (SectionCenter - CameraPositionMC).GetAbs();
            const FVector DistanceToBounds = (Delta - FVector(8.0)).ComponentMax(FVector::ZeroVector);
            if (DistanceToBounds.SizeSquared() > RangeSq)
            {
                return;
            }
            TBitArray<TInlineAllocator<4>> Merge, Occluded, Splitting, Merging;
            const int32 Num = Sources.Num();
            if (Rects)
            {
                Merge.Init(false, Rects->Rects.Num());
                Occluded.Init(false, Rects->Rects.Num());
                Splitting.Init(false, Rects->Rects.Num());
                Merging.Init(false, Rects->Rects.Num());
                for (int32 Group = 0; Group < Rects->Rects.Num(); ++Group)
                {
                    const auto& Rect = Rects->Rects[Group];
                    const FVector Normal(FaceNormals[Rect.GeometricFace]);
                    const FVector Extent = Rect.WidthAxis * (0.5 * Rect.Width) +
                        FVector::CrossProduct(Normal, Rect.WidthAxis).GetAbs() * (0.5 * Rect.Height);
                    const FBox Surface(Rect.Center - Extent, Rect.Center + Extent);
                    const FIntVector Key = SlotKey(Rect.Anchor, MergedFaceSlot + Rect.GeometricFace);
                    const auto* Active = ActivePointLights.Find(Key);
                    const double Near = Active && Active->bSelected ? 3.0 : 4.0;
                    const double Reach = FaceLightRangeBlocks(Sources[Rect.SourceIndex].Level) + Extent.Length();
                    const FBox FrontPrism = Surface.ShiftBy(Normal * 0.08) + Surface.ShiftBy(Normal * 4.0);
                    Occluded[Group] = LightingLod && LightingLod->IntersectsBarrier(FrontPrism);
                    Merge[Group] = Surface.ComputeSquaredDistanceToPoint(CameraPositionMC) >= FMath::Square(Near) &&
                        (Rect.Center - CameraPositionMC).SizeSquared() <= FMath::Square(FMath::Max(0.0, Range - Extent.Length())) &&
                        !Occluded[Group] &&
                        !GlassLighting.MayIntersect(FBox(Rect.Center - FVector(Reach), Rect.Center + FVector(Reach)));
                    if (!Merge[Group] && Active && Active->Admission > 0.0f)
                    {
                        Splitting[Group] = true;
                        HandoffRetireKeys.Add(Key);
                    }
                }
                for (int32 I = 0; I < Num; ++I)
                {
                    const int32 Group = Rects->Membership[I];
                    if (Group == INDEX_NONE || !Merge[Group]) continue;
                    const int8 ChildSlot = Sources[I].bMaterial ? int8(FaceCount) : int8(Rects->Rects[Group].GeometricFace);
                    const FIntVector ChildKey = SlotKey(Sources[I].Block, ChildSlot);
                    if (const FActiveBlockLight* Child = ActivePointLights.Find(ChildKey); Child && Child->Admission > 0.0f)
                    {
                        Merging[Group] = true;
                        HandoffRetireKeys.Add(ChildKey);
                    }
                }
            }
            for (int32 Item = 0; Item < Num; ++Item)
            {
                const int32 Index = Item;
                const BridgeWire::FSectionLight& Source = Sources[Index];
                const int32 Group = Rects ? Rects->Membership[Index] : INDEX_NONE;
                const FMergedLightRect* Rect = Group != INDEX_NONE && Merge[Group] ? &Rects->Rects[Group] : nullptr;
                if (Rect && Rect->SourceIndex != Index) continue;
                // SectionCapture sends sculk clusters as ordinary single-face records with a fixed palette entry.
                const bool bSculkGlow = !Source.bMaterial && Source.Level >= 3 && Source.Level <= 6 &&
                    Source.Color == FColor(0x16, 0xC8, 0xD8) && (Source.Flags & CoveredFace) == 0 &&
                    FMath::CountBits(uint32(Source.Flags & FaceMask)) == 1;
                const FVector ToBlock = (Rect ? Rect->Center : FVector(Source.Block) + FVector(0.5)) - CameraPositionMC;
                const double DistanceSq = ToBlock.SizeSquared();
                const bool bOutsideShadows = !bLod && LocalShadowRange > 0 && DistanceSq >= FMath::Square(double(LocalShadowRange));
                if (DistanceSq > RangeSq || (bSculkGlow && DistanceSq > FMath::Square(18.0)) ||
                    (bOutsideShadows && (bMegaLights || (Source.Patches.Num() == 1 && Source.Patches[0].IsCenteredPoint()))))
                {
                    continue;
                }
                double ViewPenalty = 1.0;
                double SphereOutside = 0.0;
                double NearInside = 0.0;
                const double ExtentHalfDiag = Rect ? 0.5 * FVector2D(Rect->Width, Rect->Height).Size() : 0.5;
                const double InfluenceBlocks = (bSculkGlow ? double(Source.Level + 1) : double(FaceLightRangeBlocks(Source.Level))) + ExtentHalfDiag;
                if (bHasCameraForward && DistanceSq > 1.e-6)
                {
                    const double Distance = FMath::Sqrt(DistanceSq);
                    const double Cosine = FMath::Clamp(FVector::DotProduct(ToBlock, CamFwdDir) / Distance, -1.0, 1.0);
                    if (bScreenImportance)
                    {
                        NearInside = 1.0 - FMath::SmoothStep(0.45 * InfluenceBlocks, 1.05 * InfluenceBlocks, Distance);
                        const double SphereHalfAngle = Distance > InfluenceBlocks
                            ? FMath::Asin(FMath::Clamp(InfluenceBlocks / Distance, 0.0, 1.0))
                            : UE_HALF_PI;
                        const double ViewAngle = FMath::Acos(Cosine);
                        const double CenterOutside = ViewAngle - HalfConeRad;
                        SphereOutside = ViewAngle - (HalfConeRad + SphereHalfAngle);
                        if (CenterOutside <= 0.0)
                        {
                            ViewPenalty = FMath::Lerp(0.92, 1.0, FMath::SmoothStep(0.0, FMath::Max(0.2, HalfConeRad), ViewAngle));
                        }
                        else if (SphereOutside <= 0.0)
                        {
                            const double OverlapFrac = FMath::Clamp(CenterOutside / FMath::Max(0.15, SphereHalfAngle), 0.0, 1.0);
                            ViewPenalty = FMath::Lerp(1.0, 1.45, FMath::SmoothStep(0.0, 1.0, OverlapFrac));
                        }
                        else
                        {
                            ViewPenalty = FMath::Lerp(1.45, 2.85, FMath::SmoothStep(0.0, 0.65, SphereOutside));
                        }
                        ViewPenalty = FMath::Lerp(ViewPenalty, FMath::Min(ViewPenalty, 1.12), NearInside);
                    }
                    else if (DistanceSq > RearPenaltyRangeSq)
                    {
                        ViewPenalty += 0.35 * (1.0 - FMath::SmoothStep(-0.25, -0.05, Cosine));
                    }
                }
                const double Score = ((DistanceSq + 1.0) * ViewPenalty) / FMath::Square(double(Source.Level));
                const bool bHandoff = Group != INDEX_NONE && (Rect ? Merging[Group] : Splitting[Group]);
                const auto Offer = [&](int8 Face, double Priority, float FluxShare, FLinearColor Color = FLinearColor::White)
                {
                    const bool bCentered = Face >= FaceCount && Source.Patches[Face - FaceCount].IsCenteredPoint();
                    if (bCentered && bOutsideShadows) return;
                    const FIntVector Key = SlotKey(Source.Block, Rect ? MergedFaceSlot + Rect->GeometricFace :
                        (bCentered ? 6 + BridgeWire::MaxMaterialPatches : Face));
                    const FActiveBlockLight* Active = ActivePointLights.Find(Key);
                    const bool bRetained = (Active && Active->bSelected) || bHandoff;
                    double Hysteresis = bRetained ? BaseHysteresis : 1.0;
                    if (bRetained && bScreenImportance && SphereOutside > 0.0 && TurnAlpha > 0.0)
                    {
                        Hysteresis = FMath::Lerp(BaseHysteresis, 0.95,
                            TurnAlpha * FMath::SmoothStep(0.0, 0.45, SphereOutside) * (1.0 - NearInside));
                    }
                    const int32 Count = Rect ? Rect->Count : 1;
                    const FCandidate Candidate{&Source, Key, Score * Hysteresis * Priority / FMath::Sqrt(float(Count)),
                        Face, Color, FluxShare * Count, Rect, Rect && Occluded[Group], bSculkGlow, bHandoff};
                    if (Candidates.Num() < Budget)
                    {
                        Candidates.HeapPush(Candidate, Worse);
                    }
                    else if (Better(Candidate, Candidates.HeapTop()))
                    {
                        Candidates.HeapPopDiscard(Worse, EAllowShrinking::No);
                        Candidates.HeapPush(Candidate, Worse);
                    }
                };
                if (bSculkGlow)
                {
                    // Small pools of fill yield to stronger fixtures when the local-light budget is tight.
                    Offer(int8(FMath::CountTrailingZeros(uint32(Source.Flags & FaceMask))), 4.0, 1.0f);
                    continue;
                }
                if (Source.bMaterial)
                {
                    struct FPatchSample { FLinearColor Color; float Power; };
                    TArray<FPatchSample, TInlineAllocator<BridgeWire::MaxMaterialPatches>> Samples;
                    float TotalPower = 0.0f;
                    const bool bCoveredEmitter = (Source.Flags & CoveredFace) != 0;
                    bool bCanCombineFaces = !Source.bLava && !bMegaLights && !bCoveredEmitter && Source.Patches.Num() > 1;
                    bool bHasDifferentFaces = false;
                    FVector3f FirstFaceNormal = FVector3f::ZeroVector;
                    for (int32 I = 0; I < Source.Patches.Num(); ++I)
                    {
                        const auto& Patch = Source.Patches[I];
                        float Power = Patch.Power;
                        FLinearColor Color = FLinearColor::FromSRGBColor(Patch.Color);
                        if (Patch.SampleArea > 0 && Sampler.Open())
                        {
                            Color = Sampler.Read(Patch.Footprint) * FLinearColor::FromSRGBColor(Patch.SampleTint);
                            const float Peak = FMath::Max3(Color.R,Color.G,Color.B);
                            Power = Peak * Patch.SampleArea;
                            if (Power >= 1.e-8f)
                            {
                                Color /= Peak;
                                Color.A = 1.f;
                            }
                            else
                            {
                                Power = 0.0f;
                            }
                        }
                        Samples.Add({Color, Power});
                        TotalPower += Power;
                        if (bCanCombineFaces && Power > 0.0f)
                        {
                            if (Patch.Width <= 0.0f)
                            {
                                bCanCombineFaces = false;
                            }
                            else if (FirstFaceNormal.IsNearlyZero())
                            {
                                FirstFaceNormal = Patch.Normal;
                            }
                            else if (!Patch.Normal.Equals(FirstFaceNormal))
                            {
                                bHasDifferentFaces = true;
                            }
                        }
                    }
                    const bool bCombineCovered = bMegaLights && bCoveredEmitter;
                    if (TotalPower > 0.0f && (bCombineCovered || (bCanCombineFaces && bHasDifferentFaces)))
                    {
                        FLinearColor Combined = FLinearColor::Black;
                        for (const auto& Sample : Samples)
                        {
                            Combined += Sample.Color * (Sample.Power / TotalPower);
                        }
                        Combined.A = 1.0f;
                        const int8 Face = bCombineCovered
                            ? int8(FMath::CountTrailingZeros(uint32(Source.Flags & FaceMask)))
                            : CenterSource;
                        Offer(Face, 1.0, 1.0f, Combined);
                        continue;
                    }
                    // Partition the block's lumens before budget selection. Losing a slot cannot brighten its siblings.
                    for (int32 I = 0; I < Samples.Num(); ++I)
                    {
                        if (Samples[I].Power <= 0.0f) continue;
                        const float Share = Samples[I].Power / TotalPower;
                        Offer(6 + I, 1.0 / FMath::Max(0.01f, 4.0f * Share), Share, Samples[I].Color);
                    }
                    continue;
                }
                if (Source.Flags == 0 || (!Source.bLava && !bMegaLights && !(Source.Flags & CoveredFace) &&
                    FMath::CountBits(uint32(Source.Flags & FaceMask)) > 1))
                {
                    Offer(CenterSource, 1.0, 1.0f);
                    continue;
                }
                const float Share = 1.0f / float(FMath::CountBits(uint32(Source.Flags & FaceMask)));
                double Priority = 1.0;
                for (int8 Face : {1, 2, 3, 4, 5, 0})
                {
                    if (Source.Flags & (1u << Face))
                    {
                        Offer(Face, Priority, Share);
                        Priority = 1.65;
                    }
                }
            }
        };
        for (const auto& Pair : SectionLights)
            RankTile(FVector(Pair.Key) * 16.0 + FVector(8.0), Pair.Value,
                MergeMode ? SectionLightRects.Find(Pair.Key) : nullptr);
        if (LavaLighting && !LavaLighting->IsEmpty())
        {
            LavaLighting->GatherProxyCandidates(
                CameraPositionMC, CameraForwardMC, HalfConeRad, TurnAlpha, bScreenImportance, BaseHysteresis,
                Range, bMegaLights, BridgeQuality::LumenGiEnabled(),
                bMergeLakeTops, BaseLumens, LightingLod, &GlassLighting,
                [&](const FIntVector& Key)
                {
                    const FActiveBlockLight* Active = ActivePointLights.Find(Key);
                    return Active && Active->bSelected;
                },
                LavaCandidates);
            for (int32 I = 0; I < LavaCandidates.Num(); ++I)
            {
                const FLavaProxyDescriptor& Lava = LavaCandidates[I];
                const FCandidate Candidate{nullptr, Lava.Key, Lava.PriorityScore, int8(Lava.GeometricFace),
                    Lava.Color, 1.0f, nullptr, Lava.bRequiresShadow, false, false, I};
                if (Candidates.Num() < Budget)
                {
                    Candidates.HeapPush(Candidate, Worse);
                }
                else if (Better(Candidate, Candidates.HeapTop()))
                {
                    Candidates.HeapPopDiscard(Worse, EAllowShrinking::No);
                    Candidates.HeapPush(Candidate, Worse);
                }
            }
        }
    }
    bNearbyFixture = false;
    ActiveMergedLavaLightCount = 0;
    Candidates.Sort(Better);
    if (LightingLod) LightingLod->SetNearDemand(Budget, Candidates.Num());
    const int32 NearBudget = FMath::Max(0, Budget - (LightingLod ? LightingLod->ActiveClusterCount() : 0));

    int32 ShadowLights = 0;
    for (auto& Pair : ActivePointLights)
    {
        FActiveBlockLight& Active = Pair.Value;
        ShadowLights += PointLightPool[Active.Slot]->CastShadows || Active.AlternateSlot != INDEX_NONE;
        Active.bSelected = false;
        Active.bKeepShadowBlend = false;
        if (HandoffRetireKeys.Contains(Pair.Key)) Active.bHandoffPriority = true;
    }

    // Main lights have first claim on the budget. Retiring main lights keep their slots until dark.
    const int32 Spare = FMath::Max(0, NearBudget - Candidates.Num());
    // Ordinary shadow budgets and clear-window reflections also keep the
    // view extension alive. Only transmission proxies can conflict with a fade.
    const int32 BlendLimit = bMegaLights || GlassLighting.NeedsTransmissionUpdate() ? 0 : FMath::Min(Spare, FallbackShadowBlends);
    int32 ReservedBlends = 0;
    int32 AdmissionsLeft = bMegaLights ? 16 : 8;
    int32 BlendStartsLeft = 1;

    const auto Acquire = [&](ELightProxyKind Kind, bool bShadows, bool& bRegister) -> int32
    {
        bRegister = false;
        TArray<int32>& Free = Kind == ELightProxyKind::Rect
            ? FreeFaceLights : (Kind == ELightProxyKind::ProfiledPoint ? FreeProfiledLights : FreePointLights);
        if (!Free.IsEmpty())
        {
            const int32 Slot = Free.Pop(EAllowShrinking::No);
            ULocalLightComponent* Light = PointLightPool[Slot];
            Light->SetIntensity(0.0f);
            Light->SetCastShadows(bShadows);
            return Slot;
        }
        ULocalLightComponent* Light;
        if (Kind == ELightProxyKind::Rect)
        {
            auto* RectLight = NewObject<URectLightComponent>(&Input.ResourceOwner);
            RectLight->SetBarnDoorAngle(88.0f);
            RectLight->SetBarnDoorLength(0.1f);
            // Stop just before the emitting surface. The ray still crosses the neighboring trapdoor.
            RectLight->bOverrideRayEndBias = true;
            RectLight->RayEndBias = 1.0f;
            Light = RectLight;
        }
        else
        {
            Light = NewObject<UPointLightComponent>(&Input.ResourceOwner);
        }
        Light->SetupAttachment(Input.ResourceOwner.GetRootComponent());
        Light->SetMobility(EComponentMobility::Movable);
        Light->SetIntensityUnits(ELightUnits::Lumens);
        Light->SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
        Light->MegaLightsShadowMethod = EMegaLightsShadowMethod::RayTracing;
        Light->SetIntensity(0.0f);
        Light->SetCastShadows(bShadows);
        bRegister = true;
        return PointLightPool.Add(Light);
    };

    for (int32 Rank = 0; Rank < Candidates.Num(); ++Rank)
    {
        const FCandidate& Candidate = Candidates[Rank];
        const bool bLavaProxy = Candidate.LavaIndex != INDEX_NONE;
        const FLavaProxyDescriptor* LavaDesc = bLavaProxy ? &LavaCandidates[Candidate.LavaIndex] : nullptr;
        const auto* SourcePtr = Candidate.Source;
        const int8 Face = Candidate.Face;
        const BridgeWire::FEmitterPatch* Patch = (!bLavaProxy && Face >= FaceCount) ? &SourcePtr->Patches[Face - FaceCount] : nullptr;
        const bool bSculkGlow = Candidate.bSculkGlow;
        const bool bFaceLight = bLavaProxy || (!bSculkGlow && (Patch ? Patch->Width > 0 : Face != CenterSource));
        const bool bCovered = !bLavaProxy && bMegaLights && bFaceLight && (SourcePtr->Flags & CoveredFace);
        // A centered wick can share a block with independently emissive cake surfaces.
        const bool bCentered = !bLavaProxy && Patch && Patch->IsCenteredPoint();
        const bool bSmallIes = !bLavaProxy && Patch && !bFaceLight && FMath::Abs(Patch->Normal.Y) < 0.01f && SmallEmitterIesProfile != nullptr;
        const ELightProxyKind Kind = bSmallIes ? ELightProxyKind::ProfiledPoint :
            (bFaceLight ? ELightProxyKind::Rect : ELightProxyKind::Point);

        const bool bEligible = bMegaLights || Rank < FallbackShadowLights;
        const auto* RectProxy = Candidate.Rect;
        const FVector SourceCenter = bLavaProxy ? LavaDesc->CenterMC : (RectProxy ? RectProxy->Center : FVector(SourcePtr->Block) + FVector(0.5));
        const double Distance = FVector::Dist(SourceCenter, CameraPositionMC);
        bNearbyFixture |= bCentered && Distance <= 16.0;
        const float DesiredShadow = bEligible ? (bLod ? 1.0f : LocalShadowWeight(Distance, LocalShadowRange)) : 0.0f;
        const bool bShadowOnly = Candidate.bRequiresShadow || bMegaLights || bCentered || (!bLavaProxy && bLod && (SourcePtr->Flags & CoveredFace));
        FActiveBlockLight* Active = ActivePointLights.Find(Candidate.Key);
        // Keep one shadow caster through the range fade. An unshadowed copy can illuminate a sealed room.
        if (bShadowOnly && (DesiredShadow <= 0 || (!Active && !bMegaLights && ShadowLights >= FallbackShadowLights)))
        {
            continue;
        }
        bool bRegister = false;
        if (Active && LightKindOf(PointLightPool[Active->Slot]) != Kind)
        {
            // A different face representation must wait for the previous contribution to fade.
            continue;
        }
        if (!Active)
        {
            if (ActivePointLights.Num() + ActiveShadowBlends >= NearBudget) continue;
            if (!Candidate.bHandoff)
            {
                if (AdmissionsLeft <= 0)
                {
                    NextPointLightUpdate = Now + MinBlockLightSelectionInterval;
                    continue;
                }
                --AdmissionsLeft;
            }
            const bool bShadows = bShadowOnly || (DesiredShadow >= 0.5f && ShadowLights < FallbackShadowLights);
            const int32 Slot = Acquire(Kind, bShadows, bRegister);
            if (Slot == INDEX_NONE) continue;
            ShadowLights += bShadows;
            Active = &ActivePointLights.Add(Candidate.Key);
            Active->Slot = Slot;
            Active->Block = bLavaProxy ? LavaDesc->AnchorBlock : SourcePtr->Block;
            Active->CenterMC = SourceCenter;
            Active->ShadowMix = bShadows ? 1.0f : 0.0f;
            Active->bHandoffPriority = Candidate.bHandoff;
        }
        else if (Candidate.bHandoff)
        {
            Active->bHandoffPriority = true;
        }
        Active->bSelected = true;
        Active->CenterMC = SourceCenter;
        if (bLavaProxy && LavaDesc->SourceCount > 1) ++ActiveMergedLavaLightCount;
        Active->MergedSourceCount = bLavaProxy ? LavaDesc->SourceCount : (RectProxy ? RectProxy->Count : 1);
        const bool bHorizontal = bLavaProxy ? (LavaDesc->GeometricFace == 1) : (RectProxy && RectProxy->GeometricFace == 1);
        Active->MergedWidthX = bLavaProxy ? (bHorizontal ? FMath::RoundToInt(LavaDesc->WidthBlocks) : 0)
            : (bHorizontal ? FMath::RoundToInt(RectProxy->Width + 1.0f - FaceRectSizeBlocks) : 0);
        Active->MergedWidthZ = bLavaProxy ? (bHorizontal ? FMath::RoundToInt(LavaDesc->HeightBlocks) : 0)
            : (bHorizontal ? FMath::RoundToInt(RectProxy->Height + 1.0f - FaceRectSizeBlocks) : 0);
        Active->bShadowEligible = bEligible;

        ULocalLightComponent* Main = PointLightPool[Active->Slot];
        bool bRegisterAlternate = false;
        if (bMegaLights || Candidate.bRequiresShadow)
        {
            // A quality change can bring in a pair or an unshadowed proxy from the fallback path.
            if (Active->AlternateSlot != INDEX_NONE)
            {
                if (!Main->CastShadows)
                {
                    Swap(Active->Slot, Active->AlternateSlot);
                    Main = PointLightPool[Active->Slot];
                }
                RecyclePointLight(Active->AlternateSlot, GlassLighting);
                Active->AlternateSlot = INDEX_NONE;
                --ActiveShadowBlends;
            }
            if (!Main->CastShadows) Main->SetCastShadows(true);
            Active->ShadowMix = 1.0f;
        }
        // The same distance/energy rank that selected the visible sources gives them first
        // claim on the shadow slots. Revoke a lower-ranked pair through its complementary fade.
        else if (!bShadowOnly && ReservedBlends < BlendLimit &&
            !FMath::IsNearlyEqual(DesiredShadow, Main->CastShadows ? 1.0f : 0.0f) &&
            (Active->AlternateSlot != INDEX_NONE || Main->CastShadows || ShadowLights < FallbackShadowLights))
        {
            ++ReservedBlends;
            if (Active->AlternateSlot == INDEX_NONE && BlendStartsLeft > 0 &&
                ActivePointLights.Num() + ActiveShadowBlends < NearBudget && ActiveShadowBlends < BlendLimit)
            {
                Active->AlternateSlot = Acquire(Kind, !Main->CastShadows, bRegisterAlternate);
                if (Active->AlternateSlot != INDEX_NONE)
                {
                    --BlendStartsLeft;
                    ++ActiveShadowBlends;
                    ShadowLights += !Main->CastShadows;
                }
            }
            Active->bKeepShadowBlend = Active->AlternateSlot != INDEX_NONE;
        }

        const uint8 RawLevel = bLavaProxy ? LavaDesc->Level : SourcePtr->Level;
        const float Level = RawLevel / 15.0f;
        const float RadiusCm = bSculkGlow ? 14.f : bFaceLight ? 0.0f : Patch
            ? FMath::Clamp(Patch->Height * float(BridgeWire::BlockSize), 2.0f, bCentered ? 10.0f : 4.0f)
            : 2.0f + Level;
        const float MaxRectSize = bCovered ? CoveredRectSizeBlocks : FaceRectSizeBlocks;
        const float WidthBlocks = bLavaProxy ? LavaDesc->WidthBlocks : (RectProxy ? RectProxy->Width : Patch ? FMath::Min(Patch->Width, MaxRectSize) : MaxRectSize);
        const float HeightBlocks = bLavaProxy ? LavaDesc->HeightBlocks : (RectProxy ? RectProxy->Height : Patch ? FMath::Min(Patch->Height, MaxRectSize) : MaxRectSize);
        FVector Center(0.5, 0.72, 0.5);
        FVector Extent(RadiusCm / BridgeWire::BlockSize);
        FVector Normal = FVector::ZeroVector;
        FRotator Rotation = FRotator::ZeroRotator;
        if (bLavaProxy)
        {
            Normal = LavaDesc->NormalMC;
            Rotation = FRotationMatrix::MakeFromXY(
                BridgeWire::ToUnreal(Normal.X, Normal.Y, Normal.Z),
                BridgeWire::ToUnreal(LavaDesc->AxisUMC.X, LavaDesc->AxisUMC.Y, LavaDesc->AxisUMC.Z)).Rotator();
        }
        else if (RectProxy)
        {
            Normal = FVector(FaceNormals[RectProxy->GeometricFace]);
            const FVector Axis = RectProxy->WidthAxis;
            Rotation = FRotationMatrix::MakeFromXY(BridgeWire::ToUnreal(Normal.X, Normal.Y, Normal.Z),
                BridgeWire::ToUnreal(Axis.X, Axis.Y, Axis.Z)).Rotator();
        }
        else if (Patch)
        {
            Normal = FVector(Patch->Normal).GetSafeNormal();
            Center = FVector(Patch->Center);
            if (!bCentered) Center += Normal * SurfaceOffsetBlocks;
            const FMatrix Basis = FRotationMatrix::MakeFromXY(
                BridgeWire::ToUnreal(Patch->Normal.X, Patch->Normal.Y, Patch->Normal.Z),
                BridgeWire::ToUnreal(Patch->WidthAxis.X, Patch->WidthAxis.Y, Patch->WidthAxis.Z));
            Rotation = bSmallIes ? BridgeWire::ToUnreal(Patch->Normal.X, -1.65, Patch->Normal.Z).Rotation()
                : Basis.Rotator();
            if (bFaceLight)
            {
                const FVector WorldExtent = Basis.GetUnitAxis(EAxis::Y).GetAbs() * (0.5 * WidthBlocks) +
                    Basis.GetUnitAxis(EAxis::Z).GetAbs() * (0.5 * HeightBlocks);
                Extent = FVector(WorldExtent.Y, WorldExtent.Z, WorldExtent.X);
            }
        }
        else if (bFaceLight)
        {
            Normal = FVector(FaceNormals[Face]);
            // A flush trapdoor has no air gap. Recess the virtual source behind the host face;
            // the per-light ray end bias clears that face while the ray still crosses the grate.
            Center = FVector(0.5) + Normal * (0.5 + (bCovered ? -CoveredSourceDepthBlocks : SurfaceOffsetBlocks));
            Extent = (FVector(1.0) - Normal.GetAbs()) * (0.5 * MaxRectSize);
            Rotation = BridgeWire::ToUnreal(FaceNormals[Face]).Rotation();
        }
        // Limit the entire source, including rotated rect corners and point-light spheres.
        const FVector Margin = Extent + FVector(SourceInsetBlocks);
        FVector Min = Margin;
        FVector Max = FVector(1.0) - Margin;
        if (bFaceLight && !bMegaLights)
        {
            // Raster shadow maps cannot use the ray end bias. Allow a 0.5 cm separation from the surface.
            const FVector Outset = Normal * (SurfaceOffsetBlocks + SourceInsetBlocks);
            Min += Outset.ComponentMin(FVector::ZeroVector);
            Max += Outset.ComponentMax(FVector::ZeroVector);
        }
        const FVector Position = bLavaProxy ? LavaDesc->CenterMC
            : (bSculkGlow ? SourceCenter + FVector(FaceNormals[Face]) * 0.70
            : (RectProxy ? RectProxy->Center + Normal * (bMegaLights ? -SourceInsetBlocks : SurfaceOffsetBlocks)
            : FVector(SourcePtr->Block) + Center.BoundToBox(Min, Max)));
        const FVector Location = BridgeWire::ToUnreal(Position.X, Position.Y, Position.Z) * BridgeWire::BlockSize;
        Active->TargetIntensity = (bLavaProxy ? LavaDesc->TargetLumens
            : (BaseLumens * FMath::Pow(Level, 1.25f) * Candidate.FluxShare * (bSculkGlow ? .35f : 1.f))) *
            (bShadowOnly ? DesiredShadow : 1.0f);
        if (Active->Admission == 0.0f) Active->BaseIntensity = Active->TargetIntensity;
        const FLinearColor Color = bLavaProxy ? LavaDesc->Color
            : (SourcePtr->bMaterial ? Candidate.Color : FLinearColor::FromSRGBColor(SourcePtr->Color));

        const auto Configure = [&](ULocalLightComponent& Light, bool bNew)
        {
            if (!Light.GetRelativeLocation().Equals(Location, 0.02)) Light.SetRelativeLocation(Location);
            if (!Light.GetRelativeRotation().Equals(Rotation, 0.05)) Light.SetRelativeRotation(Rotation);
            if (auto* Rect = Cast<URectLightComponent>(&Light))
            {
                const float QuantizedWidthCm = FMath::RoundToFloat(WidthBlocks * BridgeWire::BlockSize * 4.0f) * 0.25f;
                const float QuantizedHeightCm = FMath::RoundToFloat(HeightBlocks * BridgeWire::BlockSize * 4.0f) * 0.25f;
                Rect->SetSourceWidth(QuantizedWidthCm);
                Rect->SetSourceHeight(QuantizedHeightCm);
#if VOXGLINT_NATIVE_LIGHTS
                const float RawDistributedCm = bLavaProxy ? LavaDesc->DistributedRadiusCm
                    : (RectProxy ? FaceLightRangeBlocks(RawLevel) * BridgeWire::BlockSize : 0.0f);
                const float QuantizedDistributedCm = FMath::RoundToFloat(RawDistributedCm * 2.0f) * 0.5f;
                Rect->SetDistributedSourceAttenuationRadius(QuantizedDistributedCm);
#endif
                Rect->SetBarnDoorAngle(bCovered ? 55.0f : 88.0f);
                Rect->SetBarnDoorLength(bCovered ? 24.0f : 0.1f);
                const float EndBias = bCovered ? CoveredRayEndBiasCm : 1.0f;
                if (Rect->RayEndBias != EndBias)
                {
                    Rect->RayEndBias = EndBias;
                    Rect->MarkRenderStateDirty();
                }
            }
            else if (auto* PointLight = Cast<UPointLightComponent>(&Light))
            {
                if (Kind == ELightProxyKind::ProfiledPoint)
                {
                    PointLight->SetIESTexture(SmallEmitterIesProfile);
                }
                PointLight->SetSourceRadius(FMath::RoundToFloat(RadiusCm * 4.0f) * 0.25f);
            }
            // BridgeQuality disables MegaLights screen traces, so the hardware path can sample
            // centered emitters without hitting raster-only housings or tracing each light separately.
            const bool bAllowMegaLights = bMegaLights || !bCentered;
            if (Light.bAllowMegaLights != bAllowMegaLights)
            {
                Light.bAllowMegaLights = bAllowMegaLights;
                Light.MarkRenderStateDirty();
            }
            Light.SetCastRaytracedShadows(bCentered && !bMegaLights && BridgeQuality::HardwareLighting()
                ? ECastRayTracedShadow::Enabled : ECastRayTracedShadow::Disabled);
            const float QuantizedScattering = FMath::RoundToFloat((bLavaProxy ? LavaDesc->VolumetricScatteringIntensity
                : (bCentered || bSculkGlow ? 0.0f : 0.65f)) * 1000.0f) * 0.001f;
            Light.SetVolumetricScatteringIntensity(QuantizedScattering);
            Light.SetLightColor(Color);
            const float AttenuationRadius = bLavaProxy ? LavaDesc->AttenuationRadiusCm
                : (bSculkGlow ? (RawLevel + 1.f) * BridgeWire::BlockSize : bCentered ? 480.0f + 1220.0f * Level :
                    bCovered ? 200.0f + 630.0f * Level : bFaceLight ? 240.0f + 810.0f * Level : 320.0f + 960.0f * Level);
            const float CullingMargin = (!bLavaProxy && RectProxy) ? 0.5f * FVector2f(WidthBlocks, HeightBlocks).Size() * BridgeWire::BlockSize : 0.0f;
            const float Radius = FMath::RoundToFloat((AttenuationRadius + CullingMargin) * 2.0f) * 0.5f;
            if (!FMath::IsNearlyEqual(Light.AttenuationRadius, Radius, 0.24f))
            {
                Light.SetAttenuationRadius(Radius);
                // UE's unshadowed fast path only updates the proxy. GPU Scene also
                // needs a light change command when a pooled light changes radius.
                if (!bNew && !Light.CastShadows) Light.MarkRenderStateDirty();
            }
            Light.SetIndirectLightingIntensity(bLavaProxy ? LavaDesc->IndirectLightingIntensity : 1.f);
            const bool bSurfaceProxy = bFaceLight || (!Patch && SourcePtr->bMaterial);
            Light.SetSpecularScale(bLavaProxy ? LavaDesc->SpecularScale :
                bSurfaceProxy ? FaceSpecularScale : Specular.Scale(bSculkGlow ? .10f : bCentered ? .04f : 1.f));
            if (bNew) Light.RegisterComponent();
#if VOXGLINT_NATIVE_LIGHTS
            if (!Light.IsVisible()) Light.SetVisibility(true);
#else
            Light.SetVisibility(!GlassLighting.Replaces(Light));
#endif
        };
        Configure(*Main, bRegister);
        if (Active->AlternateSlot != INDEX_NONE)
        {
            Configure(*PointLightPool[Active->AlternateSlot], bRegisterAlternate);
        }
        UE_CLOG(bTrace && bRegister, LogMinecraftBridgeEnvironment, VeryVerbose,
            TEXT("Point light scene=%u block=%s face=%d kind=%u position=%s flux=%.2f lm radius=%.2f cm shadow=%d scattering=%.2f. attenuation=%.2f width=%.2f height=%.2f covered=%d direction=%s"),
            SceneSerial, *(bLavaProxy ? LavaDesc->AnchorBlock : SourcePtr->Block).ToString(), int32(Face), uint32(Kind), *Location.ToString(), Active->TargetIntensity,
            RadiusCm, int32(Main->CastShadows), Main->VolumetricScatteringIntensity, Main->AttenuationRadius,
            WidthBlocks * BridgeWire::BlockSize, HeightBlocks * BridgeWire::BlockSize, bCovered, *Normal.ToString());
    }
}

void FBridgeNearLighting::TickFades(float DeltaSeconds, const FVector& CameraPositionMC,
    const FBridgeLightingLod* LightingLod, FBridgeGlassLighting& GlassLighting)
{
    if (ActivePointLights.IsEmpty()) return;
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftFadePointLights);
    const int32 LocalShadowRange = BridgeQuality::HighVisualLocalShadowRange();
    const bool bMegaLights = BridgeQuality::MegaLights();
    int32 FadeStarts = bMegaLights ? 12 : 8;
    int32 SceneChangesLeft = bMegaLights ? 12 : 8;
    int32 IntensityWrites = bMegaLights ? 80 : 24;
    int32 HandoffChangesLeft = 132;
    const float FadeDelta = FMath::Min(DeltaSeconds, 0.050f);
    const float Step = FadeDelta / BlockLightFadeSeconds;
    const float NearDistance = LightingLod && LightingLod->IsEnabled() ? LightingLod->NearDistance() : 0.0f;
    const bool bCameraMoved = CameraPositionMC != LastLightFadePosition || NearDistance != LastLightFadeNearDistance;
    LastLightFadePosition = CameraPositionMC;
    LastLightFadeNearDistance = NearDistance;
    const auto NeedsIntensity = [](float Before, float After)
    {
        return Before != After && (Before == 0.0f || After == 0.0f ||
            FMath::Abs(Before - After) > FMath::Max(MinBlockLightIntensity, 0.006f * FMath::Max(Before, After)));
    };
    const auto ApplyIntensity = [&](ULocalLightComponent& Light, float Intensity)
    {
        Light.SetIntensity(Intensity);
#if !VOXGLINT_NATIVE_LIGHTS
        GlassLighting.UpdateLocalIntensity(Light);
#endif
    };
    TArray<FIntVector, TInlineAllocator<12>> Retired;
    const auto Update = [&](const FIntVector& Key, FActiveBlockLight& Active)
    {
        if (!bCameraMoved && !Active.bFadePending && Active.bSelected && Active.bFadeSelected &&
            Active.Admission == 1.0f && Active.BaseIntensity == Active.TargetIntensity && Active.AlternateSlot == INDEX_NONE)
        {
            return true;
        }
        const bool bChangeFade = Active.bSelected != Active.bFadeSelected;
        const bool bHandoffBypass = Active.bHandoffPriority && HandoffChangesLeft > 0;
        if (bChangeFade && FadeStarts <= 0 && !bHandoffBypass)
        {
            Active.bFadePending = true;
            return false;
        }
        const float Admission = FMath::Clamp(Active.Admission + (Active.bSelected ? Step : -Step), 0.0f, 1.0f);
        const float Base = FMath::FInterpTo(Active.BaseIntensity, Active.TargetIntensity, FadeDelta, 15.0f);
        const double DistanceSq = FVector::DistSquared(Active.CenterMC, CameraPositionMC);
        const double GlowStart = NearDistance > 0.0f ? double(NearDistance - 8.0f) : 60.0;
        const double GlowEnd = NearDistance > 0.0f ? double(NearDistance) : BlockLightDistance;
        const float Radial = DistanceSq <= FMath::Square(GlowStart) ? 1.0f :
            float(1.0 - FMath::SmoothStep(GlowStart, GlowEnd, FMath::Sqrt(DistanceSq)));
        const float Intensity = Base * FMath::SmoothStep(0.0f, 1.0f, Admission) * Radial;
        ULocalLightComponent& Main = *PointLightPool[Active.Slot];
        ULocalLightComponent* Alternate = Active.AlternateSlot == INDEX_NONE ? nullptr :
            PointLightPool[Active.AlternateSlot].Get();
        float Mix = Active.ShadowMix;
        float MainWeight = 1.0f;
        bool bFinishBlend = false;
        if (Alternate)
        {
            const float Target = Active.bKeepShadowBlend && Active.bShadowEligible
                ? (NearDistance > 0.0f ? 1.0f : LocalShadowWeight(FMath::Sqrt(DistanceSq), LocalShadowRange))
                : (Main.CastShadows ? 1.0f : 0.0f);
            Mix = FMath::FInterpConstantTo(Mix, Target, FadeDelta, 5.0f);
            MainWeight = Main.CastShadows ? Mix : 1.0f - Mix;
            bFinishBlend = Mix == Target && (MainWeight == 0.0f || MainWeight == 1.0f);
        }
        const float MainLevel = MainWeight * Intensity;
        const float AlternateLevel = (1.0f - MainWeight) * Intensity;
        const float MainGoal = MainLevel >= MinBlockLightIntensity ? MainLevel : 0.0f;
        const float AlternateGoal = AlternateLevel >= MinBlockLightIntensity ? AlternateLevel : 0.0f;
        const bool bWriteMain = NeedsIntensity(Main.Intensity, MainGoal);
        const bool bWriteAlternate = Alternate && NeedsIntensity(Alternate->Intensity, AlternateGoal);
        const bool bRetire = !Active.bSelected && Admission <= 0.0f;
        const int32 Writes = int32(bWriteMain) + int32(bWriteAlternate);
        // Crossing zero adds/removes the scene proxy in UE. Budget that separately
        // from the fast path for an already active light's brightness.
        const int32 SceneChanges = int32(bWriteMain && (Main.Intensity == 0.0f || MainGoal == 0.0f)) +
            int32(bWriteAlternate && (Alternate->Intensity == 0.0f || AlternateGoal == 0.0f));
        const int32 Changes = FMath::Max(SceneChanges, int32(bRetire || bFinishBlend));
        if (!bHandoffBypass && (Writes > IntensityWrites || Changes > SceneChangesLeft))
        {
            Active.bFadePending = true;
            return false;
        }
        if (bHandoffBypass)
        {
            HandoffChangesLeft -= FMath::Max(int32(bChangeFade), Changes);
            if (Admission == (Active.bSelected ? 1.0f : 0.0f)) Active.bHandoffPriority = false;
        }
        else
        {
            IntensityWrites -= Writes;
            SceneChangesLeft -= Changes;
            FadeStarts -= int32(bChangeFade);
        }
        Active.bFadeSelected = Active.bSelected;
        Active.bFadePending = false;
        Active.Admission = Admission;
        Active.BaseIntensity = Base;
        Active.ShadowMix = Mix;
        if (bWriteMain) ApplyIntensity(Main, MainGoal);
        if (bWriteAlternate) ApplyIntensity(*Alternate, AlternateGoal);

        if (bRetire)
        {
            RecyclePointLight(Active.Slot, GlassLighting);
            Retired.Add(Key);
        }
        if (Alternate && (bRetire || bFinishBlend))
        {
            if (!bRetire && MainWeight == 0.0f) Swap(Active.Slot, Active.AlternateSlot);
            RecyclePointLight(Active.AlternateSlot, GlassLighting);
            Active.AlternateSlot = INDEX_NONE;
            --ActiveShadowBlends;
        }
        return true;
    };

    // Give the first deferred proxy priority next frame. Leave its interpolation at
    // the last applied value so a backlog cannot turn into an intensity jump.
    const int32 Count = ActivePointLights.Num();
    const int32 First = PointLightFadeStart % Count;
    TOptional<FIntVector> Next;
    for (int32 Pass = 0; Pass < (First == 0 ? 1 : 2); ++Pass)
    {
        int32 Index = 0;
        for (auto& Pair : ActivePointLights)
        {
            const int32 Current = Index++;
            if (Pass == 0 && Current < First) continue;
            if (Pass == 1 && Current >= First) break;
            if (!Update(Pair.Key, Pair.Value) && !Next.IsSet())
            {
                Next = Pair.Key;
            }
        }
    }
    for (const FIntVector& Key : Retired) ActivePointLights.Remove(Key);
    PointLightFadeStart = 0;
    if (Next.IsSet())
    {
        for (const auto& Pair : ActivePointLights)
        {
            if (Pair.Key == Next.GetValue()) break;
            ++PointLightFadeStart;
        }
    }
}

void FBridgeNearLighting::ResetActive(FBridgeGlassLighting& GlassLighting)
{
    for (const auto& Pair : ActivePointLights)
    {
        RecyclePointLight(Pair.Value.Slot, GlassLighting);
        if (Pair.Value.AlternateSlot != INDEX_NONE) RecyclePointLight(Pair.Value.AlternateSlot, GlassLighting);
    }
    ActivePointLights.Reset();
    ActiveShadowBlends = 0;
    PointLightFadeStart = 0;
    LastPointLightForwardMC = FVector::ZeroVector;
    LastPointLightUpdate = 0.0;
    NextPointLightUpdate = 0.0;
}

bool FBridgeNearLighting::HasAdmittedLightNear(const FVector& Eye, double RadiusSq) const
{
    for (const auto& Pair : ActivePointLights)
    {
        const FVector Offset = Pair.Value.CenterMC - Eye;
        if (Pair.Value.Admission > 0.01f && Offset.SizeSquared() < RadiusSq) return true;
    }
    return false;
}

void FBridgeNearLighting::GatherWaterLights(FBridgeWaterSunInputs& Sun) const
{
    struct FCandidate { FBridgeWaterLocalLight Optical; float Distance; };
    TArray<FCandidate, TInlineAllocator<4>> Nearby;
    for (const auto& Pair : ActivePointLights)
    {
        const ULocalLightComponent* Light = PointLightPool[Pair.Value.Slot];
        const FVector Location = Light->GetComponentLocation();
        const float Squared = FVector::DistSquared(Location, Sun.Eye);
        if (Squared >= FMath::Square(FMath::Min(1400.0f, Light->AttenuationRadius)) ||
            (Nearby.Num() == 4 && Squared >= Nearby.Last().Distance)) continue;
        const FLinearColor Color = Light->GetLightColor();
        const float Power = FMath::Min(240.0f, Light->Intensity * 0.45f);
        Nearby.Add({{Location, FVector3f(Color.R, Color.G, Color.B) * Power,
            Light->AttenuationRadius * 0.01f}, Squared});
        Nearby.Sort([](const FCandidate& A, const FCandidate& B) { return A.Distance < B.Distance; });
        if (Nearby.Num() > 4) Nearby.Pop(EAllowShrinking::No);
    }
    for (const FCandidate& Candidate : Nearby) Sun.LocalLights.Add(Candidate.Optical);
}

void FBridgeNearLighting::VisitCoverage(FBridgeLightingLod::FNearVisitor Visit) const
{
    for (const auto& Pair : ActivePointLights)
    {
        const auto& Near = Pair.Value;
        float Intensity = PointLightPool[Near.Slot]->Intensity;
        if (Near.AlternateSlot != INDEX_NONE) Intensity += PointLightPool[Near.AlternateSlot]->Intensity;
        Visit({Near.Block, Near.MergedWidthX, Near.MergedWidthZ, Intensity});
    }
}

void FBridgeNearLighting::UpdateGlassLighting(FBridgeGlassLighting& Glass, AActor& Owner,
    const FVector& Eye, UDirectionalLightComponent& Sun, const USkyAtmosphereComponent* Atmosphere,
    bool bHardwareLighting) const
{
#if !VOXGLINT_NATIVE_LIGHTS
    TArray<ULocalLightComponent*, TInlineAllocator<64>> Lights;
    Lights.Reserve(ActivePointLights.Num());
    for (const auto& Pair : ActivePointLights)
    {
        Lights.Add(PointLightPool[Pair.Value.Slot]);
    }
    Glass.Update(Owner, Eye, Sun, Atmosphere, Lights, PointLightRevision, bHardwareLighting);
#endif
}

void FBridgeNearLighting::TraceBreakdown(const FVector& CamPos, const FVector& CamFwd, int32 LodClusters, bool bMegaLights) const
{
    int32 RectCount = 0, PointCount = 0, ProfiledCount = 0, ShadowCount = 0, VisibleCount = 0, BehindCount = 0;
    float SumRadius = 0.0f, MaxRadius = 0.0f;
    int32 MergedRects = 0, MergedSources = 0;
    TSet<FIntVector> UniqueBlocks;
    for (const auto& Pair : ActivePointLights)
    {
        UniqueBlocks.Add(Pair.Value.Block);
        const ULocalLightComponent* Light = PointLightPool[Pair.Value.Slot];
        if (!Light) continue;
        const bool bVis = Light->IsVisible() && Light->Intensity > 0.0f;
        if (bVis) ++VisibleCount;
        if (bVis && Pair.Value.MergedSourceCount > 1)
        {
            ++MergedRects;
            MergedSources += Pair.Value.MergedSourceCount;
        }
        if (bVis && Light->CastShadows) ++ShadowCount;
        if (Light->IsA<URectLightComponent>()) ++RectCount;
        else if (Light->IESTexture != nullptr) ++ProfiledCount;
        else ++PointCount;
        SumRadius += Light->AttenuationRadius;
        MaxRadius = FMath::Max(MaxRadius, Light->AttenuationRadius);
        if (bVis && FVector::DotProduct(Light->GetComponentLocation() - CamPos, CamFwd) < -Light->AttenuationRadius)
        {
            ++BehindCount;
        }
    }
    const int32 PoolTotal = ActivePointLights.Num();
    UE_LOG(LogMinecraftBridgeEnvironment, Display,
        TEXT("PointLightBreakdown active=%d uniqueBlocks=%d visible=%d shadows=%d rect=%d point=%d profiled=%d behindCam=%d avgRadiusCm=%.0f maxRadiusCm=%.0f lodClusters=%d megaLights=%d mergedRects=%d mergedSources=%d"),
        PoolTotal, UniqueBlocks.Num(), VisibleCount, ShadowCount, RectCount, PointCount, ProfiledCount, BehindCount,
        PoolTotal > 0 ? SumRadius / float(PoolTotal) : 0.0f, MaxRadius,
        LodClusters, bMegaLights, MergedRects, MergedSources);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeNearLightStateTest, "MinecraftUEViewer.Lighting.NearState",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FBridgeNearLightStateTest::RunTest(const FString&)
{
    FBridgeNearLighting Near;
    TestEqual(TEXT("Empty active lights"), Near.ActiveCount(), 0);
    TestEqual(TEXT("Empty component storage"), Near.PoolCount(), 0);
    Near.NextPointLightUpdate = 10.0;
    Near.LastPointLightUpdate = 9.0;
    Near.RequestReselection();
    TestEqual(TEXT("Wake clears the next selection time"), Near.NextPointLightUpdate, 0.0);
    TestEqual(TEXT("Wake retains previous time throttle"), Near.LastPointLightUpdate, 9.0);
    const FIntVector Key(1, 2, 3);
    auto& Active = Near.ActivePointLights.Add(Key);
    Active.CenterMC = FVector(1, 0, 0);
    Active.Admission = 0.01f;
    TestFalse(TEXT("Admission boundary is exclusive"), Near.HasAdmittedLightNear(FVector::ZeroVector, 2.0));
    Active.Admission = 0.5f;
    TestFalse(TEXT("Radius boundary is exclusive"), Near.HasAdmittedLightNear(FVector::ZeroVector, 1.0));
    TestTrue(TEXT("Admitted light is detected inside radius"), Near.HasAdmittedLightNear(FVector::ZeroVector, 2.0));
    // Do not call ResetActive with a synthetic slot; actual pool/GC needs native fixture.
    Near.ActivePointLights.Reset();
    Near.SectionLightRects.Add(Key);
    Near.ActiveMergedLavaLightCount = 2;
    Near.ResetSectionRects();
    TestTrue(TEXT("Scene rectangle cache clears"), Near.SectionLightRects.IsEmpty());
    TestEqual(TEXT("Scene rectangle reset clears lava count"), Near.MergedLavaCount(), 0);
    FBridgeGlassLighting Glass;
    Near.NextPointLightUpdate = 11.0;
    Near.PointLightFadeStart = 3;
    Near.ActiveShadowBlends = 2;
    Near.ResetActive(Glass);
    TestEqual(TEXT("Reset clear clock"), Near.LastPointLightUpdate, 0.0);
    TestEqual(TEXT("Reset clears shadow blend counter"), Near.ShadowBlendCount(), 0);
    TestEqual(TEXT("Reset clears fade cursor"), Near.PointLightFadeStart, 0);
    return true;
}
#endif
