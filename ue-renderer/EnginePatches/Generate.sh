#!/usr/bin/env bash
# Read unmodified lines from the hash-verified, local UE 5.8.4 sources.
# Called by Apply.sh with a private staging directory as the working directory.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"

src="old/Engine/Source/Runtime/Renderer/Private/LightRendering.cpp"
{
    sed -n '1,7p' "$src"
    cat <<'CODE'
#include "ColoredTransmissionParameters.h"
#include "TextureResource.h"
CODE
    sed -n '8,965p' "$src"
    cat <<'CODE'
		SHADER_PARAMETER_STRUCT_INCLUDE(FColoredTransmissionParameters, ColoredTransmission)
CODE
    sed -n '966,2789p' "$src"
    cat <<'CODE'
    const FSphere CTInfluence = LightSceneInfo->Proxy->GetBoundingSphere();
    Out.ColoredTransmission = GetColoredTransmission(View, LightSceneInfo->Proxy->GetLightType() == LightType_Directional ? nullptr : &CTInfluence);

CODE
    sed -n '2790,3568p' "$src"
    cat <<'CODE'
    const FSphere CTInfluence(SimpleLightPosition, SimpleLight.Radius);
    Out.ColoredTransmission = GetColoredTransmission(View, &CTInfluence);

CODE
    sed -n '3569,4166p' "$src"
    cat <<'CODE'

namespace
{
    struct FTransmissionSceneData
    {
        FTextureRHIRef Texture;
        FVector Origin;
        float Unit;
        uint32 Count;
        FBox3f Bounds;
    };
    TMap<const FSceneInterface*, FTransmissionSceneData> GTransmissionScenes;
}

void SetColoredTransmission(const FSceneInterface* Scene, FTextureResource* Texture,
    FVector Origin, float UnitCm, uint32 Count, FBox3f Bounds)
{
    check(IsInRenderingThread());
    if (Texture && Texture->TextureRHI && Count && UnitCm > 0)
        GTransmissionScenes.Add(Scene, FTransmissionSceneData{Texture->TextureRHI, Origin, UnitCm, Count, Bounds});
    else
        GTransmissionScenes.Remove(Scene);
}

FColoredTransmissionParameters GetColoredTransmission(const FSceneView& View, const FSphere* Influence)
{
    FColoredTransmissionParameters Out{};
    Out.CTVolumes = GWhiteTexture->TextureRHI;
    if (const auto* Data = GTransmissionScenes.Find(View.Family->Scene))
    {
        if (Influence && Data->Bounds.ComputeSquaredDistanceToPoint(FVector3f((Influence->Center - Data->Origin) / Data->Unit)) >
            FMath::Square(Influence->W / Data->Unit)) return Out;
        Out.CTOriginScale = FVector4f(FVector3f(Data->Origin + View.ViewMatrices.GetPreViewTranslation()), 1.f / Data->Unit);
        Out.CTCount = Data->Count;
        Out.CTVolumes = Data->Texture;
        Out.CTMin = Data->Bounds.Min;
        Out.CTMax = Data->Bounds.Max;
    }
    return Out;
}
CODE
} > "new/Engine/Source/Runtime/Renderer/Private/LightRendering.cpp"

src="old/Engine/Source/Runtime/Renderer/Private/MegaLights/MegaLightsResolve.cpp"
{
    sed -n '1,3p' "$src"
    cat <<'CODE'
#include "ColoredTransmissionParameters.h"
CODE
    sed -n '4,100p' "$src"
    cat <<'CODE'
		SHADER_PARAMETER_STRUCT_INCLUDE(FColoredTransmissionParameters, ColoredTransmission)
CODE
    sed -n '101,1093p' "$src"
    cat <<'CODE'
				PassParameters->ColoredTransmission = GetColoredTransmission(View);
CODE
    sed -n '1094,1253p' "$src"
} > "new/Engine/Source/Runtime/Renderer/Private/MegaLights/MegaLightsResolve.cpp"

