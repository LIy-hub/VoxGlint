#!/bin/bash
# Run after building the Mac Editor target and generating PrismFoundry.
# bash tools/run_voxel_gi_metal.sh timing [native,lumen] [High]
# bash tools/run_voxel_gi_metal.sh weather [default|default-valley|physical|valley|valley-off] [RasterHigh]
# bash tools/run_voxel_gi_metal.sh weather [pair-saved|pair-real|pair-real-fixed|pair-real-ice|pair-real-async|pair-real-rhi] [RasterHigh]
# bash tools/run_voxel_gi_metal.sh weather [pair-light|pair-local|pair-map] [RasterHigh]
# bash tools/run_voxel_gi_metal.sh weather flight-local [RasterHigh]  # continuous PNGs, no timings
# Regression studies at 1:8 only
# bash tools/run_voxel_gi_metal.sh weather [compressed|manual|off|trace|fixed|pair|pair-ice|pair-async|pair-fixed] [RasterHigh]
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
project="$root/ue-renderer"
run="$root/fabric-bridge/run"
engine="${UE_ROOT:-$HOME/Downloads/UnrealEngine-5.8.4-release}/Engine"
editor="$engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
export JAVA_HOME="${JAVA_HOME:-$HOME/.local/share/voxglint/jdk-25-arm64/Contents/Home}"
suite="${1:-timing}"
tier="${3:-High}"
if [[ "$suite" == weather && -z "${3:-}" ]]; then tier=RasterHigh; fi
if [[ ( "$suite" == noise || "$suite" == poses || "$suite" == optics ) && -z "${3:-}" ]]; then tier=Cinematic; fi
noise_ref="${VG_BENCH_NOISE_REFERENCE:-}"
if [[ "$suite" == noise && -n "$noise_ref" ]]; then
    # Resolve from the caller's directory before changing into fabric-bridge.
    noise_ref="$(cd "$noise_ref" && pwd -P)"
    if [[ ! -s "$noise_ref/DONE.txt" || -e "$noise_ref/INVALID.txt" ]] ||
        ! grep -q '"glossy16"' "$noise_ref/benchmark.json"; then
        echo "Choose a completed noise run with a glossy16 reference." >&2
        exit 1
    fi
fi
if [[ ( "$suite" == sky || "$suite" == bounce ) && "$tier" != High ]]; then
    echo "The fixed cloud and secondary ray comparisons require High." >&2
    exit 1
fi
test -x "$editor"
if pgrep -x UnrealEditor >/dev/null; then
    echo "Another UnrealEditor is active. Run Metal captures separately to avoid GPU contention." >&2
    exit 1
fi
if [[ ! -s "$project/Binaries/Mac/libUnrealEditor-MinecraftUEViewer.dylib" ]]; then
    echo "Build MinecraftUEViewerEditor and wait for linking to finish before starting the benchmark." >&2
    exit 1
fi
test -d "$run/saves/PrismFoundry/datapacks/prism-foundry/data/prism/function"
test -x "$JAVA_HOME/bin/java"
profile_root="${VG_BENCH_ROOT:-$project/Saved/Profiling/VoxelGI}"
mkdir -p "$profile_root"
profile_root="$(cd "$profile_root" && pwd -P)"
out="$(mktemp -d "$profile_root/run.XXXXXXXX")"
echo "$out"
profile_args=(--suite "$suite" --modes "${2:-}")
if [[ "${VG_BENCH_TURN:-0}" == 1 ]]; then
    if [[ -n "$noise_ref" ]]; then
        echo "Turning requires the high-sample turn in this same run." >&2
        exit 1
    fi
    profile_args+=(--turn)
fi
if [[ -n "${VG_BENCH_CLOUDS:-}" ]]; then
    profile_args+=(--clouds "$VG_BENCH_CLOUDS")
fi
if [[ "$suite" == weather ]]; then
    python3 -B "$project/Scripts/profile_prism_weather.py" prepare "$out" "${2:-physical}" \
        --graphics "$run/minecraftue-graphics.txt"
    VG_BENCH_CVARS="$(cat "$out/weather-cvars.txt")${VG_BENCH_CVARS:+,$VG_BENCH_CVARS}"
    weather_user_dir="-UserDir=$out/profile"
    export VG_WEATHER_PROFILE=1
else
    python3 "$root/tools/voxel_gi_profile.py" prepare "$out" "${profile_args[@]}"
