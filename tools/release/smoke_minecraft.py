"""Run the real release JAR with a fresh game directory and its installed Shipping renderer."""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
import platform
from pathlib import Path
import re
import shutil
import subprocess
import time
import uuid
from zipfile import BadZipFile

from PIL import ImageGrab
import psutil

from loading_capture import LoadingCapture, LoadingScreenMatcher
from minecraft_fixture import DISCONNECT_WORLD, END_MARKER, FEATURE_WORLD, OVERWORLD_MARKER, copy_world, prepare_feature_world
from runtime_status import FEATURE_DEFAULTS, matches_status, read_status, require


def game_command(args, game, save_name=FEATURE_WORLD):
    profile_file = args.minecraft / "versions" / args.profile / (args.profile + ".json")
    profile = json.loads(profile_file.read_text(encoding="utf-8-sig"))
    if profile.get("inheritsFrom") or profile.get("mainClass") != "net.fabricmc.loader.impl.launch.knot.KnotClient":
        raise ValueError("Supply an installed, merged Fabric client profile")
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
    client = profile.get("jar", args.profile)
    libraries.append(str((args.minecraft / "versions" / client / (client + ".jar")).resolve(strict=True)))
    assets = (args.minecraft / "assets").resolve(strict=True)
    asset_index = profile["assetIndex"]["id"]
    (assets / "indexes" / (asset_index + ".json")).resolve(strict=True)
    tmp = game / "temp"
    tmp.mkdir(exist_ok=True)
    command = [str(args.java), "-Xmx3G", "--enable-native-access=ALL-UNNAMED",
            "--sun-misc-unsafe-memory-access=allow", "-Djava.io.tmpdir=" + str(tmp),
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
    end = runtime_evidence(
        client, child, effective, args.output, "end-natural-flash",
        lambda fields: fields.get("SceneDimension") == "2" and positive_count(fields, "EndFlashBursts"),
        "a natural End sky flash in the renderer", timeout=90)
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
            "dimension": end["SceneDimension"], "serverTeleport": True, "naturalFlashBursts": int(end["EndFlashBursts"]),
            "screenLitFraction": lit, "screenCaptureStatus": capture_status, "screenCaptureError": capture_error,
        },
    }


def run_case(args, windows, phase):
    game = args.game
    exe = (game / f"voxglint-renderers/{args.version}" /
           "MinecraftUEViewer/Binaries/Win64/MinecraftUEViewer-Win64-Shipping.exe").resolve(strict=True)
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
            child = psutil.Process(wait_for(client, renderer_pid, "managed renderer launch", interval=interval))
            if Path(child.exe()).resolve() != exe or child.ppid() != client.pid:
                raise RuntimeError("Renderer was not launched from this test game's verified installation")

            def handoff():
                text = log.read_text(encoding="utf-8", errors="replace")
                presenting = windows.visible(child.pid)
                if "handed off presentation" in text:
                    if not windows.visible(client.pid) and len(presenting) == 1:
                        return presenting[0]
                elif loader:
                    loader.poll(windows, client.pid)
                return None

            hwnd, bounds = wait_for(client, handoff, "UE window handoff", interval=interval)
            result = {"minecraftPid": client.pid, "rendererPid": child.pid, "visibleRendererWindows": 1,
                      "visibleMinecraftWindowsDuringHandoff": 0, "rendererBounds": bounds}
            if loader:
                loading = loader.result()
                (args.output / f"{phase}-loading-credits.json").write_text(
                    json.dumps(loading, indent=2) + "\n", encoding="utf-8")
                print(f"{phase} loading credits: {loading['status']}", flush=True)
                result["loadingScreen"] = loading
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
                windows.close(native[0][0])
            else:
                if not title_startup:
                    result["worldFeatures"] = verify_world_features(client, child, windows, args, log)
                windows.close(hwnd)
                result["rendererExitCode"] = int(child.wait(timeout=50))
                if result["rendererExitCode"] != 0:
                    raise RuntimeError(f"Expected graceful renderer exit, observed {result['rendererExitCode']}")
            result["minecraftExitCode"] = client.wait(timeout=60)
            final_log = log.read_text(encoding="utf-8", errors="replace")
            if result["minecraftExitCode"] != 0:
                raise RuntimeError(f"Minecraft did not close normally ({result['minecraftExitCode']})")
            if not title_startup and "All dimensions are saved" not in final_log.partition("Stopping!")[2]:
                raise RuntimeError("Minecraft closed before the single-player world finished saving")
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
    args = parser.parse_args()
    try:
        args.loading_matcher = LoadingScreenMatcher(args.jar)
    except (BadZipFile, OSError, KeyError) as error:
        print(f"Loading texture references unavailable: {error}", flush=True)
        args.loading_matcher = None
    for config in ("minecraftue-clipmap.json", "minecraftue-quality.txt", "minecraftue-graphics.txt", "minecraftue-atlas-cache"):
        if (args.game / config).exists():
            raise ValueError(f"Use a new game directory, found {config}")
    args.output.mkdir()
    mods = args.game / "mods"
    mods.mkdir()
    shutil.copy2(args.jar, mods / args.jar.name)
    saves = args.game / "saves"
    prepare_feature_world(args.save, saves / FEATURE_WORLD)
    copy_world(args.save, saves / DISCONNECT_WORLD)
    (args.game / "options.txt").write_text(
        "fullscreen:false\nrenderDistance:6\nsimulationDistance:5\npauseOnLostFocus:false\n", encoding="ascii")
    windows = Windows()
    results = {}
    for phase in ("graceful-exit", "unexpected-disconnect", "startup-title"):
        results[phase] = run_case(args, windows, phase)
        (args.output / "results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
