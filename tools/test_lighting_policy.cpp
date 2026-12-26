// clang++ -std=c++20 tools/test_lighting_policy.cpp -o /tmp/vg-policy && /tmp/vg-policy
#include "../ue-renderer/Source/MinecraftUEViewer/Private/BridgeLightingPolicy.h"
#include <cassert>

int main()
{
    using namespace BridgeLightingPolicy;
    for (int hw = 0; hw <= 1; ++hw)
    for (int sw = 0; sw <= 1; ++sw)
    {
        assert(ResolveTracing(0, hw, sw) == 0);
        assert(ResolveTracing(1, hw, sw) == (hw ? 1 : 2 * sw));
        assert(ResolveTracing(2, hw, sw) == 2 * sw);
        assert(ResolveTracing(3, hw, sw) == 0);
    }

    for (int tier = 0; tier <= 4; ++tier)
    for (int travel = 0; travel <= 1; ++travel)
    {
        const auto b = VoxelBudget(tier, travel);
        assert(b.Downsample > 0 && b.Downsample <= 4 && b.DiffuseRays > 0);
        assert(b.TraceBlocks > 0 && b.TraceBlocks * 1.733 + 3 < 96);
        // McVoxelDenoise packs active distance / 64 in the low half of
        // specular history alpha. The .75 code is reserved for inactive pixels.
        assert(b.TraceBlocks <= 32 && b.GlossyFrames <= 16);
        assert(b.CachePeriod > 0 && b.CachePeriod <= 64 && (b.CachePeriod & (b.CachePeriod - 1)) == 0);
        assert(64 * 32 * 64 % (b.CachePeriod * 64) == 0);
        assert(b.ProbeRays > 0 && b.ProbeRays + 24 < 64);
        assert(b.FilterPasses > 0 && b.FilterPasses <= 3);
        assert(b.DiffuseFrames > 0 && b.GlossyFrames > 0);
    }
    constexpr auto high = VoxelBudget(2, false);
    constexpr auto fast = VoxelBudget(2, true);
    constexpr auto cinematic = VoxelBudget(4, false);
    static_assert(high.DiffuseFrames == 10 && high.GlossyFrames == 12);
    static_assert(fast.DiffuseFrames == 7 && fast.GlossyFrames == 5);
    static_assert(fast.TraceBlocks <= high.TraceBlocks && fast.CachePeriod >= high.CachePeriod);
    static_assert(fast.Downsample >= high.Downsample && fast.FilterPasses <= high.FilterPasses);
    static_assert(high.FilterPasses == 3 && fast.FilterPasses == 2);
    static_assert(cinematic.DiffuseRays > high.DiffuseRays && cinematic.CachePeriod < high.CachePeriod);
    for (int tier = 0; tier <= 4; ++tier)
    {
        assert(ReduceClouds(tier, true, true, true) == (tier == 1 || tier == 2));
        assert(!ReduceClouds(tier, true, false, true));
        assert(!ReduceClouds(tier, true, true, false));
        assert(!ReduceClouds(tier, false, true, true));
        assert(CloudEmptyStep(tier, true, true) == (tier == 2 ? 2 : 1));
        assert(CloudEmptyStep(tier, false, true) == 1);
        assert(CloudEmptyStep(tier, true, false) == 1);
    }

    FTravelBudget state;
    for (int i = 0; i < 100; ++i)
    {
        state.Sample(0, 50, 33);
        state.Sample(20, 30, 33);
        state.Sample(20, 300, 33);
    }
    assert(!state.Limited);
    for (int i = 0; i < 9; ++i) state.Sample(15, 40, 33);
    assert(!state.Limited);
    state.Sample(15, 40, 33);
    assert(state.Limited);
    for (int i = 0; i < 30; ++i) state.Sample(8, 33, 33);
    assert(state.Limited);
    for (int i = 0; i < 19; ++i) state.Sample(0, 40, 33);
    assert(state.Limited);
    state.Sample(0, 40, 33);
    assert(!state.Limited);
    for (int i = 0; i < 10; ++i) state.Sample(14, 40, 33);
    for (int i = 0; i < 40; ++i) state.Sample(14, 20, 33);
    assert(!state.Limited);

    for (int i = 0; i < 12; ++i) state.Sample(19, 34, 33.33, true);
    assert(state.CloudsLimited && !state.Limited);
    for (int i = 0; i < 90; ++i) state.Sample(19, 31, 33.33, true);
    assert(state.CloudsLimited && !state.Limited);
    for (int i = 0; i < 12; ++i) state.Sample(19, 36, 33.33, true);
    assert(state.CloudsLimited && state.Limited);
    for (int i = 0; i < 25; ++i) state.Sample(19, 27, 33.33, true);
    assert(state.CloudsLimited && state.Limited);
    for (int i = 0; i < 7; ++i) state.Sample(19, 27, 33.33, true);
    assert(state.CloudsLimited && !state.Limited);
    for (int i = 0; i < 21; ++i) state.Sample(2, 40, 33.33, true);
    assert(!state.CloudsLimited && !state.Limited);
    for (int i = 0; i < 120; ++i) state.Sample(19, 34, 33.33, false);
    assert(!state.CloudsLimited && !state.Limited);
}