fi
# Resetting EnvClock alone does not reset every stock material's animation.
# Freeze only the material comparison captures, never the main timing or motion pass.
if [[ "$suite" == sky || "$suite" == filter || "$suite" == bounce || "$suite" == visual || "$suite" == settle || "$suite" == tunnel || "$suite" == noise || "$suite" == poses || "$suite" == optics || "$suite" == shore ]]; then
    VG_BENCH_CVARS="r.Test.OverrideTimeMaterialExpressions 12${VG_BENCH_CVARS:+,$VG_BENCH_CVARS}"
fi

# APFS copies are private to this run. Never change the player's position, options,
# world settings, resource files or datapack in fabric-bridge/run.
game="$out/game"
mkdir -p "$game/saves"
cp -cR "$run/saves/PrismFoundry" "$game/saves/PrismBench"
if [[ -d "$run/minecraftue-atlas-cache" ]]; then
    cp -cR "$run/minecraftue-atlas-cache" "$game/"
fi
if [[ -s "$run/minecraftue-settings.properties" ]]; then
    cp "$run/minecraftue-settings.properties" "$game/"
fi
python3 - "$run/options.txt" "$game/options.txt" <<'PY'
from pathlib import Path
import sys
source, target = map(Path, sys.argv[1:])
settings = dict(enableVsync='false', graphicsPreset='"custom"', maxFps='260',
                inactivityFpsLimit='"minimized"', renderDistance='12', simulationDistance='12',
                pauseOnLostFocus='false', soundCategory_master='0.0')
lines = source.read_text().splitlines() if source.exists() else []
target.write_text(''.join(s + '\n' for s in lines if s.partition(':')[0] not in settings)
                  + ''.join(f'{k}:{v}\n' for k,v in settings.items()))
PY
fun="$game/saves/PrismBench/datapacks/prism-foundry/data/prism/function"
cat > "$fun/load.mcfunction" <<'EOF'
gamerule minecraft:random_tick_speed 0
gamerule minecraft:spawn_mobs false
gamerule minecraft:spawn_monsters false
gamerule minecraft:fire_spread_radius_around_player 0
gamerule minecraft:command_block_output false
difficulty peaceful
schedule function prism:qa_check 10t
EOF
cat > "$fun/qa_check.mcfunction" <<'EOF'
execute unless entity @a run schedule function prism:qa_check 10t
execute if entity @a run function prism:qa_flight
EOF
cat > "$fun/qa_flight.mcfunction" <<'EOF'
gamemode spectator @a
tp @a 0.5 76.0 0.5 -90 22
time set noon
weather clear 1000000
gamerule minecraft:advance_time false
EOF
if [[ "$suite" == noise || "$suite" == poses ]]; then
    echo 'time set day' >> "$fun/qa_flight.mcfunction"
fi
if [[ "$suite" == tunnel ]]; then
    # Three 81-block corridors isolate darkness, skylight and block light.
    # Only change blocks in the cloned world after the corners are loaded.
    echo 'schedule function prism:qa_wait_tunnel 20t' >> "$fun/qa_flight.mcfunction"
    cat > "$fun/qa_wait_tunnel.mcfunction" <<'EOF'
schedule function prism:qa_wait_tunnel 10t
execute if loaded -16 148 -42 if loaded 16 148 -42 if loaded -16 148 38 if loaded 16 148 38 if loaded 34 148 -42 if loaded 34 148 38 run function prism:qa_tunnel
EOF
    cat > "$fun/qa_tunnel.mcfunction" <<'EOF'
schedule clear prism:qa_wait_tunnel
fill -16 148 -42 -4 164 38 minecraft:white_concrete hollow
fill 4 148 -42 16 164 38 minecraft:white_concrete hollow
fill 5 164 26 15 164 37 minecraft:air
fill 22 148 -42 34 164 38 minecraft:white_concrete hollow
fill 23 149 37 33 163 37 minecraft:light[level=1]
EOF
fi
if [[ "$suite" == optics ]]; then
    # In the private world copy, reflect five identical off-screen lamps in an
    # iron wall. From left to right: opaque, red glass, slabs, blue pane, open.
    echo 'schedule function prism:qa_wait_mirror 20t' >> "$fun/qa_flight.mcfunction"
    cat > "$fun/qa_wait_mirror.mcfunction" <<'EOF'
schedule function prism:qa_wait_mirror 10t
execute if loaded -15 151 -5 if loaded 15 151 -5 if loaded -15 151 11 if loaded 15 151 11 run function prism:qa_mirror
EOF
    cat > "$fun/qa_mirror.mcfunction" <<'EOF'
