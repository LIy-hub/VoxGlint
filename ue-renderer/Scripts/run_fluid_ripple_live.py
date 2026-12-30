"""Exercise layered shallow waves with a real, isolated 1.20.1 Fabric + Create client on Windows."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
from zipfile import ZipFile

import psutil

from validate_water_p2 import request_capture, wait_image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
from minecraft_fixture import copy_world
from smoke_minecraft import game_command, verify_target


# The gate occupies x=0. The main pool spans -8..-1 and has a second pool overhead.
# All probe disks have radius 0.38 m and stay within a single block.
POINTS = {
    "main": (-1.5, 151.875, 0.5), "left": (-0.5, 151.875, 0.5),
    "near": (-3.5, 151.875, 0.5),
    "gate": (0.5, 151.875, 0.5), "right": (1.5, 151.875, 0.5),
    "east": (3.5, 151.875, 0.5), "upper": (-1.5, 161.875, 0.5),
    "roof": (-3.5, 161.875, 0.5), "west": (-7.5, 151.875, 0.5),
    "inner": (-5.5, 151.875, 0.5), "honey": (-9.5, 151.875, 0.5),
    "border": (-8.5, 151.875, 0.5), "nectar": (-11.5, 151.875, 0.5),
}
LEAK_MAX = 1e-6
SIGNAL_MIN = 1e-5


def topology(samples, opened):
    # -X,+X,-Z,+Z packed in pairs. 0 is blocked, 1 links to surface 0, 2 to surface 1.
    honey = samples["honey"]["group"]
    if honey <= 1:
        return False
    for key, sample in samples.items():
        layer = int(key in ("main", "left", "near", "inner", "west"))
        group = honey if key in ("honey", "border", "nectar") else 1
        if key == "gate" and not opened:
            layer, group = -1, 0
        if (sample["layer"], sample["group"]) != (layer, group):
            return False
    return (samples["west"]["edges"] & 3 == 0 and samples["border"]["edges"] & 12 == 0
            and samples["left"]["edges"] & 12 == (4 if opened else 0)
            and samples["right"]["edges"] & 3 == (1 if opened else 0)
            and samples["gate"]["edges"] & 15 == (6 if opened else 0))


def check_wave(result, opened, excited, blocked):
    samples = result["samples"]
    if result["layers"] != 2 or not topology(samples, opened) or not result["active"]:
        raise ValueError("Topology changed or simulation inactive")
    for name in excited:
        if samples[name]["peak"] <= SIGNAL_MIN:
            raise ValueError(f"{name} did not respond ({samples[name]['peak']} m)")
    for name in blocked:
        if samples[name]["peak"] > LEAK_MAX:
            raise ValueError(f"Leak into {name} ({samples[name]['peak']} m)")


# Only ship the explicitly selected fixture. Other suites can run before its
# source is merged; never form a source path from arbitrary caller input.
EXTRA_PROBES = {
    "FluidFallsScenes": ("falls_audit", "-BridgeFallsAudit", "mc.Fluid.Falls 1"),
    "FluidImpactScenes": ("impacts_audit", "-BridgeImpactsAudit",
                          "mc.Fluid.Impacts 1,mc.Water.P3.SurfaceParticles 1,mc.WaterFlowMap 2,"
                          "mc.Water.FoamTransport 3,mc.Water.Foam 1"),
    "FluidHabitatScenes": ("habitat_audit", "-BridgeHabitatAudit", "mc.Water.Habitat 1"),
}


def probe_sources(args):
    extra = getattr(args, "extra_probe", None)
    if extra is not None and extra not in EXTRA_PROBES:
        raise ValueError(f"Unknown replay fixture: {extra!r}")
    for name, (flag, _, _) in EXTRA_PROBES.items():
        if getattr(args, flag, False) and name != extra:
            raise ValueError(f"{flag} requires {name}")
    tests = ROOT / "ue-renderer/Tests"
    sources = [tests / "FluidRippleProbe.java"]
    if extra is not None:
        sources.append(tests / (extra + ".java"))
    for source in sources:
        if not source.is_file():
            raise FileNotFoundError(source)
    return sources


def prepare(args):
    sources = probe_sources(args)
    if verify_target(args) != 15:
        raise ValueError("Use a Minecraft 1.20.1 Fabric profile, matching bridge jar and save")
    out = args.output
    out.mkdir(parents=True)
    game = out / "game"
    copy_world(args.save, game / "saves/Ripples")
    mods = game / "mods"
    mods.mkdir()
    shutil.copy2(args.jar, mods)
    for prefix in ("fabric-api-", "create-fabric-"):
        jar, = args.mods.glob(prefix + "*.jar")
        shutil.copy2(jar, mods)
    # The bridge applies Minecraft's display settings after UE startup.
    # 260 is the protocol's unlimited value, overriding t.MaxFPS.
    fps = 260 if getattr(args, "flow_lab", False) else 10 if args.mc_only else 24
    (game / "options.txt").write_text(
        "pauseOnLostFocus:false\nchatVisibility:2\ntutorialStep:none\nonboardAccessibility:false\n"
        f"maxFps:{fps}\nenableVsync:false\nrenderDistance:5\nsimulationDistance:5\nsoundCategory_master:0.0\n")
    mc = game_command(args, game, "Ripples")
    mc[mc.index("--uuid") + 1] = "a5ccaeaabc9a428caea1180e402f4010"
    if not getattr(args, "flow_lab", False):
        mc.insert(1, "-Dminecraftue.fluidTrace=true")
    mc[1:1] = ["-Dminecraftue.offscreen=true",
               "-Dminecraftue.renderer.autostart=false", f"-Dminecraftue.port={args.port}", "-Dminecraftue.quality=High"]
    if args.mc_only:
        mc[mc.index("--width")+1] = "320"
        mc[mc.index("--height")+1] = "180"
        mc.insert(1, "-XX:ActiveProcessorCount=2")
    # Reuse only the intermediary client from the same 1.20.1 Fabric profile.
    # Do not share a writable cache, save, config, or mods folder with another run.
    cache = args.cache / ".fabric"
    client, = cache.glob("remappedJars/minecraft-1.20.1-*/client-intermediary.jar")
    events, = cache.glob("processedMods/fabric-lifecycle-events-v1-*.jar")
    api, = cache.glob("processedMods/fabric-api-base-*.jar")
    remap = game / ".fabric" / client.relative_to(cache)
    remap.parent.mkdir(parents=True)
    shutil.copy2(client, remap)
    classes = out / "probe"
    cp = os.pathsep.join([str(client), str(events), str(api), mc[mc.index("-cp")+1]])
    if len(sources) > 1:
        mc.insert(1, f"-Dfluidqa.extraProbe={sources[1].stem}")
    subprocess.run([args.java.with_name("javac.exe"), "--release", "17", "-proc:none", "-cp", cp,
                    "-encoding", "UTF-8", "-d", classes, *sources], check=True)
    with ZipFile(mods / "rippleqa.jar", "w") as jar:
        jar.writestr("fabric.mod.json", json.dumps(dict(schemaVersion=1, id="rippleqa", version="1.0.0",
                     environment="client", entrypoints=dict(client=["fluidqa.FluidRippleProbe"]))))
        for source in sources:
            entry = f"fluidqa/{source.stem}.class"
            jar.write(classes / entry, entry)
    inputs = [*sources, Path(__file__), remap, game / "saves/Ripples/level.dat", *mods.glob("*.jar")]
    (out / "inputs.json").write_text(json.dumps({
        "args": vars(args), "sha256": {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
    }, default=str, indent=2))
    return mc


def publish(path, content):
    temp = path.with_suffix(".tmp")
    temp.write_text(content, encoding="ascii")
    temp.replace(path)


class Trial:
    def __init__(self, args):
        self.args = args
        self.out = args.output
        self.game = self.out / "game"
        self.processes = []
        self.start = time.monotonic()
        self.gpu_rows = 0
        self.last_reading = self.start

    def guard(self):
        for process in self.processes:
            if process.poll() is not None:
                raise RuntimeError(f"{process.args[0]} exited with {process.returncode}")
        now = time.monotonic()
        rows = (self.out / "gpu.csv").read_text().split("\n")[:-1]
        for row in rows[self.gpu_rows:]:
            if float(row.split(",")[1]) >= 80:
                raise RuntimeError("GPU temperature reached 80 C")
            self.last_reading = now
        self.gpu_rows = len(rows)
        if now - self.last_reading > 16:
            raise RuntimeError("GPU telemetry stopped")

    def wait(self, name, condition, timeout=60):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.guard()
            if condition():
                return
            time.sleep(0.1)
        raise TimeoutError(name)

    def settle(self, seconds):
        deadline = time.monotonic() + seconds
        self.wait("settling", lambda: time.monotonic() >= deadline, seconds + 10)

    def scene(self, name):
        publish(self.game / "scene.request", name)
        self.wait(name, (self.game / (name + ".done")).exists, 360 if name == "start" else 100)
        print(f"{time.monotonic()-self.start:.1f}s client verified {name}", flush=True)

    def launch_viewer(self, mc):
        out = self.out
        (out / "quality.txt").write_text("High")
        ue = [self.args.editor, self.args.project, "-game", "-RenderOffscreen", "-unattended", "-multiprocess",
              "-windowed", "-ResX=1600", "-ResY=900", "-ForceRes", "-d3d12", "-sm6", "-NoSound", "-NoSplash",
              "-NoLiveCoding", "-NoCrashDialog", "-NoScreenMessages", "-NoPauseWhenUnfocused", "-BridgeTrace",
              "-BridgeQualityTrace", "-BridgeHideDebugPanel", "-BridgeQuality=High", f"-BridgePort={self.args.port}",
              f"-BridgeWaterP2CaptureDir={out}", f"-BridgeRippleProbe={out}", f"-BridgeQualityTraceCsv={out}/perf.csv",
              f"-AbsLog={out}/ue.log", f"-UserDir={out}/profile", f"-BridgeQualityFile={out}/quality.txt",
              f"-ExecCmds=r.ScreenPercentage 75,t.MaxFPS 24,r.VSync 0,mc.WaterFFT {int(self.args.with_fft)}",
              "-noraytracing",
              "-ini:Engine:[/Script/Engine.RendererSettings]:r.RayTracing=0",
              "-ini:Engine:[/Script/Engine.RendererSettings]:r.PathTracing=0"]
        if self.args.natural:
            ue.extend(["-BridgeWaterP3Trace", "-FORCELOGFLUSH"])
        if getattr(self.args, "flow_audit", False):
            ue.append("-BridgeFlowAudit")
        if getattr(self.args, "flow_map", False):
            index = next(i for i, arg in enumerate(ue) if str(arg).startswith("-ExecCmds="))
            ue[index] += ",mc.WaterFlowMap 2,mc.Water.Foam 0"
        if getattr(self.args, "transport", False):
            index = next(i for i, arg in enumerate(ue) if str(arg).startswith("-ExecCmds="))
            ue[index] += ",mc.Water.FoamTransport 3,mc.Water.Foam 1"
        if getattr(self.args, "flow_lab", False):
            index = next(i for i, arg in enumerate(ue) if str(arg).startswith("-ExecCmds="))
            (out/"minecraftue-graphics.txt").write_text(
                "exposureMode=0\nlocalExposure=0\nmotionBlur=0\nframeGenMultiplier=0\ndynamicRes=0\nrenderScale=75\n",
                encoding="ascii")
            ue[index] = ("-ExecCmds=r.ScreenPercentage 75,t.MaxFPS 0,r.VSync 0,r.DynamicRes.OperationMode 0,"
                         "r.AntiAliasingMethod 4,mc.WaterFFT 0,mc.Water.Foam 0,mc.Water.P3.SurfaceParticles 0")
            ue[ue.index("-ResX=1600")]="-ResX=2560"
            ue[ue.index("-ResY=900")]="-ResY=1440"
            ue.remove("-BridgeTrace")
            if getattr(self.args, "fluid_cost", None):
                ue[index] = ("-ExecCmds=r.ScreenPercentage 75,t.MaxFPS 0,r.VSync 0,r.DynamicRes.OperationMode 0,"
                             "r.AntiAliasingMethod 4,mc.Water.Foam 1,mc.Water.P3.SurfaceParticles 1"
                             + self.args.fluid_cost["settings"])
                ue.remove(f"-BridgeRippleProbe={out}")
                ue.append(f"-BridgeFluidCost={out}")
            else:
                ue.append(f"-BridgeFlowLab={out}")
        if getattr(self.args, "lease_audit", False):
            ue.append("-BridgeFluidLeaseAudit")
            if "-FORCELOGFLUSH" not in ue:
                ue.append("-FORCELOGFLUSH")
            index = next(i for i, arg in enumerate(ue) if str(arg).startswith("-ExecCmds="))
            ue[index] += ",mc.Fluid.Leases 1"
        for flag, audit, commands in EXTRA_PROBES.values():
            if getattr(self.args, flag, False):
                ue.append(audit)
                if "-FORCELOGFLUSH" not in ue:
                    ue.append("-FORCELOGFLUSH")
                index = next(i for i, arg in enumerate(ue) if str(arg).startswith("-ExecCmds="))
                ue[index] += "," + commands
        if getattr(self.args, "impact_visual", False):
            self.configure_visual(ue)
        viewer = subprocess.Popen(ue, cwd=ROOT, creationflags=subprocess.CREATE_NO_WINDOW,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        self.processes.append(viewer)
        server = psutil.Process(viewer.pid)
        self.wait("viewer bridge listener",
                  lambda: any(sock.laddr.port == self.args.port and sock.status == psutil.CONN_LISTEN
                              for sock in server.net_connections(kind="tcp")), timeout=600)
        mc.insert(1, f"-Dminecraftue.viewerPid={viewer.pid}")

    def probe(self, label, source="main", strength=0, frames=3, drop=False):
        x, y, z = POINTS[source]
        lines = [f"{label} {x} {y} {z} {strength} {frames}"]
        lines.extend(f"{name} {x} {y} {z}" for name, (x, y, z) in POINTS.items())
        request = self.out / "wave-request.txt"
        publish(request, "\n".join(lines) + "\n")
        if drop:
            # Arm the passive reader before spawning. The item's ~0.6 s fall
            # and the first contact must be inside the same observation window.
            self.wait("passive probe armed", lambda: not request.exists())
            self.scene("drop")
            self.settle(0.65)
            request_capture(self.out, label)
        elif strength:
            self.settle(0.38)
            request_capture(self.out, label)
        path = self.out / (label + ".json")
        self.wait(label, lambda: path.exists() and path.read_bytes().rstrip().endswith(b"}"))
        data = json.loads(path.read_text(encoding="utf-8-sig"))
        # During the camera return or reload, the spectrum may still be waiting for
        # the first water mesh. Never accept a measured pulse in the wrong FFT state.
        if data["fft"] is not self.args.with_fft and (strength or drop or not self.args.with_fft):
            raise ValueError(f"FFT expected {self.args.with_fft}, got {data['fft']} in {path}")
        if data["frames"] != frames or data["samples"].keys() != POINTS.keys():
            raise ValueError(f"Unexpected readback {path}")
        if any(not math.isfinite(s["peak"]) or s["peak"] < 0 for s in data["samples"].values()):
            raise ValueError(f"Invalid height {path}")
        if strength or drop:
            wait_image(self.out / (label + ".png"))
        return data

    def ready(self, stage, opened=False, quiet=False):
        for index in range(20):
            name = f"wait{stage}{index}"
            data = self.probe(name)
            if data["fft"] is self.args.with_fft and data["layers"] == 2 and topology(data["samples"], opened):
                if quiet and any(s["peak"] > LEAK_MAX for s in data["samples"].values()):
                    raise ValueError(f"Residual waves after {stage} in {name}")
                return
            self.settle(0.6)
        raise ValueError(f"Topology or FFT did not converge in {name}")

    def pulse(self, label, source, neighbor, opened=False):
        result = self.probe(label, source, 4, self.args.frames)
        main = {"main", "left", "near", "west", "inner"}
        side = {"right", "east"}
        reachable = [main | side | {"gate"}] if opened else [main, side]
        reachable += [{"upper", "roof"}, {"honey", "border", "nectar"}]
        same_pool, = (pool for pool in reachable if source in pool)
        excited = [source, neighbor] + (["gate", "right"] if opened else [])
        check_wave(result, opened, excited, POINTS.keys() - same_pool)
        print(f"{label} verified", {k: result["samples"][k]["peak"] for k in excited}, flush=True)

    def natural_entry(self):
        self.settle(6.6)
        self.ready("Quiet", quiet=True)
        log = self.out / "ue.log"
        start = log.stat().st_size
        result = self.probe("natural", strength=0, frames=90, drop=True)
        check_wave(result, False, ("main", "near"), ("gate", "right", "east", "upper", "roof",
                                                      "honey", "border", "nectar"))
        with log.open("rb") as f:
            f.seek(start)
            trace = f.read().decode("utf-8", errors="replace")
        entry = re.search(r"WaterP3 body id=\d+ kind=1 impact=[\d.]+ submerged=[01]", trace)
        if not entry or "WaterP3 entity entry impulse=" not in trace:
            raise ValueError("Missing real item entry in UE's WaterP3 trace")
        print("natural verified", entry.group(), flush=True)

    def exercise(self):
        def client_log():
            return (self.out / "mc.log").read_text(encoding="utf-8", errors="replace")

        self.wait("shared MC bridge and Create enhanced surface",
                  lambda: "both shared mappings ready" in client_log() and "create:honey@4=" in client_log())
        self.settle(4)
        self.ready("Start", quiet=True)
        request_capture(self.out, "static")
        wait_image(self.out / "static.png")
        self.pulse("closed", "main", "near")
        self.scene("upper")
        self.settle(1)
        self.pulse("stacked", "upper", "roof")
        self.scene("west")
        self.settle(1)
        self.pulse("honeywater", "honey", "nectar")
        self.pulse("waterhoney", "west", "inner")
        self.scene("lower")
        self.scene("open")
        self.ready("Open", opened=True)
        self.pulse("connected", "main", "near", opened=True)
        self.scene("seal")
        self.ready("Seal")
        self.pulse("resealed", "main", "near")
        self.pulse("reverse", "right", "east")
        self.scene("away")
        self.settle(3)
        request_capture(self.out, "away")
        wait_image(self.out / "away.png")
        self.scene("back")
        self.ready("Back", quiet=True)
        self.pulse("returned", "main", "near")
        offset = len(client_log())
        self.scene("reload")
        self.wait("honey recompiled after reload", lambda: "create:honey@4=" in client_log()[offset:])
        self.ready("Reload", quiet=True)
        self.pulse("reloaded", "main", "near")
        if self.args.natural:
            self.natural_entry()
        log = (self.out / "ue.log").read_text(encoding="utf-8", errors="replace")
        if any(msg in log for msg in ("Rejected invalid Minecraft", "Fatal error:", "Failed to compile Material")):
            raise RuntimeError("UE reported renderer errors")
        (self.out / "verified.json").write_text(json.dumps(dict(frames=self.args.frames, points=POINTS,
                 signal_min_m=SIGNAL_MIN, leak_max_m=LEAK_MAX, fft=self.args.with_fft,
                 natural=self.args.natural), indent=2))

    def run(self, *, prepared_client=None):
        mc = prepare(self.args) if prepared_client is None else prepared_client
        deadline = time.monotonic() + 900
        while not self.args.mc_only and any(p.info["name"].lower() in {"unrealeditor.exe", "unrealeditor-cmd.exe",
                                         "minecraftueviewer-win64-shipping.exe"} for p in psutil.process_iter(["name"])
               if p.info["name"]):
            if time.monotonic() >= deadline:
                raise RuntimeError("Another renderer is still running after 15 minutes")
            time.sleep(1)
        self.start = self.last_reading = time.monotonic()
        try:
            with (self.out / "gpu.csv").open("wb") as log:
                self.processes.append(subprocess.Popen(
                    ["nvidia-smi", "--query-gpu=timestamp,temperature.gpu,power.draw,utilization.gpu" +
                     (",memory.used" if getattr(self.args, "flow_audit", False) or getattr(self.args, "flow_lab", False) else ""),
                     "--format=csv,noheader,nounits", "-l", "1"],
                    stdout=log, creationflags=subprocess.CREATE_NO_WINDOW))
            self.last_reading = time.monotonic()
            self.wait("starting GPU telemetry", lambda: self.gpu_rows > 0)
            if not self.args.mc_only:
                self.launch_viewer(mc)
            elif any(s.status == psutil.CONN_LISTEN and s.laddr.port == self.args.port
                     for s in psutil.net_connections(kind="tcp")):
                raise RuntimeError("Choose an unused bridge port for the client-only run")
            with (self.out / "mc.log").open("wb") as log:
                flags = subprocess.CREATE_NO_WINDOW
                if self.args.mc_only:
                    flags |= subprocess.BELOW_NORMAL_PRIORITY_CLASS
                client = subprocess.Popen(mc, cwd=self.game, stdout=log, stderr=subprocess.STDOUT,
                                          creationflags=flags)
                self.processes.append(client)
                self.scene("start")
                self.settle(4)
                self.scene("build")
                if self.args.mc_only:
                    for name in ("upper", "west", "lower", "open", "seal", "away", "back", "reload"):
                        self.scene(name)
                        self.settle(3 if name == "away" else 0.5)
                else:
                    self.exercise()
                publish(self.game / "scene.request", "quit")
                if client.wait(timeout=30) != 0:
                    raise RuntimeError("Client shutdown failed")
        finally:
            for process in reversed(self.processes):
                if process.poll() is None:
                    process.terminate()
                    process.wait(timeout=20)


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--minecraft", type=Path, required=True, help="Minecraft root containing versions, libraries and assets")
    parser.add_argument("--mods", type=Path, required=True, help="directory with Fabric API and Create for 1.20.1")
    parser.add_argument("--profile", required=True, help="installed 1.20.1 Fabric profile ID under versions")
    parser.add_argument("--java", type=Path, required=True, help="path to java.exe in a JDK 17 installation")
    parser.add_argument("--save", type=Path, required=True, help="source world directory to copy into the isolated run")
    parser.add_argument("--jar", type=Path, default=ROOT / "fabric-bridge/build-mc1.20.1/libs/voxglint-mc1.20.1-0.33.0.jar")
    parser.add_argument("--cache", type=Path, required=True, help="game directory containing the profile's populated .fabric cache")
    parser.add_argument("--editor", type=Path, help="path to UnrealEditor.exe (required unless --mc-only)")
    parser.add_argument("--project", type=Path, default=ROOT / "ue-renderer/MinecraftUEViewer.uproject")
    parser.add_argument("--frames", type=int, default=90)
    parser.add_argument("--port", type=int, default=40943)
    parser.add_argument("--mc-only", action="store_true")
    parser.add_argument("--with-fft", action="store_true", help="enable the spectrum and require active FFT readbacks")
    parser.add_argument("--natural", action="store_true", help="observe a real falling item without probe forcing")
    args = parser.parse_args()
    if args.mc_only and (args.with_fft or args.natural):
        parser.error("--with-fft and --natural require a viewer")
    if not 1 <= args.frames <= 600:
        parser.error("frames must be in the UE probe's supported range 1..600")
    if not args.mc_only and args.editor is None:
        parser.error("--editor is required unless --mc-only is set")
    # The client and viewer start in separate working directories.
    for name, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, name, value.expanduser().resolve())
    return args


if __name__ == "__main__":
    Trial(arguments()).run()
