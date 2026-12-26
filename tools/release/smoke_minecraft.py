"""Run the real release JAR with a fresh game directory and an installed or shared Shipping renderer."""

import argparse
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
import platform
from pathlib import Path
import re
import shutil
import subprocess
import time
import uuid
from zipfile import BadZipFile, ZipFile

from PIL import ImageGrab
import psutil

from loading_capture import LoadingCapture, LoadingScreenMatcher
from minecraft_fixture import (DATA_FORMAT_1201, DISCONNECT_WORLD, END_MARKER, FEATURE_WORLD, OVERWORLD_MARKER,
                               copy_world, last_played_ms, level_data, prepare_feature_world, verify_legacy_item)
from package_renderer import MANIFEST, SHIPPING_EXE, sha256
from runtime_status import FEATURE_DEFAULTS, matches_status, read_status, require


def client_profile(args):
    profile_file = args.minecraft / "versions" / args.profile / (args.profile + ".json")
    profile = json.loads(profile_file.read_text(encoding="utf-8-sig"))
    if profile.get("inheritsFrom") or profile.get("mainClass") != "net.fabricmc.loader.impl.launch.knot.KnotClient":
        raise ValueError("Supply an installed, merged Fabric client profile")
    client = profile.get("jar", args.profile)
    return profile, (args.minecraft / "versions" / client / (client + ".jar")).resolve(strict=True)


def verify_target(args):
    _, client = client_profile(args)
    with ZipFile(client) as game, ZipFile(args.jar) as bridge:
        version = json.loads(game.read("version.json"))
        target = json.loads(bridge.read("fabric.mod.json"))["depends"]["minecraft"]
    if version["id"] != target:
        raise ValueError(f"Fabric profile runs Minecraft {version['id']}, bridge requires {target}")
    if getattr(args, "save", None) is not None:
        data_version = level_data(args.save)["DataVersion"][1]
        if data_version > version["world_version"]:
            raise ValueError(f"Save DataVersion {data_version} is newer than Minecraft {target}")
    pack = version["pack_version"]
    if "data" in pack:
        return pack["data"]
    return [pack["data_major"], pack["data_minor"]]


def verify_shared_renderer(args):
    # A manual directory bypasses the in-game installer. Check the same pairing metadata
    # and record the Shipping binary identity so independent runs can be compared.
    def fields(raw):
        return dict(line.split("=", 1) for line in raw.decode("ascii").splitlines() if "=" in line)

    with ZipFile(args.jar) as bridge:
        release = bridge.read("assets/minecraft_ue_bridge/renderer-release.properties")
    manifest = (args.renderer / MANIFEST).read_bytes()
    pair, package = fields(release), fields(manifest)
    digest = hashlib.sha256(manifest).hexdigest()
    if (package.get("schema") != "1" or package.get("platform") != "windows-x64"
            or args.version != pair.get("rendererVersion", pair["version"]) or package["version"] != args.version
            or package["protocol"] != pair["protocol"] or pair.get("manifestSha256", digest) != digest):
        raise ValueError("Shared renderer manifest does not match the bridge release")
    exe = (args.renderer / SHIPPING_EXE).resolve(strict=True)
    binary = sha256(exe)
    if package["file." + SHIPPING_EXE] != f"{exe.stat().st_size}:{binary}":
        raise ValueError("Shared renderer executable differs from its manifest")
    return {"executable": str(exe), "sha256": binary, "manifestSha256": digest}


