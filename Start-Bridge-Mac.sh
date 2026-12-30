#!/bin/bash
set -euo pipefail

root="$(cd "$(dirname "$0")" && pwd)"
engine="${UE_ROOT:-$HOME/Downloads/UnrealEngine-5.8.4-release}/Engine"
editor="$engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor"
project="$root/ue-renderer/MinecraftUEViewer.uproject"
content="$root/ue-renderer/Content/Bridge"
# Keep the existing Mac 26.2 instance and the newer versions' saves separate.
mc_version="${VG_MINECRAFT_VERSION:-26.2}"
if [[ ! "$mc_version" =~ ^[0-9]+\.[0-9]+(\.[0-9]+)?$ || ! -f "$root/fabric-bridge/targets/$mc_version/gradle.properties" ]]; then
    echo "Unsupported Minecraft version: $mc_version" >&2
    exit 1
fi
run="$root/fabric-bridge/run-mc$mc_version"
if [[ "$mc_version" == 26.2 ]]; then run="$root/fabric-bridge/run"; fi
logs="$root/ue-renderer/Saved/Logs"

# Keep overrides local to this UE process and its one startup retry.
for option in "$@"; do
    case "$option" in
        -BridgeNoClipmap) ;; # Skip distant terrain for this launch only.
        -VoxCloud=auto|-VoxCloud=humilis|-VoxCloud=congestus|-VoxCloud=sc|-VoxCloud=ac|-VoxCloud=ns|-VoxCloud=cb|-VoxCloud=ci|-VoxCloud=clear|-VoxCloud=legacy) ;;
        -VoxWeather=live|-VoxWeather=clear|-VoxWeather=rain|-VoxWeather=storm) ;;
        -VoxCyclone=auto|-VoxCyclone=off|-VoxCyclone=depression|-VoxCyclone=typhoon|-VoxCyclone=mature|-VoxCyclone=decay) ;;
        -VoxCloudScaleMode=[01]|-VoxLocalClouds=[01]|-VoxCloudValley=[01]|-VoxCloudAdaptive=[01]|-VoxCloudAdaptive=preview) ;;
        -VoxCloudSeed=*)
            seed=${option#*=}
            if [[ ! "$seed" =~ ^[0-9]{1,5}$ ]] || (( 10#$seed > 65535 )); then
                echo "VoxCloudSeed must be an integer in 0..65535" >&2
                exit 2
            fi ;;
        *) echo "Unknown launch option: $option" >&2; exit 2 ;;
    esac
done

if [[ -z "${DEVELOPER_DIR:-}" && -d /Applications/Xcode.app ]]; then
    export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
fi
xcodebuild -version
if ! xcrun --sdk macosx metal --version >/dev/null; then
    echo "VoxGlint: Metal compiler is not usable. To install a missing toolchain, run: xcodebuild -downloadComponent MetalToolchain" >&2
    exit 1
fi
if [[ -z "${JAVA_HOME:-}" && -x "$HOME/.local/share/voxglint/jdk-25-arm64/Contents/Home/bin/java" ]]; then
    export JAVA_HOME="$HOME/.local/share/voxglint/jdk-25-arm64/Contents/Home"
fi
bash "$root/ue-renderer/EnginePatches/Apply.sh" "$(dirname "$engine")"
bash "$root/ue-renderer/EnginePatches/ApplyMetalTiming.sh" "$(dirname "$engine")"
if [[ ! -x "$engine/Binaries/Mac/ShaderCompileWorker" ]]; then
    "$engine/Build/BatchFiles/Mac/Build.sh" ShaderCompileWorker Mac Development -NoUBA
fi
"$engine/Build/BatchFiles/Mac/Build.sh" MinecraftUEViewerEditor Mac Development -NoUBA "-Project=$project"

mkdir -p "$logs" "$run"
common=("$project" -unattended -nosplash -nosound -nop4 -NullRHI -NoLiveCoding -NoEnginePlugins)
materials=(M_EpicCloudLayers MI_EpicCloudLayers M_McStockCloudVolume MI_McStockCloudVolume M_McSkyDome T_WaterFoamLace T_WaterFoamMicro)
niagara=(NS_McUnderwaterPlankton NS_McWaterBubbles NS_McWaterfallMist NS_McRainCrown NS_McWaterEntrySplash)
plugins=ProceduralMeshComponent,Niagara,MinecraftAnvil,MinecraftVoxelClipmap
for asset in "${materials[@]}"; do
    if [[ ! -f "$content/$asset.uasset" ]]; then
        "$editor" "${common[@]}" -run=pythonscript "-ABSLOG=$logs/PrepareMaterials.log" \
            "-script=$root/ue-renderer/Scripts/prepare_renderer_assets.py" "-EnablePlugins=PythonScriptPlugin,EditorScriptingUtilities,$plugins"
        break
    fi
done
for asset in "${niagara[@]}"; do
    if [[ ! -f "$content/$asset.uasset" ]]; then
        "$editor" "${common[@]}" -run=BridgeWaterAssets "-EnablePlugins=$plugins" "-ABSLOG=$logs/PrepareNiagara.log"
        break
    fi
done
for asset in "${materials[@]}" "${niagara[@]}"; do
    if [[ ! -f "$content/$asset.uasset" ]]; then
        echo "VoxGlint: failed to prepare $content/$asset.uasset. Check the preparation logs in $logs." >&2
        exit 1
    fi
done

if [[ "${VG_PERF:-1}" != 0 ]] && command -v python3 >/dev/null; then
    if session_dir=$(python3 -B "$root/tools/session_perf.py" start --parent "$$" --game "$run" --version "$mc_version"); then
        export VOXGLINT_SESSION_DIR="$session_dir"
        echo "VoxGlint P95 · $session_dir/report.html"
    else
        echo "VoxGlint session index unavailable. Continuing without capture." >&2
    fi
fi

start_viewer() {
    local probe_dir="" metalfx_arg=""
    if [[ "${VG_METALFX:-0}" == 1 ]]; then
        metalfx_arg="-BridgeMetalFX"
    fi
    if [[ "${VG_METAL_PROBES:-1}" == 1 ]]; then
        probe_dir=$(bash "$root/ue-renderer/EnginePatches/PrepareMetalProbes.sh" "$engine" "$root/ue-renderer/Intermediate") || return 1
    fi
    MCUE_METAL_PROBE_DIR="$probe_dir" \
    "$editor" "$project" -game -windowed -ResX=1280 -ResY=720 -NoSplash -noraytracing -NoLiveCoding -NoEnginePlugins -EnablePlugins=ProceduralMeshComponent,Niagara,EnhancedInput,MinecraftAnvil,MinecraftVoxelClipmap -BridgeCpuHud ${metalfx_arg:+"$metalfx_arg"} "-ABSLOG=$logs/MinecraftUEViewer.log" \
        "-BridgeQualityFile=$run/minecraftue-quality.txt" "-BridgeAtlasCacheRoot=$run/minecraftue-atlas-cache" "$@" &
    viewer=$!
    # A TCP probe would occupy the game's one bridge connection.
    echo "VoxGlint 正在启动 UE，首次加载会编译着色器。窗口就绪后自动启动 Minecraft。"
    local started=$SECONDS
    deadline=$((SECONDS + 1800))
    until lsof -nP -a -p "$viewer" -iTCP:39182 -sTCP:LISTEN >/dev/null; do
        if ! kill -0 "$viewer" 2>/dev/null; then
            echo "UnrealEditor exited before opening the bridge port." >&2
            return 1
        fi
        if (( SECONDS > started && (SECONDS - started) % 30 == 0 )); then
            echo "VoxGlint 正在等待 UE 就绪，已用 $((SECONDS - started)) 秒。日志在 $logs/MinecraftUEViewer.log"
        fi
        if (( SECONDS >= deadline )); then
            echo "Timed out waiting for the UE bridge on port 39182. Check ue-renderer/Saved/Logs." >&2
            return 1
        fi
        sleep 1
    done
    # UE can close its viewport on the first tick, shortly after opening the socket.
    sleep 3
    kill -0 "$viewer" 2>/dev/null
}

viewer=
trap 'if [[ -n "${VOXGLINT_SESSION_DIR:-}" ]]; then : > "$VOXGLINT_SESSION_DIR/stop"; fi; if [[ -n "$viewer" ]]; then kill "$viewer" 2>/dev/null || true; fi' EXIT
if ! start_viewer "$@"; then
    if kill -0 "$viewer" 2>/dev/null; then exit 1; fi
    echo "UE closed during startup. Reopening the game window once." >&2
    start_viewer "$@" || exit 1
fi
echo "UE window started. Loading Minecraft in the background."
cd "$root/fabric-bridge"
# Launch from an installed client without waiting for remote language
# packs. Fresh installs still use Loom's regular asset provisioning.
if [[ "${VG_CACHED_LAUNCH:-0}" == 1 ]]; then
    ./gradlew --offline --max-workers=2 runClient -x downloadAssets "-Pminecraft_version=$mc_version" -PexternalRenderer -PsingleWindow "-PbridgeViewerPid=$viewer"
else
    ./gradlew runClient "-Pminecraft_version=$mc_version" -PexternalRenderer -PsingleWindow "-PbridgeViewerPid=$viewer"
fi
