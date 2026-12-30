// Standalone DXC smoke test. UE's material translator, WPO and velocity pass
// remain part of the engine integration test.
#include "../Shaders/Private/McFluidImpact.ush"
#include "../Shaders/Private/McFluidImpactFoam.ush"

float4 VS(float2 V : TEXCOORD1, float2 T : TEXCOORD2, float2 H : TEXCOORD3, float4 C : COLOR) : SV_Position
{
    return float4(McImpactOffset(V, T, H, C.rgb, C.a), 1.0);
}

float4 PS(float2 UV : TEXCOORD0, float2 H : TEXCOORD3, float3 P : TEXCOORD4, float4 C : COLOR) : SV_Target
{
    float4 Out = McImpactFilmColor(UV, H, C.a, P, McImpactNormal(UV, H.y, P, C.rgb, UV, H));
    Out.rgb += McImpactLitNormal(McImpactNormal(UV, H.y, P, C.rgb, UV, H), H.y) * McImpactRoughness(UV, H.y);
    Out.a *= McFluidImpactFoam(P.xy, C.r, C.g, P.z, UV);
    return Out;
}
