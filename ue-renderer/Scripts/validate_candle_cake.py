"""Measure frosting illumination and the cake's shadow using Fabric's stock candle-cake records."""
import argparse
import json
import math
from pathlib import Path
import re
import struct
from zipfile import ZipFile

from bench_sky_lake import encode_section
from bridge_contracts import contract_root
from bridge_v27_replay import frame
from validate_glass_lighting import NIGHT, SCENE_READY, launch, publish_pose
from validate_material_lights import BOX_CORNERS, FACE_NAMES
from validate_small_emitters import box, quad


def cake_mesh(elements, flags, lit, body=True):
    buckets = [bytearray() for _ in range(6)]
    # A visible receiver half a block below the cake lets the camera measure its cast shadow from below.
    box(buckets[0], (5, 4, 5), (12, 4.5, 12), tile=1)
    tiles = {"#side": 0, "#top": 1, "#bottom": 2, "#candle": 4 if lit else 3}
    metadata = iter(flags)
    for elem in elements:
        for face, side in enumerate(FACE_NAMES):
            if side not in elem["faces"]:
                continue
            entry = next(metadata)
            material = elem["faces"][side]
            candle = material["texture"] == "#candle"
            if not body and not candle:
                continue
            coords = []
            for corner in BOX_CORNERS[face]:
                x, y, z = [elem["to" if high else "from"][axis] for axis, high in enumerate(corner)]
                if "rotation" in elem:
                    rot = elem["rotation"]
                    ox, _, oz = rot["origin"]
                    angle = math.radians(rot["angle"])
                    x, z = ox+(x-ox)*math.cos(angle)+(z-oz)*math.sin(angle), oz+(z-oz)*math.cos(angle)-(x-ox)*math.sin(angle)
                coords.append((8 + x/16, 5 + y/16, 8 + z/16))
            wire_flags = entry & 0xb8
            if candle and lit:
                wire_flags |= 0x40
            # The stock cake omits UVs on its 14x14 top/bottom and 14x8 sides.
            uv = material.get("uv", (1,1,15,15) if face < 2 else (1,8,15,16))
            quad(buckets[entry & 7], 6 if "rotation" in elem else face, coords, tiles[material["texture"]],
                 uv=uv, flags=wire_flags, light=3 if candle and lit else 0)
    assert next(metadata, None) is None
    return encode_section(0, 0, 0, buckets)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--project", type=Path)
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--path", choices=("hardware","software"), default="hardware")
    parser.add_argument("--records", type=Path)
    args = parser.parse_args()
    base = contract_root(args.jar)
    args.records = args.records or base / "verifySectionLighting/candle-cakes"
    args.output = args.output.resolve()
    args.quality, args.size, args.render_percent, args.lights = "High", (1024,576), 100, 48
    args.port, args.startup_timeout, args.contracts = 0, 300, base / "verifySectionGlass"
    args.renderer_arg = ['-LogCmds="LogMinecraftBridgeEnvironment VeryVerbose"']
    with ZipFile(args.jar) as jar:
        elements = json.loads(jar.read("assets/minecraft/models/block/template_cake_with_candle.json"))["elements"]
    records = {name: (args.records / (name + ".bin")).read_bytes() for name in ("on","off","mixed")}
    flags = {name: (args.records / (name + "-faces.bin")).read_bytes() for name in ("on","off")}
    atlases = b"".join(frame(kind, struct.pack(">6H",0,1,128,16,0,16) + (args.records / f"atlas-{kind}.bgra").read_bytes())
                       for kind in (6,27,28))
    frosting = ((8.15,6.30,7.65), (8.23,5.50,8.33), 40)
    below = ((8.5,4.81,7.96), (8.5,4.5,8.5), 48)
    whole = ((8.5,6.22,6.25), (8.5,5.47,8.5), 40)
    with launch(args, args.output, enabled=False, gi=False) as trial:
        stream = trial.stream
        assert trial.capabilities & (1 << 9)
        stream.sendall(frame(11, struct.pack(">Iii",1,-64,384)) + atlases + NIGHT)
        publish_pose(stream, whole)
        stream.sendall(cake_mesh(elements, flags["off"], False) + records["off"] + SCENE_READY)
        stream.wait_until(lambda: stream.ready_scene == 1 and not stream.terrain_leases)
        trial.capture("unlit", whole, 3)
        full = cake_mesh(elements, flags["on"], True)
        stream.sendall(full + records["on"])
        trial.capture("lit", whole, 3)
        on = trial.capture("frosting-on", frosting, 2.5)
        shadow = trial.capture("below-cake", below, 2.5)
        stream.sendall(cake_mesh(elements, flags["on"], True, body=False))
        open_floor = trial.capture("below-without-cake", below, 2.5)
        stream.sendall(full + records["off"])
        off = trial.capture("frosting-without-light", frosting, 2.5)
        # Verify the optional separately emissive frosting without counting it in the vanilla slot budget.
        stream.sendall(records["mixed"])
        trial.capture("emissive-frosting", frosting, 3)
    log = (args.output / "renderer.log").read_text(encoding="utf-8",errors="replace")
    stock_log, marker, mixed_log = log.partition("face=7 kind=2")
    assert marker, "missing separately authored rectangular frosting light"
    counts = r"sources=1 active=(\d+) pool=(\d+) shadowBlends=(\d+)"
    stock = re.findall(counts, stock_log)
    assert ("1","1","0") in stock and all(int(a) <= 1 and int(p) <= 1 and b == "0" for a,p,b in stock), stock
    assert ("2","2","0") in re.findall(counts, mixed_log)
    settings = trial.probes["below-cake"]["effective_settings"]
    assert settings["hardware_lighting"] == (args.path == "hardware") and settings["virtual_shadow_maps"]
    assert max(on) > max(off) + .05 and max(open_floor) > .05 and max(shadow) < .1 * max(open_floor)
    (args.output / "probes.json").write_text(json.dumps(trial.probes,indent=2))


if __name__ == "__main__":
    main()