def client_jvm_options(profile, tmp):
    """Use the installed client's JVM contract, keeping the test classpath and working tree isolated."""
    options = ["--enable-native-access=ALL-UNNAMED"]
    declared = profile.get("arguments", {}).get("jvm", [])
    major = profile.get("javaVersion", {}).get("majorVersion", 0)
    export = "java.base/jdk.internal.misc=ALL-UNNAMED"
    # Only forward the native runtime settings. Never execute arbitrary profile options or agents.
    for index, option in enumerate(declared):
        if not isinstance(option, str):
            continue
        if option == "--sun-misc-unsafe-memory-access=allow" and major >= 23:
            options.append(option)
        elif re.fullmatch(r"-XX:StackShadowPages=\d+", option):
            options.append(option)
        elif (option == "--add-exports=" + export or
              option == "--add-exports" and declared[index + 1:index + 2] == [export]):
            options.extend(["--add-exports", export])
        else:
            path = re.fullmatch(r"-D(java\.library\.path|jna\.tmpdir|org\.lwjgl\.system\.SharedLibraryExtractPath|"
                                r"io\.netty\.native\.workdir)=\$\{natives_directory\}(?:/(java|jna|lwjgl|netty))?", option)
            if path:
                directory = tmp / (path[2] or "")
                directory.mkdir(parents=True, exist_ok=True)
                options.append(f"-D{path[1]}={directory}")
    return options


def game_command(args, game, save_name=FEATURE_WORLD):
    profile, client = client_profile(args)
    libraries = []
    for library in profile["libraries"]:
        rules = library.get("rules")
        if rules:
            action = "disallow"
            for rule in rules:
                os_rule = rule.get("os", {})
                if rule.get("features") or os_rule.get("name", "windows") != "windows":
                    continue
                if os_rule.get("arch", "x86_64") not in {"amd64", "x86_64"}:
                    continue
                if "version" in os_rule and not re.search(os_rule["version"], platform.version()):
                    continue
                action = rule["action"]
            if action != "allow":
                continue
        group, artifact, version, *classifier = library["name"].split(":")
        name = artifact + "-" + version + ("-" + classifier[0] if classifier else "") + ".jar"
        default = "/".join([group.replace(".", "/"), artifact, version, name])
        location = library.get("downloads", {}).get("artifact", {}).get("path", default)
        libraries.append(str((args.minecraft / "libraries" / location).resolve(strict=True)))
    libraries.append(str(client))
    assets = (args.minecraft / "assets").resolve(strict=True)
    asset_index = profile["assetIndex"]["id"]
    (assets / "indexes" / (asset_index + ".json")).resolve(strict=True)
    tmp = game / "temp"
    tmp.mkdir(exist_ok=True)
    options = client_jvm_options(profile, tmp)
    if getattr(args, "renderer", None) is not None:
        options.append("-Dminecraftue.renderer.directory=" + str(args.renderer.resolve(strict=True)))
    command = [str(args.java), "-Xmx3G", "-Dfile.encoding=UTF-8", *options,
            "-Djava.io.tmpdir=" + str(tmp),
            "-cp", os.pathsep.join(libraries), profile["mainClass"], "--username", "VoxGlintQA",
            "--uuid", uuid.uuid4().hex, "--accessToken", "0", "--userType", "legacy",
            "--version", args.profile, "--versionType", "release", "--gameDir", str(game),
            "--assetsDir", str(assets), "--assetIndex", asset_index, "--width", "960", "--height", "540"]
    if save_name is not None:
        command += ["--quickPlaySingleplayer", save_name]
    return command


