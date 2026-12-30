// Standalone DXC / ShaderConductor smoke test of the material include.
#define Texture2DSampleLevel(T, S, UV, L) T.SampleLevel(S, UV, L)
#define Texture3DSampleLevel(T, S, UV, L) T.SampleLevel(S, UV, L)
#include "../Shaders/Private/McRegionalCloud.ush"

Texture3D Lattice : register(t0);
SamplerState LatticeSampler : register(s0);
cbuffer RegionalCloudControl : register(b0)
{
    float4 Weather;
    float4 Shape;
    float4 Flow;
    float4 TestParams; // scale, LOD multiplier, camera distance in km, integration scale
};

float4 Detail()
{
    float angle = frac(Flow.z / 1200.0) * 6.2831853;
    return float4(TestParams.xy, cos(angle), sin(angle));
}

float2 Main(float3 Position : TEXCOORD0, float Height : TEXCOORD1, float Distance : TEXCOORD2) : SV_Target0
{
    return McRegionalCloud(Lattice, LatticeSampler, Position, Height, Distance, Weather, Shape, Flow, Detail(),
        float4(0.017, 1.1, 144.0, TestParams.w),
        float4(6.3 / TestParams.x, 50.0 / TestParams.x, 12.0, 1.6), float4(1,0,0,0), 0, 0, float4(0,0,1,0));
}

// 6 km square, 6.25 m vertical steps. The last sample is deliberately above the shell.
RWStructuredBuffer<float2> Samples : register(u1);

[numthreads(8, 8, 1)]
void SampleGrid(uint3 id : SV_DispatchThreadID)
{
    float3 positionCm = float3((float2(id.xy) - 64.0) * (37500.0 / TestParams.x), 0.0);
    Samples[id.x + 128 * (id.y + 128 * id.z)] = McRegionalCloud(
        Lattice, LatticeSampler, positionCm, float(id.z) / 126.0, TestParams.z, Weather, Shape, Flow, Detail(),
        float4(0.017, 1.1, 144.0, TestParams.w),
        float4(6.3 / TestParams.x, 50.0 / TestParams.x, 12.0, 1.6), float4(1,0,0,0), 0, 0, float4(0,0,1,0));
}

// Equal-solid-angle sky grid. Rows cover sin(elevation) = .2..1, columns
// cover every heading. The test excludes terrain, fog and the independent
// ice shell, so a result measures projected attenuation of the main deck.
[numthreads(8, 8, 1)]
void SampleSky(uint3 id : SV_DispatchThreadID)
{
    float azimuth = (id.x + .5) * (6.283185307 / 128.0);
    float sine = .2 + .8 * (id.y + .5) / 128.;
    float2 dir = float2(cos(azimuth), sin(azimuth)) * sqrt(1. - sine*sine);
    float scale = TestParams.x;
    float height = (scale == 1. ? 2.35 : 6.30) / scale;
    float base = scale == 1. ? 1.5941 : .1231; // view Y=68.9
    float first = base / sine;
    float span = min(50. / scale - first, height / sine);
    float dt = span / 128.;
    float tau = 0.;
    float diffuse = 0.;
    [loop] for (int i = 0; i < 128; ++i)
    {
        float dist = first + (i + .5) * dt;
        float3 pos = float3(float2(-600., -3400.) + dir * dist * 100000., 0.);
        float2 cloud = McRegionalCloud(Lattice, LatticeSampler, pos, (dist * sine - base) / height,
            dist, Weather, Shape, Flow, Detail(), float4(-base, 4.8, 96, 0),
            float4(height, 50. / scale, 4., 1.6), float4(dir,sine,dist * .003), 0, 0,
            float4(.46, .27, .85, TestParams.w));
        float delta = cloud.x * dt * 1000.;
        diffuse += exp(-tau) * (1.-exp(-delta)) * cloud.y;
        tau += delta;
        if (tau >= 8.) break;
    }
    Samples[id.x + 128 * id.y] = float2(1.-exp(-tau), diffuse);
}
