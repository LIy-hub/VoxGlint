"""Exercise defaults, profile transitions, cooked scene transport and safe exit."""

import argparse
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import time


sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "ue-renderer/Scripts"))
from bridge_v27_replay import BridgeReplay, VERSION, frame
from validate_water_v26 import glass_fall, packet_camera
from windows_runtime import (
    STREAMLINE_RUNTIMES, VENDOR_SR_RUNTIMES, mapped_runtime_modules, missing_bundle_runtimes,
)
from runtime_status import CLIPMAP_DEFAULTS, FEATURE_DEFAULTS, matches_status, read_status, require


UPSCALER_SETTINGS = {"DLSS": 1, "FSR": 2, "XeSS": 3}
CLIPMAP_SETTINGS_MESSAGE = 44
CLIPMAP_SETTINGS_CAPABILITY = 1 << 15


def poll(process, check, description, timeout=60, replay=None):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"Renderer exited with {process.returncode} while waiting for {description}")
        try:
            value = check()
            if value is not None:
                return value
        except (FileNotFoundError, PermissionError):
            pass
        if replay:
            replay.receive(0.1)
        else:
            time.sleep(0.1)
    raise TimeoutError(f"Timed out waiting for {description}")


def has_rendered_upscaler(fields):
    return fields.get("RenderedUpscaler") not in (None, "Pending")


def has_render_frame(fields):
    return has_rendered_upscaler(fields) and all(
        re.fullmatch(r"[1-9]\d*x[1-9]\d*", fields.get(key, "")) for key in ("RenderInput", "RenderOutput")
    )


def wait_effective(viewer, path, name, description, condition, replay):
    latest = None

    def match():
        nonlocal latest
        text, fields = read_status(path)
        if fields.get("RendererPid") != str(viewer.process.pid):
            return None
        latest = text
        return fields if condition(fields) else None

    try:
        return poll(viewer.process, match, description, replay=replay)
    finally:
        if latest:
            (viewer.out / f"{name}.effective").write_text(latest, encoding="utf-8")


def wait_quality(viewer, path, name, requested, replay):
    return wait_effective(viewer, path, name, f"quality {requested}",
                          lambda fields: fields.get("RequestedQuality") == requested and has_rendered_upscaler(fields),
                          replay)


def write(path, value, encoding="ascii"):
    pending = path.with_suffix(".tmp")
    pending.write_text(value, encoding=encoding)
    pending.replace(path)


class Viewer:
    def __init__(self, args, phase):
        self.out = args.output
        self.phase = phase
        self.ready = self.out / (phase + ".ready")
        self.exe = args.executable.resolve(strict=True)
        self.quality = self.out / "minecraftue-quality.txt"
        self.profile = self.out / "ue-user"
        self.options = [str(args.project.resolve(strict=True)), "-game", "-NoLiveCoding"] if args.project else ["MinecraftUEViewer"]
        self.software = args.software
        self.standard_window = args.standard_window
        self.bundle = self.exe.parents[3]

    def __enter__(self):
        arguments = [str(self.exe), *self.options, "-windowed", "-NoSplash", "-NoLoadingScreen", "-NoCrashDialog",
                     "-NoSound", "-unattended", "-d3d12", "-sm6", "-ResX=854", "-ResY=480",
                     "-ForceRes", "-BridgeHideDebugPanel", "-UserDir=" + str(self.profile),
                     "-AbsLog=" + str(self.out / (self.phase + "-renderer.log"))]
        if not self.standard_window:
            arguments.append("-RenderOffscreen")
        if self.software:
            arguments += ["-noraytracing", "-ini:Engine:[/Script/Engine.RendererSettings]:r.RayTracing=0"]
        environment = dict(os.environ, MCUE_PARENT_PID=str(os.getpid()), MCUE_READY_FILE=str(self.ready),
                           MCUE_QUALITY_FILE=str(self.quality), MCUE_ATLAS_CACHE_ROOT=str(self.out / "atlas-cache"))
        startup_info = subprocess.STARTUPINFO()
        startup_info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup_info.wShowWindow = 0
        with (self.out / (self.phase + "-process.log")).open("wb") as log:
            self.process = subprocess.Popen(arguments, cwd=self.exe.parent, env=environment, startupinfo=startup_info,
                                            stdout=log, stderr=subprocess.STDOUT)
        return self

    def __exit__(self, *_):
        if self.process.poll() is None:
            self.process.terminate()
        self.process.wait(timeout=20)

    def open_bridge(self):
        process = self.process
        def read_port():
            pid, version, port = map(int, self.ready.read_text(encoding="ascii").split())
            if pid != process.pid or version != VERSION or not 1 <= port <= 65535:
                raise RuntimeError(f"Unexpected startup response: {pid} {version} {port}")
            return port

        return BridgeReplay(poll(process, read_port, "startup response", timeout=180), timeout=40, single_window=True)

    def close(self, replay):
        replay.socket.sendall(frame(13))
        deadline = time.monotonic() + 45
        peer_closed = False
        while self.process.poll() is None and time.monotonic() < deadline:
            try:
                replay.receive(0.25)
            except ConnectionError:
                peer_closed = True
                break
        try:
            code = self.process.wait(timeout=max(0, deadline - time.monotonic()))
        except subprocess.TimeoutExpired as failure:
            raise TimeoutError(f"Renderer stayed alive after bridge Close (peer disconnected: {peer_closed})") from failure
        if code:
            raise RuntimeError(f"Graceful renderer exit returned {code}")
        return code