schedule clear prism:qa_wait_mirror
fill -15 143 -5 15 159 11 minecraft:black_concrete hollow
fill -14 144 10 14 158 10 minecraft:iron_block
fill -11 150 -3 -9 152 -3 minecraft:sea_lantern
fill -6 150 -3 -4 152 -3 minecraft:sea_lantern
fill -1 150 -3 1 152 -3 minecraft:sea_lantern
fill 4 150 -3 6 152 -3 minecraft:sea_lantern
fill 9 150 -3 11 152 -3 minecraft:sea_lantern
fill 8 149 -1 12 153 -1 minecraft:black_concrete
fill 3 149 -1 7 153 -1 minecraft:red_stained_glass
fill -1 150 -1 1 152 -1 minecraft:polished_blackstone_slab[type=bottom]
fill -7 149 -1 -3 153 -1 minecraft:blue_stained_glass_pane[east=true,west=true]
EOF
fi
if [[ "$suite" == edit ]]; then
    # Repeated native Minecraft edits in the sealed Cornell box. Changing its
    # light source preserves the geometry and camera while altering radiance.
    echo 'schedule function prism:qa_dim 100t' >> "$fun/qa_flight.mcfunction"
    cat > "$fun/qa_dim.mcfunction" <<'EOF'
fill -71 76 -50 -69 76 -48 minecraft:white_concrete
schedule function prism:qa_lit 100t
EOF
    cat > "$fun/qa_lit.mcfunction" <<'EOF'
fill -71 76 -50 -69 76 -48 minecraft:sea_lantern
schedule function prism:qa_dim 100t
EOF
fi
echo "$tier" > "$game/minecraftue-quality.txt"
if [[ "$suite" == weather ]]; then
    cp "$out/weather-graphics.txt" "$game/minecraftue-graphics.txt"
elif [[ "${2:-}" == preset || "$suite" == noise || "$suite" == poses ]]; then
    # A preset run keeps the user's overrides, including an explicit voxelGi=1.
    # Named A/B passes instead select their backend through VoxelModes in shot.ini.
    if [[ -s "$run/minecraftue-graphics.txt" ]]; then
        cp "$run/minecraftue-graphics.txt" "$game/"
    else
        : > "$game/minecraftue-graphics.txt"
    fi
else
    cat > "$game/minecraftue-graphics.txt" <<'EOF'
dynamicRes=0
hardwareLighting=2
hardwareGi=1
hardwareReflections=1
highVisualOneFrameThreadLag=0
regionEdge=4
EOF
fi
if [[ "$suite" == optics ]]; then
    echo 'localExposure=0' >> "$game/minecraftue-graphics.txt"
fi
if [[ -n "${VG_BENCH_SCALE:-}" ]]; then
    echo "renderScale=$VG_BENCH_SCALE" >> "$game/minecraftue-graphics.txt"
fi
cp "$game/minecraftue-graphics.txt" "$out/requested.txt"
printf 'tier=%s\nextraCommands=%s\n' "$tier" "${VG_BENCH_CVARS:-}" > "$out/launch.txt"
if [[ "${2:-}" == preset ]]; then
    # Record the expected default without forcing a mode. Older captures used DDA.
    printf 'defaultSoftwareGi=lumen\n' >> "$out/launch.txt"
fi
if [[ "$suite" == noise && -n "$noise_ref" ]]; then
    for item in views.csv requested.txt launch.txt; do
        if ! cmp -s "$out/$item" "$noise_ref/$item"; then
            echo "Different $item in the requested noise reference." >&2
            exit 1
        fi
    done