class Windows:
    EXTENDED_FRAME_BOUNDS = 9
    CLOAKED = 14

    def __init__(self):
        self.api = ctypes.WinDLL("user32", use_last_error=True)
        self.dwm = ctypes.WinDLL("dwmapi")
        self.api.GetForegroundWindow.restype = wintypes.HWND
        self.api.IsWindowVisible.argtypes = (wintypes.HWND,)
        self.api.IsWindowEnabled.argtypes = (wintypes.HWND,)
        self.api.IsIconic.argtypes = (wintypes.HWND,)
        self.api.GetWindowRect.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.RECT))
        self.api.GetClientRect.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.RECT))
        self.api.ClientToScreen.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.POINT))
        self.api.SetThreadDpiAwarenessContext.argtypes = (ctypes.c_void_p,)
        self.api.SetThreadDpiAwarenessContext.restype = ctypes.c_void_p
        self.dwm.DwmGetWindowAttribute.argtypes = (wintypes.HWND, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD)
        self.dwm.DwmGetWindowAttribute.restype = wintypes.LONG
        self.api.PostMessageW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
        self.api.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
        self.callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        self.api.EnumWindows.argtypes = (self.callback, wintypes.LPARAM)

    def visible(self, pid):
        results = []
        @self.callback
        def collect(window, _):
            owner = wintypes.DWORD()
            self.api.GetWindowThreadProcessId(window, ctypes.byref(owner))
            if (owner.value != pid or not self.api.IsWindowVisible(window)
                    or not self.api.IsWindowEnabled(window) or self.api.IsIconic(window)):
                return True
            cloaked = wintypes.DWORD()
            if (self.dwm.DwmGetWindowAttribute(window, self.CLOAKED, ctypes.byref(cloaked), ctypes.sizeof(cloaked)) == 0
                    and cloaked.value):
                return True
            rect = wintypes.RECT()
            # DWM supplies physical screen coordinates for capture on DPI-scaled displays.
            rect_status = self.dwm.DwmGetWindowAttribute(window, self.EXTENDED_FRAME_BOUNDS, ctypes.byref(rect), ctypes.sizeof(rect))
            if rect_status != 0 and not self.api.GetWindowRect(window, ctypes.byref(rect)):
                return True
            if rect.right - rect.left >= 360 and rect.bottom - rect.top >= 240:
                results.append((window, [rect.left, rect.top, rect.right, rect.bottom]))
            return True
        self.api.EnumWindows(collect, 0)
        return results

    def client_frame(self, window):
        if self.api.GetForegroundWindow() != window:
            return None
        context = self.api.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))  # Per-monitor v2.
        try:
            rect = wintypes.RECT()
            origin = wintypes.POINT()
            if not self.api.GetClientRect(window, ctypes.byref(rect)) or not self.api.ClientToScreen(window, ctypes.byref(origin)):
                return None
            if rect.right < 360 or rect.bottom < 240:
                return None
            bounds = (origin.x, origin.y, origin.x + rect.right, origin.y + rect.bottom)
            image = ImageGrab.grab(bbox=bounds, all_screens=True)
        finally:
            if context:
                self.api.SetThreadDpiAwarenessContext(context)
        return image if self.api.GetForegroundWindow() == window and self.api.IsWindowVisible(window) else None

    def screenshot(self, window, rect, path):
        if self.api.GetForegroundWindow() != window:
            return None
        image = ImageGrab.grab(bbox=(rect[0] + 32, rect[1] + 70, rect[2] - 32, rect[3] - 32), all_screens=True)
        image.save(path)
        gray = image.convert("L")
        histogram = gray.histogram()
        bright = sum(histogram[12:]) / sum(histogram)
        return round(bright, 4)

    def close(self, window):
        if not self.api.PostMessageW(window, 0x0010, 0, 0):
            raise ctypes.WinError(ctypes.get_last_error())


def wait_for(client, action, description, timeout=180, interval=0.25):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if client.poll() is not None:
            raise RuntimeError(f"Minecraft exited with {client.returncode} while waiting for {description}")
        result = action()
        if result:
            return result
        time.sleep(interval)
    raise TimeoutError(f"Timed out waiting for {description}")


def capture_renderer(client, renderer, windows, path, minimum_lit=0.02):
    deadline = time.monotonic() + 12
    last_dark = None
    capture_error = None
    while time.monotonic() < deadline:
        if client.poll() is not None or not renderer.is_running():
            raise RuntimeError("A release process stopped before renderer frame verification")
        presenting = windows.visible(renderer.pid)
        if len(presenting) == 1:
            try:
                lit = windows.screenshot(*presenting[0], path)
            except OSError as failure:
                capture_error = str(failure)
            else:
                if lit is not None:
                    if lit >= minimum_lit:
                        return lit, "verified", None
                    last_dark = lit
        time.sleep(0.25)
    if last_dark is not None:
        raise RuntimeError(f"Renderer foreground pixels remained black ({last_dark:.1%} lit)")
    if capture_error:
        return None, "desktop-capture-unavailable", capture_error
    return None, "renderer-not-foreground", None