def write_json(path, value):
    serialized = json.dumps(value, indent=2) + "\n"
    path.write_text(serialized, encoding="utf-8")
    return serialized


def classify_upscaler(fields, requested):
    active, rendered = fields.get("Upscaler"), fields.get("RenderedUpscaler")
    fallback = fields.get("UpscalerFallback")
    if fields.get("RequestedUpscaler") != requested or rendered != active:
        return None
    if active == requested and fallback == "0":
        return "rendered"
    if active == "TSR" and fallback == "1":
        return "fallback-to-tsr"
    return None


def capture_vendor_modules(viewer, replay, args, vendor, filename):
    required = VENDOR_SR_RUNTIMES[vendor]
    modules = {}

    def loaded():
        nonlocal modules
        modules = mapped_runtime_modules(viewer.process.pid, viewer.bundle)
        return modules if not missing_bundle_runtimes(modules, required) else None

    try:
        if args.require_vendor_runtimes:
            poll(viewer.process, loaded, f"bundled {vendor} SR DLL load", timeout=12, replay=replay)
        else:
            loaded()
    except TimeoutError as failure:
        missing = missing_bundle_runtimes(modules, required)
        raise RuntimeError(f"{vendor} required SR DLLs did not map from the bundle: {missing}") from failure
    finally:
        write_json(viewer.out / filename, modules)
    return modules


def verify_vendors(viewer, graphics, effective, replay, args, profile):
    observed = {}
    for name, number in UPSCALER_SETTINGS.items():
        write(graphics, f"upscaler={number}\n{profile}")
        status = wait_effective(viewer, effective, f"upscaler-{name}", f"settled {name} selection",
                                lambda fields: classify_upscaler(fields, name) is not None and has_render_frame(fields),
                                replay)
        require(status, FrameGenMultiplier=0)
        outcome = classify_upscaler(status, name)
        filename = f"modules-{name}.json"
        modules = capture_vendor_modules(viewer, replay, args, name, filename)
        if args.expect_vendor_rendering and outcome != "rendered":
            raise RuntimeError(f"{name} fell back to TSR on the QA adapter")
        observed[name] = {
            "requested": status["RequestedUpscaler"], "active": status["Upscaler"], "rendered": status["RenderedUpscaler"],
            "outcome": outcome, "runtimeModules": filename,
            "bundledRequiredModules": not missing_bundle_runtimes(modules, VENDOR_SR_RUNTIMES[name]),
        }
        if name == "DLSS":
            observed[name]["mappedStreamlineModules"] = sorted(STREAMLINE_RUNTIMES.intersection(modules))
    return observed


def retained_upscaler(vendors):
    for name in reversed(UPSCALER_SETTINGS):
        if vendors[name]["outcome"] == "rendered":
            return name
    return "TSR"


def vendor_module_paths(modules, vendor):
    return {(name, record["origin"], record["path"])
            for name in VENDOR_SR_RUNTIMES[vendor] for record in modules.get(name, [])}


def software_auto_preset(startup):
    # Mirror ChooseAutomaticPreset for this D3D12 SM6 project with mesh distance fields.
    memory = []
    for key in ("DedicatedVramMiB", "VramBudgetMiB"):
        value = startup.get(key, "")
        if not re.fullmatch(r"[0-9]+", value):
            raise RuntimeError(f"Invalid startup {key}: {value!r}")
        memory.append(int(value))
    dedicated, budget = memory
    if 0 < dedicated <= 4096 or 0 < budget <= 3072:
        return "Performance"
    return "Balanced" if max(dedicated, budget) >= 5120 else "Performance"