fi
cat > "$out/init.gradle" <<'EOF'
allprojects {
    afterEvaluate {
        // Loom resolves and sets the process working directory in exec().
        // Point its run configuration at the clone as well as --gameDir, so
        // repeated tests do not rotate the interactive client's logs.
        def loomSettings = project.extensions.findByName('loom')
        if (loomSettings != null) {
            loomSettings.runConfigs.named('client').configure {
                runDirectory.set(project.file(System.getenv('VG_BENCH_DIR')))
            }
        }
        tasks.matching { it.name == 'runClient' }.configureEach {
            if (System.getenv('VG_WEATHER_PROFILE') == '1') {
                maxHeapSize = '2250m'
            }
            systemProperty 'minecraftue.profileVoxels', 'true'
            args '--gameDir', System.getenv('VG_BENCH_DIR'), '--quickPlaySingleplayer', 'PrismBench'
        }
    }
}
EOF
export VG_BENCH_DIR="$game"
port=$((39500 + RANDOM % 500))
record_power() {
    date -u +%FT%TZ
    pmset -g batt
}
record_power > "$out/power.txt"
next_power=$((SECONDS + 30))
probes="$(bash "$project/EnginePatches/PrepareMetalProbes.sh" "$engine" "$project/Intermediate")"
MCUE_METAL_PROBE_DIR="$probes" "$editor" "$project/MinecraftUEViewer.uproject" -game -RenderOffscreen \
    -unattended -nosound -NoCrashDialog -noraytracing -windowed -ForceRes -ResX=1280 -ResY=720 \
    -NoSplash -NoLiveCoding -NoEnginePlugins -EnablePlugins=ProceduralMeshComponent,Niagara,EnhancedInput,MinecraftAnvil,MinecraftVoxelClipmap \
    ${weather_user_dir:+"$weather_user_dir"} "-BridgeShotConfig=$out/shot.ini" "-BridgePort=$port" "-ABSLOG=$out/ue.log" \
    "-BridgeQualityFile=$game/minecraftue-quality.txt" "-BridgeAtlasCacheRoot=$game/minecraftue-atlas-cache" \
    "-BridgeRegionStatsFile=$out/region.txt" -csvCategories=RHI \
    -ExecCmds="r.GPUCsvStatsEnabled 1,t.MaxFPS 0,r.VSync 0,r.DynamicRes.OperationMode 0,r.OneFrameThreadLag 0${VG_BENCH_CVARS:+,$VG_BENCH_CVARS}" \
    > "$out/viewer.log" 2>&1 &
viewer=$!
trap 'kill "$viewer" 2>/dev/null || true' EXIT
# Match the weather preview deadline while Metal builds both cloud variants.
startup_seconds=600
if [[ "$suite" == weather ]]; then startup_seconds=1800; fi
deadline=$((SECONDS + startup_seconds))
# Connecting a test socket would consume the only Fabric bridge connection.
until lsof -nP -a -p "$viewer" -iTCP:"$port" -sTCP:LISTEN >/dev/null; do
    kill -0 "$viewer"
    ((SECONDS < deadline)) || exit 1
    sleep 1
done

cd "$root/fabric-bridge"
./gradlew --offline ${weather_user_dir:+--max-workers=1} -I "$out/init.gradle" runClient -Pminecraft_version=26.2 -PclipmapRequestedNearRd=12 "-PbridgePort=$port" \
    -PexternalRenderer -PsingleWindow "-PbridgeViewerPid=$viewer" > "$out/mc.log" 2>&1 &
client=$!
deadline=$((SECONDS + 1800))
while kill -0 "$viewer" 2>/dev/null; do
    if ((SECONDS >= next_power)); then
        record_power >> "$out/power.txt"
        next_power=$((SECONDS + 30))
    fi
    # Simultaneous game clients can also exhaust unified memory during readback.
    # Only stop the viewer started by this script, never the other process.
    if pgrep -x UnrealEditor | grep -vx "$viewer" >/dev/null; then
        date -u +%FT%TZ >> "$out/other-editor.txt"
        echo "Another UnrealEditor started. Abandoning this capture." >&2
        exit 1
    fi
    if ! kill -0 "$client" 2>/dev/null && [[ ! -s "$out/DONE.txt" ]]; then
        # UE may still be flushing a long CSV after closing the bridge.
        if [[ "$suite" == weather && -s "$out/frames.csv" ]]; then
            sleep 1
            continue
        fi
        tail -15 "$out/mc.log"
        exit 1
    fi
    ((SECONDS < deadline)) || exit 1
    sleep 1
done
trap - EXIT
wait "$viewer"
wait "$client"
record_power >> "$out/power.txt"
cp "$game/minecraftue-quality.txt.effective" "$out/effective.txt"
if [[ "$suite" == weather ]]; then
    python3 -B "$project/Scripts/profile_prism_weather.py" report "$out" "${2:-physical}"
    exit
fi
measure_noise=0
if [[ "$suite" == noise ]] && { [[ -n "$noise_ref" ]] || grep -q '"glossy16"' "$out/benchmark.json"; }; then
    measure_noise=1
fi
if [[ "$suite" == edit || "$suite" == filter || "$suite" == bounce || "$suite" == sky || "$suite" == settle || "$suite" == tunnel || "$suite" == optics || "$suite" == shore || "$measure_noise" == 1 ]]; then
    xcrun swiftc -O -module-cache-path "$out/../swift-modules" "$root/tools/voxel_gi_images.swift" -o "$out/image-metrics"
    if [[ "$measure_noise" == 1 && -n "$noise_ref" ]]; then
        "$out/image-metrics" "$out" "$noise_ref" > "$out/image-metrics.csv"
    else
        "$out/image-metrics" "$out" > "$out/image-metrics.csv"
    fi
fi
python3 "$root/tools/voxel_gi_profile.py" report "$out"