def runtime_evidence(client, child, effective, output, name, condition, description, timeout):
    status = None

    def probe():
        nonlocal status
        if not child.is_running():
            raise RuntimeError(f"Renderer exited while waiting for {description}")
        try:
            text, fields = read_status(effective)
        except (FileNotFoundError, PermissionError):
            return None
        if fields.get("RendererPid") != str(child.pid):
            return None
        status = text
        return fields if condition(fields) else None

    try:
        return wait_for(client, probe, description, timeout)
    finally:
        if status:
            (output / f"{name}.effective").write_text(status, encoding="utf-8")


def positive_count(fields, name):
    value = fields.get(name, "0")
    return value.isdecimal() and int(value) > 0


def verify_world_features(client, child, windows, args, log):
    defaults = {
        "RequestedUpscaler": "TSR", "RenderedUpscaler": "TSR", "FrameGenMultiplier": 0,
        **FEATURE_DEFAULTS,
    }
    effective = args.game / "minecraftue-quality.txt.effective"

    def logged(marker):
        return marker in log.read_text(encoding="utf-8", errors="replace")

    wait_for(client, lambda: logged(OVERWORLD_MARKER), "copied world's Overworld command", timeout=35)
    overworld = runtime_evidence(
        client, child, effective, args.output, "overworld-cold-clipmap",
        lambda fields: (not logged(END_MARKER) and matches_status(fields, {"SceneDimension": 0, "ClipmapSettingsReceived": 1})
                        and all(positive_count(fields, key) for key in (
                            "ClipmapVisibleTiles", "ClipmapParsedChunks", "ClipmapResidentBytes"))),
        "visible Overworld clipmap tiles parsed from an uncached save", timeout=80)
    require(overworld, **defaults)
    if "ClipmapCachedChunks" not in overworld:
        raise RuntimeError("Missing clipmap cache counters")

    wait_for(client, lambda: logged(END_MARKER), "real server teleport to the End", timeout=125)
    # Both 1.20.1 and 1.21.1 predate native End flashes. The isolated server triggers real lightning there.
    lightning = args.end_lightning
    end = runtime_evidence(
        client, child, effective, args.output, "end-lightning" if lightning else "end-natural-flash",
        lambda fields: fields.get("SceneDimension") == "2" and positive_count(fields, "EndFlashBursts"),
        "an End lightning flash" if lightning else "a natural End sky flash in the renderer", timeout=90)
    require(end, **defaults)
    lit, capture_status, capture_error = capture_renderer(
        client, child, windows, args.output / "end-renderer.png", minimum_lit=0.002)
    return {
        "overworld": {
            "source": "unique copy of the fixture's existing Anvil regions", "dimension": overworld["SceneDimension"],
            "settingsReceived": overworld["ClipmapSettingsReceived"], "visibleTiles": int(overworld["ClipmapVisibleTiles"]),
            "parsedChunks": int(overworld["ClipmapParsedChunks"]), "cachedChunks": int(overworld["ClipmapCachedChunks"]),
            "residentBytes": int(overworld["ClipmapResidentBytes"]), "defaults": {key: overworld[key] for key in FEATURE_DEFAULTS},
        },
        "end": {
            "dimension": end["SceneDimension"], "serverTeleport": True,
            ("lightningBursts" if lightning else "naturalFlashBursts"): int(end["EndFlashBursts"]),
            "screenLitFraction": lit, "screenCaptureStatus": capture_status, "screenCaptureError": capture_error,
        },
    }


