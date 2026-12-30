"""Render Java exportMaterialGallery packets through a packaged Windows viewer.

Expanded batches require the exporter-provided <atlas>.json manifest. Use
--plan-only on any platform to validate its layout and capture indices without UE.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import time

BASE_NAMES = """stone cobblestone deepslate deepslate_top stone_bricks dirt grass_block_top
grass_block_side grass_block_side_overlay sand oak_log oak_log_top oak_planks oak_leaves
bricks white_concrete iron_block gold_block oxidized_copper diamond_ore obsidian ice
glowstone magma""".split()
ROWS = [[0, 1, 2, 4], [5, 7, 9, 13], [10, 12, 14, 15], [16, 17, 18, 19], [20, 21, 22, 23]]


def frame(kind, body=b""):
    return struct.pack(">IB", len(body) + 1, kind) + body


def atlas_packets(atlas):
    offset = 0
    dimensions = None
    chunks = bytearray()
    kinds = set()
    while offset < len(atlas):
        if len(atlas)-offset < 17:
            raise ValueError("truncated atlas packet")
        size, kind = struct.unpack_from(">IB", atlas, offset)
        end = offset + 4 + size
        if size < 13 or end > len(atlas):
            raise ValueError("invalid atlas frame")
        body = atlas[offset + 5:end]
        mip, levels, width, height, start, rows = struct.unpack_from(">6H", body)
        if (mip, levels, start, rows) != (0, 1, 0, height):
            raise ValueError("expected complete single-mip export")
        if len(body) != 12 + width*height*4 or width not in (256, 1024) or height != width//2:
            raise ValueError("invalid gallery dimensions/row bytes")
        if kind in kinds or (dimensions and dimensions != (width, height)):
            raise ValueError("inconsistent/duplicate atlas channel")
        dimensions = (width, height)
        kinds.add(kind)
        for y in range(0, rows, 64):
            n = min(rows-y, 64)
            chunks.extend(frame(kind, struct.pack(">6H", mip, levels, width, height, start+y, n)
                                + body[12+y*width*4:12+(y+n)*width*4]))
        offset = end
    if kinds != {6, 27, 28}:
        raise ValueError("expected three terrain atlas channels")
    return dimensions, chunks


def layout(atlas, metadata=None, requested_batch=None):
    (width, height), chunks = atlas_packets(atlas)
    pitch = width//8
    if metadata is None:
        if requested_batch not in (None, -1):
            raise ValueError("expanded batch requires the Java atlas sidecar manifest")
        batch, floor = -1, 4
        tiles = [{"name": name, "edge": 16 if name == "magma" else pitch//2}
                 for name in BASE_NAMES]
        tile_rows = ROWS
        floor_tile = tiles[4]
    else:
        if (metadata.get("schema"), metadata.get("width"), metadata.get("height"), metadata.get("pitch")) != (1, width, height, pitch):
            raise ValueError("manifest schema or dimensions do not match atlas")
        batch = metadata.get("batch")
        if (type(batch) is not int or batch < -1 or
                (requested_batch is not None and requested_batch != batch)):
            raise ValueError("manifest/export batch mismatch")
        digest = metadata.get("atlas_sha256")
        if batch >= 0 or digest is not None:
            if (not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest) or
                    digest != hashlib.sha256(atlas).hexdigest()):
                raise ValueError("manifest atlas SHA-256 does not match packet bytes")
        tiles = metadata.get("tiles")
        if not isinstance(tiles, list) or not 1 <= len(tiles) <= 24:
            raise ValueError("invalid manifest tile count")
        floor_tile = metadata.get("floor")
        if not isinstance(floor_tile, dict):
            raise ValueError("manifest floor required")
        floor = floor_tile.get("index")
        if type(floor) is not int or floor != (4 if batch == -1 else 24):
            raise ValueError("unexpected floor slot")
        for tile in [*tiles, floor_tile]:
            if not isinstance(tile, dict):
                raise ValueError("invalid tile record")
            if not isinstance(tile.get("name"), str) or not re.fullmatch(r"[a-z0-9_]+", tile["name"]):
                raise ValueError("invalid texture name")
            if type(tile.get("edge")) is not int or tile["edge"] not in (16, 64) or tile["edge"] > pitch:
                raise ValueError("invalid texture edge")
        names = [tile["name"] for tile in tiles]
        if len(names) != len(set(names)):
            raise ValueError("duplicate tile name")
        if floor_tile["name"] != "stone_bricks":
            raise ValueError("unexpected floor texture")
        if batch == -1:
            if names != BASE_NAMES or floor_tile["edge"] != tiles[4]["edge"]:
                raise ValueError("legacy fixture tile order mismatch")
            tile_rows = ROWS
        else:
            tile_rows = [list(range(i, min(i+4, len(tiles)))) for i in range(0, len(tiles), 4)]
    wall_top = 68 if batch == -1 else 63 + len(tile_rows)
    return dict(width=width, height=height, pitch=pitch, batch=batch, tiles=tiles, floor=floor,
                floor_tile=floor_tile, rows=tile_rows, wall_top=wall_top), chunks


def samples(plan):
    return [(row, column, tile) for row, tiles in enumerate(plan["rows"]) for column, tile in enumerate(tiles)]


def camera_plan(plan):
    from math import tan, radians
    result = []
    rows = len(plan["rows"])
    top = plan["wall_top"]
    center_y = top+1-rows/2
    widest = max(map(len, plan["rows"]))
    # Fit six-row fixture and narrower/shorter last batches within fixed FOV.
    dist = max(7, (rows/2+.45)/tan(radians(43)/2))
    result.append(("all", (-dist, center_y, 0), (1,0,0), 43))
    if plan["batch"] == -1:
        # Keep established baseline camera names and positions.
        result = [("all", (-7, 66.5, 0), (1,0,0), 43),
                  ("angled", (-2.45,69.98,-2.15), (2.8,-1.44,2.0), 38)]
        for row in range(5):
            for col in range(2):
                result.append((f"pair-{row}-{col}", (-1.65,68.5-row,2*col-1), (1,0,0), 39))
        for name in ("dry", "wet"):
            result.append((name, (-2.1,66.98,-2.1), (2.1,-.48,1.9), 39))
        return result
    result.append(("angled", (-2.45, top+1.8, -2.15), (2.8,-1.44,2.0), 38))
    for row, column, tile in samples(plan):
        result.append((f"tile-{tile:02d}-{plan['tiles'][tile]['name']}",
                       (-1.65, top+.5-row, column-1.5), (1,0,0), 39))
    # Full wall dry/wet comparison uses precisely the same pose.
    rain_dist = max(dist, (widest+.5)/2)
    for name in ("dry", "wet"):
        result.append((name, (-rain_dist, center_y, -.1), (1,0,0), 43))
    return result


def tile_layer_tint(name):
    if name.endswith("_leaves"):
        return 3, (89, 160, 54, 255)
    if name == "ice":
        return 5, (255,)*4
    if name == "grass_block_side_overlay":
        return 1, (135,194,76,255)
    if name == "grass_block_top":
        return 0, (135,194,76,255)
    return 0, (255,)*4


def wall_geometry(plan):
    """Build exact mesh bytes and a map of column top heights for rain."""
    sections = {}
    width, height, pitch = (plan[k] for k in ("width", "height", "pitch"))
    tiles, batch = plan["tiles"], plan["batch"]

    def block(x, y, z, tile, faces, *, floor=False, force_layer=None, force_tint=None):
        buckets, _, _ = sections.setdefault((x >> 4, y >> 4, z >> 4),
                                             ([bytearray() for _ in range(6)], [], []))
        a, b, c = x % 16, y % 16, z % 16
        for face, points in [(2, [(1,1,0),(1,0,0),(0,0,0),(0,1,0)]),
                             (1, [(0,1,0),(0,1,1),(1,1,1),(1,1,0)]),
                             (4, [(0,1,0),(0,0,0),(0,0,1),(0,1,1)]),
                             (5, [(1,1,1),(1,0,1),(1,0,0),(1,1,0)])]:
            if face not in faces:
                continue
            t = ({2: 3, 7: 6, 10: 11}.get(tile, tile)
                 if batch == -1 and face == 1 and not floor else tile)
            entry = plan["floor_tile"] if floor else tiles[t]
            layer, color = tile_layer_tint(entry["name"])
            if force_layer is not None:
                layer = force_layer
            if force_tint is not None:
                color = force_tint
            size = entry["edge"]
            pad = (pitch-size)/2 + size/1600
            buckets[layer].append({2:4,1:1,4:3,5:2}[face])
            for (dx, dy, dz), (u, v) in zip(points, [(0,0),(0,1),(1,1),(1,0)]):
                buckets[layer].extend(struct.pack(">5f5B", a+dz, b+dy, c+1-dx,
                    (t%8*pitch+pad+.99875*size*u)/width, (t//8*pitch+pad+.99875*size*v)/height,
                    *color, 240))

    columns = {}
    for row, col, tile in samples(plan):
        z = col-2
        y = plan["wall_top"]-row
        name = tiles[tile]["name"]
        if batch >= 0 and name == "grass_block_side_overlay":
            # When shown separately this alpha mask still needs an opaque face.
            backing = next((i for i, t in enumerate(tiles) if t["name"] == "grass_block_side"), None)
            if backing is None:
                # A later isolated overlay can use the manifest's neutral floor.
                block(0, y, z, plan["floor"], [2,1,4,5], floor=True)
            else:
                block(0, y, z, backing, [2,1,4,5])
            block(0, y, z, tile, [2])
        else:
            block(0, y, z, tile, [2,1,4,5])
            if batch == -1 and name == "grass_block_side":
                block(0, y, z, 8, [2])
        columns[(0,z)] = max(y+1, columns.get((0,z),64))
    for x in range(-10, 10):
        for z in range(-9, 10):
            block(x, 63, z, plan["floor"], [1], floor=True)
    return sections, columns


def gallery(plan, chunks, sun):
    from bench_sky_lake import encode_chunk_precip
    from validate_wet_stone import MIN_Y, SCENE, encode_section, encode_lights, environment
    sections, columns = wall_geometry(plan)
    binary = bytearray(frame(11, struct.pack(">Iii", SCENE, MIN_Y, 384)) + chunks)
    binary.extend(frame(16, struct.pack(">BHBBB", 10, 24, 0, 2, 4)))
    binary.extend(environment(0, 100, sun))
    for (x,y,z), (buckets, _, _) in sorted(sections.items()):
        binary.extend(encode_section(x,y,z,buckets))
        binary.extend(encode_lights(SCENE,x,y,z,()))
    for cx in (-1,0):
        for cz in (-1,0):
            cells = [(1<<14) | (1<<12) | (columns.get((cx*16+i%16, cz*16+i//16), 64)-MIN_Y)
                     for i in range(256)]
            binary.extend(encode_chunk_precip(SCENE,cx,cz,cells))
    binary.extend(frame(15, struct.pack(">I", SCENE)))
    return binary


def run(args):
    manifest = args.manifest or Path(str(args.atlas)+".json")
    meta = json.loads(manifest.read_text(encoding="utf-8")) if manifest.exists() else None
    if args.manifest is not None and meta is None:
        raise FileNotFoundError(manifest)
    plan, chunks = layout(args.atlas.read_bytes(), meta, args.batch)
    shots = camera_plan(plan)
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    (out/"capture-plan.json").write_text(json.dumps(dict(plan=plan, shots=shots), indent=2))
    if args.plan_only:
        # Exercise the actual geometry builder, not only the name list.
        wall_geometry(plan)
        print(f"PLAN batch={plan['batch']} tiles={len(plan['tiles'])} shots={len(shots)} (no UE run)")
        return

    import psutil
    from validate_wet_stone import BridgeReplay, SCENE, capture, environment, pose
    (out/'quality.txt').write_text("High")
    (out/'minecraftue-graphics.txt').write_text("exposureMode=0\nexposureBias=20\nlocalExposure=0\nrainWetness=2\n")
    world = gallery(plan, chunks, args.sun)
    command = [str(args.viewer.resolve()), "-RenderOffscreen", "-unattended", "-windowed", "-ResX=1600",
               "-ResY=900", "-ForceRes", "-d3d12", "-sm6", "-NoSound", "-NoSplash", "-NoCrashDialog",
               "-NoScreenMessages", "-NoPauseWhenUnfocused", "-BridgeTrace", "-BridgeQualityTrace",
               "-BridgeHideDebugPanel", "-BridgeQuality=High", f"-BridgePort={args.port}",
               f"-BridgeQualityTraceCsv={out}/time.csv", f"-BridgeWaterP2CaptureDir={out}", f"-BridgeQualityFile={out}/quality.txt",
               f"-AbsLog={out}/renderer.log", f"-UserDir={out}/profile", "-ExecCmds=t.MaxFPS 24"]
    viewer = subprocess.Popen(command, creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        for _ in range(120):
            if viewer.poll() is not None:
                raise RuntimeError(viewer.returncode)
            if any(c.status == "LISTEN" and c.laddr.port == args.port
                   for c in psutil.Process(viewer.pid).net_connections(kind="tcp")):
                break
            time.sleep(.5)
        else:
            raise TimeoutError("viewer")
        with BridgeReplay(args.port, timeout=30) as stream:
            _, eye, direction, fov = shots[0]
            stream.publish_camera(pose(eye, direction, fov))
            stream.sendall(world)
            stream.wait_until(lambda: stream.ready_scene == SCENE and not stream.terrain_leases)
            for name, eye, direction, fov in shots:
                stream.publish_camera(pose(eye, direction, fov))
                if name == "wet":
                    stream.sendall(environment(.95,101,args.sun))
                time.sleep(6 if name == "wet" else 3 if name == "all" else 1.6)
                capture(out, name)
                temp = float(subprocess.check_output(["nvidia-smi","--query-gpu=temperature.gpu","--format=csv,noheader,nounits"]))
                print("GPU", temp, flush=True)
                if temp >= 79:
                    raise RuntimeError("GPU temperature limit")
    finally:
        if viewer.poll() is None:
            viewer.terminate()
        viewer.wait(timeout=20)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("viewer", "atlas", "output"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--manifest", type=Path, help="default: <atlas>.json")
    parser.add_argument("--batch", type=int, help="assert the manifest batch number")
    parser.add_argument("--plan-only", action="store_true", help="validate layout and mesh without running UE")
    parser.add_argument("--port", type=int, default=40964)
    parser.add_argument("--sun", type=float, default=.93)
    run(parser.parse_args())
