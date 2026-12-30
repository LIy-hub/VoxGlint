"""Offscreen two-process Fabric 1.20.1 QA. Uses installed mods, never modifies the source save."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time

import psutil

from check_fluid_live import check, section_costs
from validate_water_p2 import request_capture, wait_image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
from smoke_minecraft import game_command, verify_target
from minecraft_fixture import copy_world, write_function


def prepare(args, game):
    if verify_target(args) != 15:
        raise ValueError("This fixture requires a matching 1.20.1 jar and save")
    save = copy_world(args.save, game / "saves/Fluids")
    mods = game / "mods"
    mods.mkdir()
    shutil.copy2(args.jar, mods)
    dependencies = ["fabric-api-", "BiomesOPlenty-", "GlitchCore-", "TerraBlender-"]
    if args.industrial:
        dependencies.extend(["cloth-config-", "Modern-Industrialization-"])
        liquid, melt = "modern_industrialization:crude_oil", "modern_industrialization:molten_redstone"
    else:
        dependencies.extend(["create-fabric-", "createbigcannons-", "ritchiesprojectilelib-"])
        liquid, melt = "create:honey", "createbigcannons:molten_steel"
    for prefix in dependencies:
        jar, = args.mods.glob(prefix + "*.jar")
        shutil.copy2(jar, mods)
    config = game / "config"
    config.mkdir()
    if args.overrides:
        shutil.copy2(args.overrides, config / "voxglint-fluids.json")
    elif args.low:
        ids = ["biomesoplenty:blood", liquid, melt]
        settings = {key: dict(id=key, schema=1, tier="low", reflection=0) for key in ids}
        (config / "voxglint-fluids.json").write_text(json.dumps(settings))
    (game / "options.txt").write_text(
        "pauseOnLostFocus:false\nchatVisibility:2\ntutorialStep:none\nonboardAccessibility:false\n"
        "maxFps:24\nenableVsync:false\nrenderDistance:5\nsimulationDistance:5\nsoundCategory_master:0.0\n")
    pack = save / "datapacks/fluidqa"
    write_function(pack, "pack.mcmeta", json.dumps({"pack": dict(pack_format=15, description="fluid test")}))
    write_function(pack, "data/minecraft/tags/functions/load.json", '{"values":["fluidqa:wait"]}')
    fun = pack / "data/fluidqa/functions"
    write_function(fun, "wait.mcfunction", "execute unless entity @a run schedule function fluidqa:wait 20t replace\n"
                   "execute if entity @a run function fluidqa:show")
    write_function(fun, "show.mcfunction", "\n".join([
        "gamemode spectator @a", "gamerule doDaylightCycle false", "gamerule doWeatherCycle false",
        "weather clear", "time set noon", "tp @a 0 160 23 180 24", "forceload add -23 -10 23 24",
        "schedule function fluidqa:setup 4s replace"]))
    cmd = ["fill -23 147 -9 23 151 10 minecraft:smooth_quartz", "fill -23 152 -9 23 166 24 air"]
    for i, block in enumerate(["minecraft:water", "biomesoplenty:blood", "biomesoplenty:liquid_null",
                               liquid, melt, "minecraft:lava"]):
        x = i * 7 - 21
        cmd.append(f"fill {x} 148 -6 {x+5} 151 7 {block}")
        cmd.append(f"execute if block {x} 151 0 {block} run say OKpool{i}")
    cmd += ["say VGstart", "schedule function fluidqa:overview 23s replace"]
    write_function(fun, "setup.mcfunction", "\n".join(cmd))
    shots = {"overview": "0 163 27 180 24", "pools": "-12 155 12 180 25", "blood": "-12 148.7 5 180 0",
             "clear": "-12 154 5 180 25", "oil": "3 155 12 180 25", "liquid": "3 148.7 5 180 0",
             "melt": "10 155 12 180 25", "inside": "10 148.7 5 180 0", "exit": "10 155 12 180 25"}
    for i, (key, position) in enumerate(shots.items()):
        if args.reload_from and key == "exit":
            position = shots["overview"]
        cmd = ["tp @a " + position, "say VG" + key]
        if i + 1 < len(shots):
            cmd.append(f"schedule function fluidqa:{list(shots)[i+1]} 7s replace")
        write_function(fun, key + ".mcfunction", "\n".join(cmd))
    return list(shots)


def run(args):
    out = args.output.resolve()
    out.mkdir(parents=True)
    game = out / "game"
    shots = prepare(args, game)
    (out / "quality.txt").write_text("High")
    ue = [args.editor, args.project, "-game", "-RenderOffscreen", "-unattended", "-multiprocess", "-windowed",
          "-ResX=1600", "-ResY=900", "-ForceRes", "-d3d12", "-sm6", "-NoSound", "-NoSplash", "-NoLiveCoding",
          "-NoCrashDialog", "-NoScreenMessages", "-NoPauseWhenUnfocused", "-BridgeTrace", "-BridgeQualityTrace",
          "-BridgeHideDebugPanel", "-BridgeQuality=High", f"-BridgePort={args.port}", f"-BridgeWaterP2CaptureDir={out}",
          f"-BridgeQualityTraceCsv={out}/perf.csv", f"-AbsLog={out}/ue.log", f"-UserDir={out}/profile",
          "-ExecCmds=r.ScreenPercentage 75,t.MaxFPS 24,r.VSync 0", f"-BridgeQualityFile={out}/quality.txt",
          "-noraytracing", "-ini:Engine:[/Script/Engine.RendererSettings]:r.RayTracing=0",
          "-ini:Engine:[/Script/Engine.RendererSettings]:r.PathTracing=0"]
    if args.disabled:
        ue.append("-BridgeDisableFluidProfiles")
    mc = game_command(args, game, "Fluids")
    if args.reload_from:
        from check_fluid_reload import install_probe, check_reloads
        install_probe(args, game, mc)
    mc[mc.index("--uuid") + 1] = "a5ccaeaabc9a428caea1180e402f4010"
    deadline = time.monotonic() + 900
    while any((p.info["name"] or "").lower() in ("unrealeditor.exe", "unrealeditor-cmd.exe",
              "minecraftueviewer-win64-shipping.exe") for p in psutil.process_iter(["name"])):
        if time.monotonic() > deadline:
            raise TimeoutError("GPU busy")
        time.sleep(3)
    processes = []
    try:
        viewer = subprocess.Popen(ue, cwd=ROOT, creationflags=subprocess.CREATE_NO_WINDOW,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        processes.append(viewer)
        # A cold shader cache may take longer than the whole MC camera sequence.
        # Wait for the viewer itself to accept bridge connections before launching it.
        server = psutil.Process(viewer.pid)
        ready_by = time.monotonic() + 600
        while viewer.poll() is None and time.monotonic() < ready_by:
            if any(sock.laddr.port == args.port and sock.status == psutil.CONN_LISTEN
                   for sock in server.net_connections(kind="tcp")):
                break
            time.sleep(0.5)
        else:
            raise RuntimeError("renderer did not reach the bridge listener")
        mc[1:1] = ["-Dminecraftue.fluidTrace=true",
                   "-Dminecraftue.offscreen=true", "-Dminecraftue.renderer.autostart=false",
                   f"-Dminecraftue.port={args.port}", "-Dminecraftue.quality=High", f"-Dminecraftue.viewerPid={viewer.pid}"]
        if not args.reload_from:
            mc.insert(1, "-Dminecraftue.fluidTimings=true")
        with (out / "mc.log").open("wb") as log:
            processes.append(subprocess.Popen(mc, cwd=game, creationflags=subprocess.CREATE_NO_WINDOW,
                                              stdout=log, stderr=subprocess.STDOUT))
            starts = {}
            deadline = time.monotonic() + 350
            for shot in shots:
                while time.monotonic() < deadline:
                    if any(p.poll() is not None for p in processes):
                        raise RuntimeError(f"renderer or client exited before {shot}")
                    client = (out / "mc.log").read_text(encoding="utf-8", errors="replace")
                    if "VG" + shot in client:
                        start = starts.setdefault(shot, time.monotonic())
                        if time.monotonic() - start > 4:
                            request_capture(out, shot)
                            print(shot, wait_image(out / (shot + ".png")), flush=True)
                            break
                    time.sleep(0.3)
                else:
                    raise TimeoutError(shot)
            if args.reload_from:
                check_reloads(game, processes)
    finally:
        for p in processes:
            if p.poll() is None:
                p.terminate()
                p.wait(timeout=20)
    if not args.disabled:
        result = check(out, args.industrial, surface=not args.overrides and not args.low)
        (out / "verified.json").write_text(json.dumps(result, indent=2))
    else:
        client = (out / "mc.log").read_text(encoding="utf-8", errors="replace")
        if "both shared mappings ready" not in client or "Fluid faces section=" in client:
            raise ValueError("rollback failed")
        (out / "verified.json").write_text(json.dumps({"sections": section_costs(client)}, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("output", "minecraft", "mods", "java", "jar", "save", "editor"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--profile", default="1.20.1-Fabric")
    parser.add_argument("--port", type=int, default=40917)
    parser.add_argument("--project", type=Path, default=ROOT / "ue-renderer/MinecraftUEViewer.uproject")
    parser.add_argument("--industrial", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--low", action="store_true")
    mode.add_argument("--overrides", type=Path)
    mode.add_argument("--disabled", action="store_true")
    mode.add_argument("--reload-from", type=Path, help="prior 1.20.1 test game directory with remapped Fabric jars")
    args = parser.parse_args()
    if args.reload_from and args.industrial:
        parser.error("the resource reload fixture requires Create honey")
    run(args)
