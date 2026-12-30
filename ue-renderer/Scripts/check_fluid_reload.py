"""Test a real resource pack with the production bridge jar in the isolated 1.20.1 client."""
import json
import os
from pathlib import Path
import re
import subprocess
import time
from zipfile import ZipFile

from validate_water_p2 import request_capture, wait_image


def write_pack(game, enabled):
    pack = game / "resourcepacks/fluidqa"
    asset = pack / "assets/create/voxglint/fluids/honey.json"
    asset.parent.mkdir(parents=True, exist_ok=True)
    (pack / "pack.mcmeta").write_text(json.dumps({"pack": dict(pack_format=15, description="Fluid QA")}))
    asset.write_text(json.dumps(dict(schema=1, id="create:honey", enhanced=enabled)))


def install_probe(args, game, command):
    cache = args.reload_from / ".fabric"
    client, = cache.glob("remappedJars/minecraft-1.20.1-*/client-intermediary.jar")
    events, = cache.glob("processedMods/fabric-lifecycle-events-v1-*.jar")
    api, = cache.glob("processedMods/fabric-api-base-*.jar")
    loader, = (p for p in command[command.index("-cp")+1].split(os.pathsep)
               if Path(p).name.startswith("fabric-loader-"))
    source = Path(__file__).resolve().parents[1] / "Tests/FluidReloadProbe.java"
    classes = game.parent / "probe"
    classes.mkdir()
    cp = os.pathsep.join(map(str, (loader, client, events, api)))
    subprocess.run([args.java.with_name("javac.exe"), "--release", "17", "-proc:none", "-cp", cp,
                    "-d", classes, source], check=True)
    with ZipFile(game / "mods/fluidqa.jar", "w") as jar:
        jar.writestr("fabric.mod.json", json.dumps(dict(schemaVersion=1, id="fluidqa", version="1.0.0",
                     environment="client", entrypoints=dict(client=["fluidqa.FluidReloadProbe"]))))
        jar.write(classes / "fluidqa/FluidReloadProbe.class", "fluidqa/FluidReloadProbe.class")
    write_pack(game, True)
    with (game / "options.txt").open("a") as options:
        options.write('resourcePacks:["vanilla","fabric","file/fluidqa"]\n')


def check_reloads(game, processes):
    out = game.parent
    client = out / "mc.log"
    viewer = out / "ue.log"
    measurements = []
    for index in range(1, 21):
        enabled = index % 2 == 0
        write_pack(game, enabled)
        start = client.stat().st_size
        (game / f"reload-{index}.request").touch(exist_ok=False)
        deadline = time.monotonic() + 130
        while time.monotonic() < deadline:
            if any(p.poll() is not None for p in processes):
                raise RuntimeError(f"exit during resource reload {index}")
            time.sleep(0.5)
            if not (game / f"reload-{index}.done").exists():
                continue
            with client.open("rb") as log:
                log.seek(start)
                records = log.read().decode(errors="replace")
            renderer = viewer.read_text(encoding="utf-8", errors="replace")
            # This Create version emits honey on SOLID (0), unlike Liquid Null
            # on TRANSLUCENT (5). Its large pool section has exactly 96 faces.
            if (f"Fluid profile create:honey family={2 if enabled else 1} " in records and
                    f"create:honey@{4 if enabled else 0}=96" in records and
                    f"Fluid material scene={index+1} " in renderer):
                if set(re.findall(r"create:honey@(\d+)=", records)) != {"4" if enabled else "0"}:
                    raise ValueError(f"mixed generations of honey on reload {index}")
                break
        else:
            raise TimeoutError(f"reload, profile, mesh or scene missing for iteration {index}")
        if "Rejected invalid Minecraft" in renderer or "Failed to compile Material" in renderer:
            raise RuntimeError("renderer rejected terrain after reload")
        time.sleep(2)
        label = f"reload-{index}"
        request_capture(out, label)
        path = out / (label + ".png")
        wait_image(path)
        measurements.append(dict(index=index, enabled=enabled, scene=index+1, bucket=4 if enabled else 0))
        print(label, enabled, flush=True)
    (out / "reloads.json").write_text(json.dumps(measurements, indent=2))
