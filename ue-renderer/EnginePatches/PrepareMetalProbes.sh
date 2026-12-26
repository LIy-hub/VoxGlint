#!/bin/bash
# Build a project-local shader overlay. The shared engine and cooked builds stay untouched.
set -euo pipefail
export LC_ALL=C
src="${1:?Engine directory}/Shaders/Private/Lumen"
out="${2:?Project intermediate directory}/VoxGlintMetalProbes"
file=LumenScreenProbeImportanceSampling.usf
digest=$(shasum -a 256 "$src/$file")
if [[ ${digest%% *} != b9879c4fa28d2428702dcba56d8422dd731fc4e2dc05f026b068affa39be1ba2 ]]; then
    echo "VoxGlint: unfamiliar Lumen shader, retaining engine probe path." >&2
    exit 0
fi
mkdir -p "$out"
stage=$(mktemp -d "$out/build.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
cp -R "$src" "$stage/Lumen"
{
    sed -n '1,34p' "$src/$file"
    cat <<'HLSL'

// One group per probe. The plane and the four history tests do not depend
// on ray direction. Retain UE's sample order, jitter and disocclusion test.
#if PROBE_RADIANCE_HISTORY && LIGHTING_PDF_THREADGROUP_SIZE >= 8
groupshared uint2 McHistoryBase[4];
#endif
HLSL
    sed -n '35,57p' "$src/$file"
    cat <<'HLSL'
#if PROBE_RADIANCE_HISTORY && LIGHTING_PDF_THREADGROUP_SIZE >= 8
        if (GroupThreadId.y == 0 && GroupThreadId.x < 4)
        {
            uint Corner = GroupThreadId.x;
            McHistoryBase[Corner] = uint2(0xffffffffu, 0xffffffffu);
HLSL
    sed -n '67,85p' "$src/$file"
    cat <<'HLSL'
                float X = (float)(Corner & 1u);
                float Y = (float)(Corner >> 1u);
HLSL
    sed -n '94,103p' "$src/$file"
    cat <<'HLSL'
                    if (PositionWeight > 0)
                        McHistoryBase[Corner] = NeighborHistoryScreenProbeCoord * ScreenProbeGatherOctahedronResolution;
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
#endif
HLSL
    sed -n '58,63p' "$src/$file"
    cat <<'HLSL'
#if LIGHTING_PDF_THREADGROUP_SIZE >= 8
            float3 SumRadiance = 0;
            float ValidCount = 0;
            UNROLL
            for (uint I = 0; I < 4; ++I)
            {
                uint2 Base = McHistoryBase[I];
                if (Base.x != 0xffffffffu)
                {
                    SumRadiance += HistoryScreenProbeRadiance.Load(int3(Base + ProbeTexelCoord, 0)).xyz * (PrevInvPreExposure * View.PreExposure);
                    ValidCount += 1;
                }
            }
            if (ValidCount > 0) Lighting = SumRadiance / ValidCount;
            Transparency = 1.0f - ValidCount * 0.25f;
#else
HLSL
    sed -n '64,119p' "$src/$file"
    echo '#endif'
    sed -n '120,390p' "$src/$file"
    cat <<'HLSL'
#if GENERATE_RAYS_THREADGROUP_SIZE == 16
        // Ping-pong in the two existing halves. All 256 lanes participate in
        // every barrier. Packed XY is ordered like the original row-major index.
        uint SortedOffset = 0;
        uint2 Ray = RaysToRefine[ThreadIndex];
        [unroll]
        for (uint Width = 2; Width <= GENERATE_RAYS_NUM_TOTAL_THREADS; Width <<= 1)
        {
            [unroll]
            for (uint Stride = Width >> 1; Stride > 0; Stride >>= 1)
            {
                uint2 Peer = RaysToRefine[SortedOffset + (ThreadIndex ^ Stride)];
                bool PeerFirst = (asfloat(Peer.y) < asfloat(Ray.y))
                    | ((asfloat(Peer.y) == asfloat(Ray.y)) & (Peer.x > Ray.x));
                bool KeepFirst = ((ThreadIndex & Width) == 0) == ((ThreadIndex & Stride) == 0);
                if (PeerFirst == KeepFirst) Ray = Peer;
                SortedOffset ^= GENERATE_RAYS_NUM_TOTAL_THREADS;
                RaysToRefine[SortedOffset + ThreadIndex] = Ray;
                GroupMemoryBarrierWithGroupSync();
            }
        }
#else
HLSL
    sed -n '391,423p' "$src/$file"
    echo '#endif'
    sed -n '424,$p' "$src/$file"
} > "$stage/Lumen/$file"
# Fingerprint the entire overlay so readers never observe a partial refresh.
key=$(cd "$stage/Lumen" && find . -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256)
target="$out/${key%% *}"
if [[ ! -d "$target" ]]; then mv "$stage/Lumen" "$target"; fi
printf '%s\n' "$target"