def preset_lighting(preset, hardware):
    # glass_fall() sends no VXG1 volumes. Even a voxel-capable viewer must keep
    # DDA inactive here and use software Lumen for non-raster presets without HWRT.
    if preset in ("Performance", "RasterHigh"):
        return dict(HWRT=0, MegaLights=0, SoftwareLumen=0, LumenGi=0, LumenReflections=0,
                    HardGi=0, HardReflections=0, VoxelGi=0, VoxelReflections=0)
    if preset not in ("Balanced", "High", "Ultra", "Cinematic"):
        raise RuntimeError(f"Unexpected lighting preset: {preset}")
    if not hardware:
        return dict(HWRT=0, MegaLights=0, SoftwareLumen=1, LumenGi=1, LumenReflections=1,
                    HardGi=0, HardReflections=0, VoxelGi=0, VoxelReflections=0)
    # Balanced uses hardware GI but software reflections. MegaLights support
    # depends on the adapter and the shader permutations available in the build.
    return dict(HWRT=1, SoftwareLumen=0, LumenGi=1, LumenReflections=1,
                HardGi=1, HardReflections=int(preset != "Balanced"), VoxelGi=0, VoxelReflections=0)


def verify_startup_lighting(startup, args):
    if startup.get("RayTracingAvailable") not in ("0", "1"):
        raise RuntimeError("Startup did not report a valid RayTracingAvailable flag")
    hardware = startup["RayTracingAvailable"] == "1"
    if args.software:
        require(startup, RayTracingAvailable=0)
    elif args.expect_vendor_rendering and not hardware:
        raise RuntimeError("The hardware QA run requires ray tracing to validate hardware Lumen")
    preset = startup.get("QualityPreset")
    if hardware:
        if preset not in ("Performance", "Balanced", "High"):
            raise RuntimeError(f"Automatic startup selected unexpected preset: {preset}")
    else:
        require(startup, QualityPreset=software_auto_preset(startup))
    require(startup, **preset_lighting(preset, hardware))
    return hardware


def wait_balanced_render(viewer, effective, replay, phase, upscaler, lumen, **features):
    expected = {"RequestedQuality": "Balanced", "QualityPreset": "Balanced", "CaveBrightness": 72,
                "RequestedUpscaler": upscaler, "Upscaler": upscaler, "RenderedUpscaler": upscaler,
                "UpscalerFallback": 0, "FrameGenMultiplier": 0, **FEATURE_DEFAULTS, **lumen, **features}
    return wait_effective(viewer, effective, phase, f"{phase} render with {upscaler}",
                          lambda fields: matches_status(fields, expected) and has_render_frame(fields), replay)


def replay_scene(replay):
    scene = glass_fall()
    replay.sendall(scene.world() + packet_camera("glass-fall"))
    replay.wait_until(lambda: replay.ready_scene == 1 and not replay.terrain_leases, timeout=90)
    leases = len(replay.release_order)
    if leases != len(scene.sections):
        raise RuntimeError(f"Unexpected terrain acknowledgements: {leases}")
    return leases


def set_clipmap_enabled(viewer, effective, replay, ini, enabled):
    capabilities = struct.unpack_from("<Q", replay.control, 16)[0]  # Header.UeCapabilities
    if not (capabilities & CLIPMAP_SETTINGS_CAPABILITY):
        raise RuntimeError("Renderer did not advertise ClipmapSettings capability")
    fields = {name.removeprefix("mcue.Clipmap."): value for name, value in CLIPMAP_DEFAULTS.items()}
    fields["Enabled"] = int(enabled)
    flags = fields["Enabled"] | fields["AutoLoad"] << 1
    payload = struct.pack(">BHBBHB", flags, fields["Radius"], fields["LoadBudget"], fields["Quality"],
                          fields["CustomDensityPercent"], fields["CustomMaxVoxelSize"])
    replay.sendall(frame(CLIPMAP_SETTINGS_MESSAGE, payload))
    phase = "clipmap-enabled" if enabled else "clipmap-disabled"
    expected = {f"mcue.Clipmap.{name}": value for name, value in fields.items()}
    expected["ClipmapSettingsReceived"] = 1
    wait_effective(viewer, effective, phase, f"{phase} from bridge protocol",
                   lambda status: matches_status(status, expected), replay)

    def saved():
        content, status = read_status(ini)
        return content if matches_status(status, fields) else None

    snapshot = poll(viewer.process, saved, f"saved {phase} settings", timeout=20, replay=replay)
    (viewer.out / f"{phase}.ini").write_text(snapshot, encoding="utf-8")


