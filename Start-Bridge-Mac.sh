#!/bin/bash
set -euo pipefail

root="$(cd "$(dirname "$0")" && pwd)"
engine="${UE_ROOT:-$HOME/Downloads/UnrealEngine-5.8.4-release}/Engine"
editor="$engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor"
project="$root/ue-renderer/MinecraftUEViewer.uproject"
content="$root/ue-renderer/Content/Bridge"
run="$root/fabric-bridge/run"
logs="$root/ue-renderer/Saved/Logs"

if [[ -z "${DEVELOPER_DIR:-}" && -d /Applications/Xcode.app ]]; then
    export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
fi
xcodebuild -version
xcrun -sdk macosx -find metal >/dev/null
if [[ -z "${JAVA_HOME:-}" && -x "$HOME/.local/share/voxglint/jdk-25-arm64/Contents/Home/bin/java" ]]; then
    export JAVA_HOME="$HOME/.local/share/voxglint/jdk-25-arm64/Contents/Home"
fi
bash "$root/ue-renderer/EnginePatches/Apply.sh" "$(dirname "$engine")"
if [[ ! -x "$engine/Binaries/Mac/ShaderCompileWorker" ]]; then
    "$engine/Build/BatchFiles/Mac/Build.sh" ShaderCompileWorker Mac Development -NoUBA
fi
"$engine/Build/BatchFiles/Mac/Build.sh" MinecraftUEViewerEditor Mac Development -NoUBA "-Project=$project"

mkdir -p "$logs" "$run"
common=("$project" -unattended -nosplash -nosound -nop4 -NullRHI -NoLiveCoding -NoEnginePlugins)
for asset in M_EpicCloudLayers MI_EpicCloudLayers M_McSkyDome T_WaterFoamLace T_WaterFoamMicro; do
    if [[ ! -f "$content/$asset.uasset" ]]; then
        "$editor" "${common[@]}" -run=pythonscript "-ABSLOG=$logs/PrepareMaterials.log" "-script=$root/ue-renderer/Scripts/prepare_renderer_assets.py" -EnablePlugins=PythonScriptPlugin,EditorScriptingUtilities,ProceduralMeshComponent,Niagara
        break
    fi
done
for asset in NS_McUnderwaterPlankton NS_McWaterBubbles NS_McWaterfallMist NS_McRainCrown NS_McWaterEntrySplash; do
    if [[ ! -f "$content/$asset.uasset" ]]; then
        "$editor" "${common[@]}" -run=BridgeWaterAssets -EnablePlugins=ProceduralMeshComponent,Niagara "-ABSLOG=$logs/PrepareNiagara.log"
        break
    fi
done

start_viewer() {
    "$editor" "$project" -game -windowed -ResX=1280 -ResY=720 -NoSplash -noraytracing -NoLiveCoding -NoEnginePlugins -EnablePlugins=ProceduralMeshComponent,Niagara,EnhancedInput -BridgeCpuHud "-ABSLOG=$logs/MinecraftUEViewer.log" \
        "-BridgeQualityFile=$run/minecraftue-quality.txt" "-BridgeAtlasCacheRoot=$run/minecraftue-atlas-cache" &
    viewer=$!
    # A TCP probe would occupy the game's one bridge connection.
    deadline=$((SECONDS + 1800))
    until lsof -nP -a -p "$viewer" -iTCP:39182 -sTCP:LISTEN >/dev/null; do
        if ! kill -0 "$viewer" 2>/dev/null; then
            echo "UnrealEditor exited before opening the bridge port." >&2
            return 1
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
trap 'if [[ -n "$viewer" ]]; then kill "$viewer" 2>/dev/null || true; fi' EXIT
if ! start_viewer; then
    if kill -0 "$viewer" 2>/dev/null; then exit 1; fi
    echo "UE closed during startup. Reopening the game window once." >&2
    start_viewer || exit 1
fi
echo "UE window started. Loading Minecraft in the background."
cd "$root/fabric-bridge"
./gradlew runClient -PexternalRenderer -PsingleWindow "-PbridgeViewerPid=$viewer"