def verify_shutdown(log, client_jar, save, close_requested_ms):
    _, stopped, shutdown = log.rpartition("Stopping!")
    if not stopped:
        raise RuntimeError("Minecraft shutdown was not observed")
    marker = "All dimensions are saved"
    # 26.3 removed the aggregate message. Keep it mandatory on clients which still emit it.
    with ZipFile(client_jar) as client:
        has_marker = marker.encode("ascii") in client.read("net/minecraft/server/MinecraftServer.class")
    if has_marker:
        if marker not in shutdown:
            raise RuntimeError("Minecraft closed before the single-player world finished saving")
        return {"allDimensionsSaved": True}
    dimensions = set(re.findall(r"Saving chunks for level [^\n]+/(minecraft:[a-z_]+)", shutdown))
    if "Saving worlds" not in shutdown or not {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"} <= dimensions:
        raise RuntimeError(f"Incomplete dimension save log on shutdown: {sorted(dimensions)}")
    last_played = last_played_ms(save)
    if last_played < close_requested_ms:
        raise RuntimeError("The copied world's level.dat was not updated during shutdown")
    return {"savedDimensions": sorted(dimensions), "closeRequestedMs": close_requested_ms, "lastPlayedMs": last_played}


def run_case(args, windows, phase):
    game = args.game
    shared = verify_shared_renderer(args) if getattr(args, "renderer", None) is not None else None
    exe = (Path(shared["executable"]) if shared else
           (game / "voxglint-renderers" / args.version / SHIPPING_EXE).resolve(strict=True))
    child = None
    log = args.output / f"{phase}.log"
    title_startup = phase == "startup-title"
    # Quick Play skips TitleScreen, which is the regular entry point to the VoxGlint loading UI.
    loader = LoadingCapture(args.loading_matcher, args.output / f"{phase}-loading-credits.png") if title_startup else None
    save = None if title_startup else (FEATURE_WORLD if phase == "graceful-exit" else DISCONNECT_WORLD)
    interval = 0.06 if loader else 0.25
    with log.open("wb") as stream:
        client = subprocess.Popen(game_command(args, game, save), cwd=game, stdout=stream, stderr=subprocess.STDOUT)
        try:
            def renderer_pid():
                text = log.read_text(encoding="utf-8", errors="replace")
                if loader and "handed off presentation" not in text:
                    loader.poll(windows, client.pid)
                match = re.search(r"launched renderer PID (\d+)", text, re.I)
                return int(match.group(1)) if match else None
            launched = psutil.Process(wait_for(client, renderer_pid, "managed renderer launch", interval=interval))
            if Path(launched.exe()).resolve() != exe or launched.ppid() != client.pid:
                raise RuntimeError("Renderer was not launched from the specified installation by this test game")
            child = launched

            def handoff():
                text = log.read_text(encoding="utf-8", errors="replace")
                presenting = windows.visible(child.pid)
                if re.search(r"phase=(?:PREPARE_SCENE|WAIT_FOREGROUND) .*focus=RENDERER\b", text):
                    raise RuntimeError("UE took foreground before the Minecraft window grant")
                if "phase=DETACH " in text:
                    raise RuntimeError("Window handoff was withdrawn before completion. See " + str(log))
                if "handed off presentation" in text:
                    if not windows.visible(client.pid) and len(presenting) == 1:
                        return presenting[0]
                elif loader:
                    loader.poll(windows, client.pid)
                return None

            hwnd, bounds = wait_for(client, handoff, "UE window handoff", interval=interval)
            result = {"minecraftPid": client.pid, "rendererPid": child.pid, "visibleRendererWindows": 1,
                      "visibleMinecraftWindowsDuringHandoff": 0, "rendererBounds": bounds}
            if shared:
                result["sharedRenderer"] = shared
            if loader:
                loading = loader.result()
                (args.output / f"{phase}-loading-credits.json").write_text(
                    json.dumps(loading, indent=2) + "\n", encoding="utf-8")
                print(f"{phase} loading credits: {loading['status']}", flush=True)
                result["loadingScreen"] = loading
                if loading["status"] != "verified":
                    raise RuntimeError(f"Title startup did not verify the VoxGlint loading screen: {loading['status']}")
                # Let the user-operable title frame settle before treating WM_CLOSE as a normal exit.
                time.sleep(2)
            else:
                wait_for(client, lambda: re.search(r"logged in with entity id|joined the game",
                                                   log.read_text(encoding="utf-8", errors="replace")),
                         "copied single-player world login", timeout=120)
                lit, capture_status, capture_error = capture_renderer(
                    client, child, windows, args.output / f"{phase}-renderer.png")
                confirmed = windows.visible(child.pid)
                if len(confirmed) != 1 or windows.visible(client.pid):
                    raise RuntimeError("Single-window handoff did not persist after joining the world")
                hwnd, bounds = confirmed[0]
                result.update(rendererBounds=bounds, copiedWorldJoined=True, screenLitFraction=lit,
                              screenCaptureStatus=capture_status)
                if capture_error:
                    result["screenCaptureError"] = capture_error
            if phase == "unexpected-disconnect":
                child.kill()
                child.wait(timeout=15)
                def restored_native():
                    if "restored the native Minecraft window" in log.read_text(encoding="utf-8", errors="replace"):
                        return windows.visible(client.pid)
                    return None

                native = wait_for(client, restored_native, "native Minecraft restoration", timeout=45)
                if len(native) != 1:
                    raise RuntimeError(f"Expected one restored Minecraft window, found {len(native)}")
                result["restoredMinecraftWindows"] = 1
                result["restoredMinecraftBounds"] = native[0][1]
                close_requested_ms = time.time_ns() // 1_000_000
                windows.close(native[0][0])
            else:
                if not title_startup:
                    result["worldFeatures"] = verify_world_features(client, child, windows, args, log)
                close_requested_ms = time.time_ns() // 1_000_000
                windows.close(hwnd)
                result["rendererExitCode"] = int(child.wait(timeout=50))
                if result["rendererExitCode"] != 0:
                    raise RuntimeError(f"Expected graceful renderer exit, observed {result['rendererExitCode']}")
            result["minecraftExitCode"] = client.wait(timeout=60)
            final_log = log.read_text(encoding="utf-8", errors="replace")
            if result["minecraftExitCode"] != 0:
                raise RuntimeError(f"Minecraft did not close normally ({result['minecraftExitCode']})")
            if not title_startup:
                _, client_jar = client_profile(args)
                result["shutdown"] = verify_shutdown(final_log, client_jar, game / "saves" / save, close_requested_ms)
                if phase == "graceful-exit" and args.data_format == DATA_FORMAT_1201:
                    result["legacyItem"] = verify_legacy_item(game / "saves" / save)
            if phase != "unexpected-disconnect" and "restored the native Minecraft window" in final_log:
                raise RuntimeError("Minecraft restored its native window during graceful renderer shutdown")
            return result
        finally:
            if child is not None and child.is_running():
                child.kill()
                child.wait(timeout=15)
            if client.poll() is None:
                client.kill()
                client.wait(timeout=15)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("java", "minecraft", "game", "jar", "save", "output"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--profile", required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--renderer", type=Path, help="Shared extracted renderer directory with Shipping manifest")
    args = parser.parse_args()
    args.game = args.game.resolve()
    args.data_format = verify_target(args)
    args.end_lightning = isinstance(args.data_format, int)
    try:
        args.loading_matcher = LoadingScreenMatcher(args.jar)
    except (BadZipFile, OSError, KeyError) as error:
        print(f"Loading texture references unavailable: {error}", flush=True)
        args.loading_matcher = None
    for config in ("minecraftue-clipmap.json", "minecraftue-quality.txt", "minecraftue-graphics.txt", "minecraftue-atlas-cache"):
        if (args.game / config).exists():
            raise ValueError(f"Use a new game directory, found {config}")
    args.output.mkdir()
    args.game.mkdir(exist_ok=True)
    mods = args.game / "mods"
    mods.mkdir()
    shutil.copy2(args.jar, mods / args.jar.name)
    saves = args.game / "saves"
    prepare_feature_world(args.save, saves / FEATURE_WORLD, args.data_format)
    copy_world(args.save, saves / DISCONNECT_WORLD)
    (args.game / "options.txt").write_text(
        "fullscreen:false\nrenderDistance:6\nsimulationDistance:5\npauseOnLostFocus:false\nonboardAccessibility:false\n",
        encoding="ascii")
    windows = Windows()
    results = {}
    for phase in ("graceful-exit", "unexpected-disconnect", "startup-title"):
        results[phase] = run_case(args, windows, phase)
        (args.output / "results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
