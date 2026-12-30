// Standalone DXC smoke test for the material functions. The inputs are local,
// untranslated Unreal cm; the UE material permutation is validated separately.
struct FMaterialPixelParameters
{
    float3 Position;
    float3x3 TangentToWorld;
};

struct FDFVector3
{
    float3 High;
    float3 Low;
};

float3 GetWorldPosition_NoMaterialOffsets(FMaterialPixelParameters P) { return P.Position; }
float3 GetTranslatedWorldPosition_NoMaterialOffsets(FMaterialPixelParameters P) { return P.Position; }
FDFVector3 WSToDF(float3 Position)
{
    FDFVector3 V;
    V.High = floor(Position / 1024) * 1024;
    V.Low = Position - V.High;
    return V;
}
float3 McWaterRelativeMC(FMaterialPixelParameters P,float3 Origin)
{
    return float3(-P.Position.y,P.Position.x,P.Position.z)*0.01 - Origin;
}
float2 McWaterUV(FDFVector3 Position, float Period, float2 Delta)
{
    return frac((fmod(Position.High.xy,100*Period)+Position.Low.xy+Delta)/(100*Period));
}

Texture2D TestLace;
Texture2D TestMicro;
SamplerState GlobalTrilinearWrappedSampler;

#include "../Shaders/Private/McFluidFalls.ush"

float4 Main(float3 Position:TEXCOORD0, float3 Normal:TEXCOORD1, float2 Strength:TEXCOORD2,
    float Clock:TEXCOORD3, float2 Flow:TEXCOORD4, float Drop:TEXCOORD5) : SV_Target0
{
    FMaterialPixelParameters P;
    P.Position = Position;
    P.TangentToWorld = float3x3(1,0,0,0,1,0,Normal);
    return float4(McFluidFallsMotion(P,Strength,Clock) + McFluidFallsLip(P,Flow,Strength.x,Drop,Clock),
        McFluidFallsAir(P,Strength,Clock) + McFluidFallsFoam(P,Strength,Clock,TestLace,TestMicro));
}
