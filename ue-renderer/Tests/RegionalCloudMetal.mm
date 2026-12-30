// Invoked by check_regional_cloud_metal.py. The standalone compute entry calls
// the same HLSL as the pixel shader, with a fixed distance and an orthogonal grid.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "../Source/MinecraftUEViewer/Private/BridgeRegionalWeather.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <vector>

using Params = std::array<float, 16>; // Weather, Shape, Flow and TestParams
static constexpr int Side = 128, Area = Side * Side, Count = Side * Area;

static void require(bool valid, const char* message)
{
    if (!valid) { std::fprintf(stderr, "FAIL %s\n", message); std::exit(1); }
}

int main()
{
    @autoreleasepool {
        id<MTLDevice> gpu = MTLCreateSystemDefaultDevice();
        require(gpu != nil, "no Metal device");
        std::printf("Device %s, 128³ samples per case\n", gpu.name.UTF8String);
        NSError* error = nil;
        auto kernel = [&](NSString* path, NSString* name) {
            NSError* err = nil;
            NSString* text = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:&err];
            require(text != nil, "missing ShaderConductor output");
            id<MTLLibrary> lib = [gpu newLibraryWithSource:text options:nil error:&err];
            if (!lib) NSLog(@"%@", err);
            id<MTLFunction> fn = [lib newFunctionWithName:name];
            require(fn != nil, "Metal compile or entry lookup failed");
            return fn;
        };
        kernel(@"ps.metal", @"Main");
        id<MTLComputePipelineState> pipeline = [gpu newComputePipelineStateWithFunction:
            kernel(@"cs.metal", @"SampleGrid") error:&error];
        if (!pipeline) NSLog(@"%@", error);
        require(pipeline != nil, "cannot create pipeline");

        MTLTextureDescriptor* desc = [MTLTextureDescriptor new];
        desc.textureType = MTLTextureType3D;
        desc.pixelFormat = MTLPixelFormatR8Unorm;
        desc.width = desc.height = desc.depth = 64;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> lattice = [gpu newTextureWithDescriptor:desc];
        NSData* bytes = [NSData dataWithContentsOfFile:@"lattice.r8"];
        require(lattice && bytes.length == 64 * 64 * 64, "invalid lattice");
        [lattice replaceRegion:MTLRegionMake3D(0, 0, 0, 64, 64, 64) mipmapLevel:0 slice:0
            withBytes:bytes.bytes bytesPerRow:64 bytesPerImage:4096];
        MTLSamplerDescriptor* sampler = [MTLSamplerDescriptor new];
        sampler.sAddressMode = sampler.tAddressMode = sampler.rAddressMode = MTLSamplerAddressModeRepeat;
        sampler.minFilter = sampler.magFilter = MTLSamplerMinMagFilterLinear;
        id<MTLSamplerState> linear = [gpu newSamplerStateWithDescriptor:sampler];
        id<MTLCommandQueue> queue = [gpu newCommandQueue];
        id<MTLBuffer> output = [gpu newBufferWithLength:Count * 2 * sizeof(float) options:MTLResourceStorageModeShared];
        require(queue && linear && output, "cannot allocate Metal resources");

        int runs = 0;
        auto dispatch = [&](const Params& p, id<MTLComputePipelineState> kernelState, int depth) {
            std::memset(output.contents, 0xff, output.length); // NaN reveals any unwritten sample
            id<MTLCommandBuffer> cmd = [queue commandBuffer];
            id<MTLComputeCommandEncoder> e = [cmd computeCommandEncoder];
            [e setComputePipelineState:kernelState];
            [e setTexture:lattice atIndex:0];
            [e setSamplerState:linear atIndex:0];
            [e setBytes:p.data() length:sizeof(p) atIndex:0];
            [e setBuffer:output offset:0 atIndex:1];
            [e dispatchThreads:MTLSizeMake(Side, Side, depth) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            [e endEncoding];
            [cmd commit];
            [cmd waitUntilCompleted];
            if (cmd.error) NSLog(@"%@", cmd.error);
            require(cmd.status == MTLCommandBufferStatusCompleted, "GPU execution failed");

            return static_cast<const float*>(output.contents);
        };
        auto evaluate = [&](const char* title, const Params& p, float bottom, float top) {
            std::printf("  %-17s", title);
            std::fflush(stdout);
            const float* values = dispatch(p, pipeline, Side);
            std::vector<float> extinction(Count);
            std::array<float, Area> opticalDepth{};
            std::array<int, Area> tower{};
            float lo = 100, hi = 0;
            for (int i = 0; i < Count; ++i) {
                float v = values[2 * i], sky = values[2 * i + 1], z = 1.60f + 0.05f * (i / Area);
                require(v >= 0 && v <= 0.07001f * p[12] && sky >= 0.4299f && sky <= 0.8401f, "invalid optical output");
                if (z < bottom - 0.001f || z > top + 0.001f)
                    require(v == 0, "density leaked outside the authorized height band");
                if (v > 0.0001f) {
                    lo = std::min(lo, z);
                    hi = std::max(hi, z);
                    if (i / Area >= 8 && i / Area <= 98) ++tower[i % Area];
                }
                opticalDepth[i % Area] += (50 / p[12]) * v;
                extinction[i] = v;
            }
            if (top == 0) std::puts("empty");
            else {
                auto n = std::count_if(opticalDepth.begin(), opticalDepth.end(), [](float t) { return t > 0.15f; });
                std::printf("%.2f–%.2f km  tau > 0.15 in %.1f%% of vertical columns\n", lo, hi, 100.0 * n / Area);
                require(n > 0 && lo < bottom + 0.25f && hi > top - 0.45f, "empty or truncated cloud");
                // At least one core must cross every level between 2 and 6.5 km.
                if (top > 4) require(*std::max_element(tower.begin(), tower.end()) == 91, "broken tower");
            }
            ++runs;
            return extinction;
        };

        constexpr float limits[][2] = {{1.6, 3.95}, {1.70, 2.6}, {1.65, 3.9}, {1.6, 2.5},
                                        {3.2, 3.95}, {1.6, 3.8}, {1.6, 7.9}, {0, 0}, {0, 0}};
        const char* names[] = {"Auto", "Humilis", "Congestus", "Stratocumulus", "Altocumulus",
                               "Nimbostratus", "Cumulonimbus", "Cirrus only", "Clear"};
        const Params fair = {0, 0.5f, 1, 3, 0, 0, 0, 3, 0, 0, 0, 0, 8, 1, .055f, 0};
        for (int i = 1; i <= 8; ++i) {
            Params solo = fair;
            solo[0] = float(i);
            evaluate(names[i], solo, limits[i][0], limits[i][1]);
        }
        auto base = evaluate(names[0], fair, limits[0][0], limits[0][1]);
        Params trial = fair;
        trial[8] = 256;
        trial[9] = -256;
        require(evaluate("Wind wrap", trial, 1.6, 3.95) == base, "wind wrap discontinuity");
        // A whole-period translation tests the modulo but misses a noise band
        // that changes phase at the seam. Straddle x=0 by 1/64 of a metre.
        trial = fair;
        trial[0] = 4;
        trial[8] = 1.f / 16384;
        const auto west = evaluate("Ac west edge", trial, 3.2, 3.95);
        trial[8] = -trial[8];
        const auto east = evaluate("Ac east edge", trial, 3.2, 3.95);
        for (int i = Side / 2; i < Count; i += Side)
            require(std::abs(west[i] - east[i]) < .01f, "middle cloud seam at wrap");
        trial = fair;
        trial[8] = 0.375f;
        auto advected = evaluate("Wind x +46.875 m", trial, 1.6, 3.95);
        require(advected != base, "frozen wind");
        for (int i = 1; i < Count; ++i)
            if (i % Side) require(std::abs(advected[i] - base[i - 1]) < 1e-5f, "incorrect advection");
        trial = fair;
        trial[10] = 1200;
        require(evaluate("Clock wrap", trial, 1.6, 3.95) == base, "clock wrap discontinuity");
        trial[10] = 300;
        require(evaluate("Clock advance", trial, 1.6, 3.95) != base, "frozen cloud shapes");
        trial = fair;
        trial[11] = 42307;
        require(evaluate("Changed seed", trial, 1.6, 3.95) != base, "seed ignored");
        trial = fair;
        trial[1] = 0;
        trial[3] = 1;
        evaluate("Layer 1, dry", trial, 0, 0);
        trial[3] = 2;
        auto mid = evaluate("Layer 2, dry", trial, 3.2, 3.95);
        trial[3] = 3;
        require(evaluate("Layer 3, dry", trial, 3.2, 3.95) == mid, "ice modified the lower volume");
        trial[2] = 0;
        evaluate("Middle disabled", trial, 0, 0);
        trial[3] = 1;
        trial[4] = trial[5] = trial[6] = 1;
        evaluate("Layer 1, storm", trial, 1.6, 7.9);
        auto mass = [](const auto& samples) { return std::accumulate(samples.begin(), samples.end(), 0.0); };
        double reference = mass(base);
        trial = fair;
        trial[15] = 1;
        const auto filtered = evaluate("Near filter", trial, 1.6, 3.95);
        require(filtered != base && std::abs(mass(filtered) / reference - 1.) < .10,
            "near filtering lost the cloud envelope");
        trial[14] = 0;
        require(evaluate("Light pass", trial, 1.6, 3.95) == base,
            "camera-dependent filter changed light-space samples");
        trial[14] = .48f;
        const auto limit = evaluate("Filter exit", trial, 1.6, 3.95);
        trial[15] = 0;
        require(evaluate("Unfiltered", trial, 1.6, 3.95) == limit, "filter leaked into distant samples");
        trial = fair;
        for (int tier : {0, 1, 2, 4}) {
            trial[7] = float(tier);
            char label[32];
            std::snprintf(label, sizeof(label), "Quality tier %d", tier);
            auto field = evaluate(label, trial, 1.6, 3.95);
            require(std::abs(mass(field) / reference - 1) < 0.05, "quality changed bulk cloud density");
            if (tier < 3) require(field != base, "quality did not change detail");
        }
        trial = fair;
        trial[1] = 0.49f;
        double left = mass(evaluate("Coverage 0.49", trial, 1.6, 3.95));
        trial[1] = 0.51f;
        double right = mass(evaluate("Coverage 0.51", trial, 1.6, 3.95));
        require(left < reference && reference < right && right - left < 0.25 * reference, "coverage jump");
        trial = fair;
        trial[13] = 0;
        trial[14] = 5;
        require(evaluate("Full detail", trial, 1.6, 3.95) == base, "LOD altered near-field shape");
        trial[12] = 1;
        const auto unscaled = evaluate("1:1 profile", trial, 1.6, 3.95);
        require(std::abs(mass(unscaled) * 8 / reference - 1) < .0001, "flight scale changed optical depth");
        trial = fair;
        trial[14] = 4;
        const auto far = evaluate("Far", trial, 1.6, 3.95);
        require(far != base && std::abs(mass(far) / reference - 1.) < .18, "lost far cloud envelope");
        trial[0] = 6;
        evaluate("Far storm", trial, 1.6, 7.9);
        for (float edge : {.13f, .25f, .48f, .5f, .9f, 1.55f, 3.6f}) {
            trial = fair;
            trial[15] = 1;
            trial[14] = edge - .0001f;
            const auto before = evaluate("Before LOD", trial, 1.6, 3.95);
            trial[14] = edge + .0001f;
            const auto after = evaluate("After LOD", trial, 1.6, 3.95);
            for (int i = 0; i < Count; ++i)
                require(std::abs(after[i] - before[i]) < .001f, "discontinuous LOD");
        }
        id<MTLComputePipelineState> sky = [gpu newComputePipelineStateWithFunction:
            kernel(@"sky.metal", @"SampleSky") error:&error];
        require(sky != nil, "cannot create sky projection pipeline");
        for (int seed : {0, 11, 87}) {
            const auto look = BridgeRegionalWeather::FairSky(seed);
            for (bool physical : {true, false}) {
                constexpr double t = 120.;
                const auto wind = BridgeRegionalWeather::Wind(BridgeRegionalWeather::Phase(t), 9.37f, physical);
                Params p = {0, .5f + look.CoverBias, look.MiddleGain, 3, 0, 0, 0, 2,
                    float(wind.XKm), float(wind.YKm), t, float(look.Seed), physical ? 1.f : 8.f, physical ? .125f : 1.f, 0, 0};
                const float* values = dispatch(p, sky, 1);
                std::vector<float> ref(values, values + 2 * Area);
                p[15] = 1;
                values = dispatch(p, sky, 1);
                double alpha = 0, lightDelta = 0;
                int half = 0;
                for (int i = 0; i < Area; ++i) {
                    const auto a = values[2*i];
                    require(a >= 0 && a <= 1. && std::abs(ref[2*i] - a) < .0001f, "light changed optical depth");
                    require(values[2*i+1] >= 0 && values[2*i+1] <= a + .001f, "invalid local visibility");
                    half += int(a >= .5f);
                    alpha += a;
                    lightDelta += std::abs(ref[2*i+1] - values[2*i+1]);
                }
                std::printf("Sky %d at 1:%g alpha %.1f%% opaque %.1f%% mean visibility change %.4f\n",
                    seed, p[12], 100.*alpha/Area, 100.*half/Area, lightDelta/Area);
                require(alpha > .05 * Area && alpha < .96 * Area, "cloud mass or sky gaps missing");
                require(lightDelta > .0001 * Area, "Beer detail inactive");
                runs += 2;
            }
        }
        std::printf("PASS %d cases\n", runs);
    }
    return 0;
}