def verify_cold_profile(args, phase, effective, requested, **settings):
    expected = {"RequestedQuality": requested, "QualityPreset": requested, "RenderedUpscaler": "TSR",
                "FrameGenMultiplier": 0, **FEATURE_DEFAULTS, **settings}
    with Viewer(args, phase) as viewer, viewer.open_bridge() as replay:
        wait_effective(viewer, effective, phase, f"cold profile {phase}",
                       lambda fields: matches_status(fields, expected), replay)
        code = viewer.close(replay)
    return {"preset": requested, "exitCode": code}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--project", type=Path, help="Editor target only")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--software", action="store_true")
    parser.add_argument("--standard-window", action="store_true")
    parser.add_argument("--require-vendor-runtimes", action="store_true")
    parser.add_argument("--expect-vendor-rendering", action="store_true")
    parser.add_argument("--expect-pollution", action="store_true")
    args = parser.parse_args()
    if args.expect_vendor_rendering and not args.require_vendor_runtimes:
        parser.error("--expect-vendor-rendering also requires --require-vendor-runtimes")
    if args.project and args.require_vendor_runtimes:
        parser.error("Verify bundled vendor DLLs with an installed Shipping executable")
    args.output = args.output.resolve()
    args.output.mkdir()
    quality = args.output / "minecraftue-quality.txt"
    graphics = args.output / "minecraftue-graphics.txt"
    effective = quality.with_suffix(".txt.effective")
    config_root = args.output / "ue-user/Saved/Config"
    config_platform = "WindowsEditor" if args.project else "Windows"
    ini = config_root / config_platform / "GameUserSettings.ini"
    clipmap_ini = config_root / "VoxGlintClipmap.ini"
    ini.parent.mkdir(parents=True)
    ini.write_text("[ScalabilityGroups]\nsg.ReflectionQuality=2\n\n[/Script/Engine.GameUserSettings]\nVersion=5\n",
                   encoding="ascii")

    selected_presets = {}
    with Viewer(args, "first") as viewer, viewer.open_bridge() as replay:
        startup_defaults = {"RequestedQuality": "Auto", "RequestedUpscaler": "TSR", "RenderedUpscaler": "TSR",
                            "FrameGenMultiplier": 0, **FEATURE_DEFAULTS}
        startup = wait_effective(viewer, effective, "startup", "default RC2 settings",
                                 lambda fields: matches_status(fields, startup_defaults), replay)
        hardware = verify_startup_lighting(startup, args)
        if args.require_vendor_runtimes:
            write_json(viewer.out / "modules-startup.json", mapped_runtime_modules(viewer.process.pid, viewer.bundle))
        leases = replay_scene(replay)

        for selection, preset in [
            ("0", "Performance"), ("1", "Balanced"), ("2", "High"), ("3", "Ultra"), ("4", "High"),
            ("5", "RasterHigh"), ("RasterHigh", "RasterHigh"),
            ("Cinematic", "Cinematic"), ("Baseline", "High"), ("Balanced", "Balanced"),
            ("2K_HighVisual_40Plus", "High"), ("Performance", "Performance"),
        ]:
            write(quality, selection)
            status = wait_quality(viewer, effective, f"requested-{selection}", preset, replay)
            require(status, QualityPreset=preset, RenderedUpscaler="TSR", FrameGenMultiplier=0,
                    **FEATURE_DEFAULTS, **preset_lighting(preset, hardware))
            selected_presets[selection] = preset

        lighting = "hardware-lumen" if hardware else "software-lumen"
        lumen = preset_lighting("Balanced", hardware)
        # Exercise Lumen with no lightingLod or endSkyFlash key in the fresh profile.
        profile = ("upscalerQuality=1\ncaveBrightness=72\nframeGenMultiplier=0\n"
                   f"hardwareLighting={2 if args.software else 1}\nhardwareGi=1\nhardwareReflections=1\n")
        write(quality, "Balanced")
        vendors = verify_vendors(viewer, graphics, effective, replay, args, profile)
        write_json(viewer.out / "vendor-methods.json", vendors)
        upscaler = retained_upscaler(vendors)
        graphics_profile = f"upscaler={UPSCALER_SETTINGS.get(upscaler, 0)}\n{profile}"
        write(graphics, graphics_profile)
        first = wait_balanced_render(viewer, effective, replay, "balanced-personal", upscaler, lumen)

        saved_profile = graphics_profile + "endSkyFlash=0\n"
        write(graphics, saved_profile)
        end_off = {"r.VoxGlint.End.SupernovaEnable": 0}
        wait_balanced_render(viewer, effective, replay, "before-close", upscaler, lumen, **end_off)
        if upscaler != "TSR":
            first_modules = f"modules-retained-{upscaler}.json"
            modules_before = capture_vendor_modules(viewer, replay, args, upscaler, first_modules)
        set_clipmap_enabled(viewer, effective, replay, clipmap_ini, enabled=False)
        first_exit = viewer.close(replay)

    saved_groups = re.findall(r"^sg\..+$", ini.read_text(encoding="utf-8-sig"), re.M)
    if ("sg.ReflectionQuality=2" not in saved_groups) != args.expect_pollution:
        raise RuntimeError(f"Unexpected saved scalability groups: {saved_groups}")

    persisted_vendor = {"requested": upscaler, "rendered": "TSR", "outcome": "no-vendor-rendered"}
    with Viewer(args, "restart") as viewer, viewer.open_bridge() as replay:
        restart_leases = replay_scene(replay)
        restart = wait_balanced_render(viewer, effective, replay, "restart", upscaler, lumen, **end_off,
                                       **{"mcue.Clipmap.Enabled": 0, "ClipmapSettingsReceived": 0})
        if upscaler != "TSR":
            restart_modules = f"modules-restart-{upscaler}.json"
            modules_after = capture_vendor_modules(viewer, replay, args, upscaler, restart_modules)
            if vendor_module_paths(modules_before, upscaler) != vendor_module_paths(modules_after, upscaler):
                raise RuntimeError(f"{upscaler} runtime paths changed across restart")
            persisted_vendor = {
                "requested": upscaler, "rendered": restart["RenderedUpscaler"], "outcome": "rendered",
                "firstModules": first_modules, "restartModules": restart_modules,
                "bundledRequiredModules": not missing_bundle_runtimes(modules_after, VENDOR_SR_RUNTIMES[upscaler]),
            }
        set_clipmap_enabled(viewer, effective, replay, clipmap_ini, enabled=True)
        write(graphics, saved_profile + "lightingLod=0\n")
        wait_balanced_render(viewer, effective, replay, "lighting-override", upscaler, lumen, **end_off,
                             **{"mcue.LightingLod.Enabled": 0})
        restart_exit = viewer.close(replay)

    migrations = {}
    for version, value, encoding in [
        ("0.28.2", " 4\r\n", "utf-16"),
        ("0.29.x", "2K_HighVisual_40Plus\r\n", "utf-8-sig"),
    ]:
        write(quality, value, encoding)
        write(graphics, "caveBrightness=64\r\n", encoding)
        migrations[version] = verify_cold_profile(args, f"legacy-{version}", effective, "High", CaveBrightness=64)
    write(quality, "Balanced")
    write(graphics, saved_profile)

    result = {
        "mode": "ray tracing disabled" if args.software else "native hardware detection",
        "presentationMode": "standard-window" if args.standard_window else "offscreen",
        "protocol": VERSION, "resolution": [854, 480],
        "startup": {key: startup.get(key) for key in
                    ("QualityPreset", "RayTracingAvailable", "DedicatedVramMiB", "VramBudgetMiB", "VramBudgetSource",
                     "HWRT", "MegaLights", "SoftwareLumen", "VoxelGi", "VoxelReflections",
                     "RequestedUpscaler", "RenderedUpscaler", "FrameGenMultiplier",
                     *FEATURE_DEFAULTS)},
        "scene": 1, "terrainAcknowledgements": leases, "profileTransitions": selected_presets,
        "vendorUpscalers": vendors, "vendorRestart": persisted_vendor, "savedScalability": saved_groups,
        "balancedSettingsPersisted": restart["QualityPreset"] == "Balanced",
        "gracefulExitCodes": [first_exit, restart_exit], "legacyColdProfiles": migrations, "lumenMode": lighting,
        "lumenLightingLodDefault": {
            "first": {key: first[key] for key in
                      ("RendererPid", *lumen, "mcue.LightingLod.Enabled", "RenderInput", "RenderOutput")},
            "restart": {key: restart[key] for key in
                        ("RendererPid", *lumen, "mcue.LightingLod.Enabled", "RenderInput", "RenderOutput")},
            "firstEffective": "balanced-personal.effective", "beforeCloseEffective": "before-close.effective",
            "restartEffective": "restart.effective",
            "restartTerrainAcknowledgements": restart_leases,
        },
        "endFlashOverridePersisted": restart["r.VoxGlint.End.SupernovaEnable"] == "0",
        "clipmapPersistence": {"wireMessage": CLIPMAP_SETTINGS_MESSAGE, "disabledIni": "clipmap-disabled.ini",
                               "coldEffective": "restart.effective", "enabledIni": "clipmap-enabled.ini"},
    }
    print(write_json(args.output / "results.json", result))


if __name__ == "__main__":
    main()