src="old/Engine/Shaders/Private/DeferredLightPixelShaders.usf"
{
    sed -n '1,241p' "$src"
    cat <<'CODE'
#include "ColoredTransmission.ush"

float3 CTDeferred(float3 Position, FDeferredLightData Light)
{
    [branch] if (CTCount == 0u) return 1.f;
    if (!Light.bRadialLight) return CTTrace(Position, Light.Direction, true);
    float3 Delta = Light.TranslatedWorldPosition - Position;
    if (!Light.bRectLight) return CTTrace(Position, Delta, false);

    // Four quadrature points on the clipped emitter, one native BRDF/shadow evaluation.
    FRect Area = GetRect(Delta, Light);
    float3 X = Area.Axis[0] * (Area.Extent.x * 0.5f);
    float3 Y = Area.Axis[1] * (Area.Extent.y * 0.5f);
    float3 Sum = 0.f;
    [loop] for (uint I = 0; I < 4u; ++I)
        Sum += CTTrace(Position, Area.Origin + ((I & 1u) ? X : -X) + ((I & 2u) ? Y : -Y), false);
    return 0.25f * Sum;
}

CODE
    sed -n '242,331p' "$src"
    cat <<'CODE'
		LightData.Color *= CTDeferred(DerivedParams.TranslatedWorldPosition, LightData);
CODE
    sed -n '332,431p' "$src"
    cat <<'CODE'
		LightData.Color *= CTDeferred(DerivedParams.TranslatedWorldPosition, LightData);
CODE
    sed -n '432,738p' "$src"
} > "new/Engine/Shaders/Private/DeferredLightPixelShaders.usf"

src="old/Engine/Shaders/Private/MegaLights/MegaLightsShading.usf"
{
    sed -n '1,59p' "$src"
    cat <<'CODE'
#include "MegaLightsRayTracing.ush"
#include "../ColoredTransmission.ush"
CODE
    sed -n '60,124p' "$src"
    sed -n '125s/(/(float3 Receiver, uint2 SampleBase, bool FilterLight, inout float3 WeightedRGB, /p' "$src"
    sed -n '126,145p' "$src"
    cat <<'CODE'
                    [branch] if (FilterLight)
                    {
                        uint2 Coord = SampleBase + uint2(SampleIndex % NUM_SAMPLES_PER_PIXEL_2D_X, SampleIndex / NUM_SAMPLES_PER_PIXEL_2D_X);
                        float2 UV = UnpackLightSampleRay(LightSampleRays[Coord]).UV;
                        FLightSampleTrace Ray = GetLightSampleTrace(Receiver, LocalLightIndex, UV);
                        WeightedRGB += (ShadingWeight * NumMergedSamples) * CTTrace(Receiver, Ray.Direction * min(Ray.Distance, 1.e12f), Ray.Distance > 1.e20f);
                    }
CODE
    sed -n '146,290p' "$src"
    sed -n '296,298p' "$src"
    cat <<'CODE'
						bool FilterLight = CTCount != 0u && CTIntersectsLight(LightData);
                        float3 WeightedRGB = 0.f;
CODE
    sed -n '291s/^[[:space:]]*AccumulateLightSample(/                        AccumulateLightSample(TranslatedWorldPosition, DownsampledScreenCoord * uint2(NUM_SAMPLES_PER_PIXEL_2D_X, NUM_SAMPLES_PER_PIXEL_2D_Y), FilterLight, WeightedRGB, /p' "$src"
    sed -n '292,293p' "$src"
    cat <<'CODE'
						if (FilterLight && SampleWeight > 0.f) LightData.Color *= WeightedRGB / SampleWeight;
CODE
    sed -n '294s/^[[:space:]]*/                        /p' "$src"
    sed -n '298,627p' "$src"
} > "new/Engine/Shaders/Private/MegaLights/MegaLightsShading.usf"
cp "$here/ColoredTransmission.h.in" "new/Engine/Source/Runtime/Renderer/Public/ColoredTransmission.h"
cp "$here/ColoredTransmissionParameters.h.in" "new/Engine/Source/Runtime/Renderer/Private/ColoredTransmissionParameters.h"
cp "$here/ColoredTransmission.ush.in" "new/Engine/Shaders/Private/ColoredTransmission.ush"
