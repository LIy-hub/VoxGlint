"""Drive the v30 gameplay fixes over the Windows bridge and check offscreen captures."""

import argparse
from collections import defaultdict
from io import BytesIO
import json
import math
from pathlib import Path
import re
import struct
import time
from zipfile import ZipFile

import numpy as np
from PIL import Image

from bench_sky_lake import (
    TILE_STONE, TILE_WOOD, box_quads, build_atlases, camera_frame, encode_chunk_precip, encode_lights, encode_section,
)
from bridge_v27_replay import BridgeReplay, frame, frames


SCENE = 1
ORE_TILE = 10


def texture_atlas(client_jar):
    textures = {TILE_STONE: "stone", TILE_WOOD: "oak_log", ORE_TILE: "iron_ore"}
    with ZipFile(client_jar) as jar:
        for kind, body in frames(build_atlases()):
            if kind == 6:
                atlas = Image.frombytes("RGBA", (128, 128), body[12:], "raw", "BGRA")
                for tile, name in textures.items():
                    image = Image.open(BytesIO(jar.read(f"assets/minecraft/textures/block/{name}.png")))
                    atlas.paste(image.resize((32, 32), Image.Resampling.NEAREST), (tile % 4 * 32, tile // 4 * 32))
                body = body[:12] + atlas.tobytes("raw", "BGRA")
            yield frame(kind, body)


def environment(night=0.0, held=0, *, outside=False):
    flags = 0x10 if outside else 0x30  # Known vanilla sky light, zero underground.
    env = struct.pack(">IBBBB6fI3ff4fBBH", SCENE, 0, 0, 0, flags, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0,
                      0x8CB1FF, 0.55, 0.69, 0.88, 300.0, night, 0.0, 0.0, 0.0,
                      held, int(held > 0), 2400 if held else 0)
    return frame(24, env)


def pose(eye, direction, *, local=False):
    packet = camera_frame(SCENE, 30, eye, direction)
    feet = eye[0], eye[1] - 1.62, eye[2]
    return packet[:-25] + struct.pack(">B3d", 1, *feet) if local else packet


def room(sections, x0, x1, y0, y1, z0, z1):
    def add(x, y, z, face, tile=TILE_STONE):
        cell = sections[x // 16, y // 16, z // 16]
        lx, ly, lz = x % 16, y % 16, z % 16
        cell[0].extend(box_quads(lx, ly, lz, lx + 1, ly + 1, lz + 1, tile, tile, faces=face, light=0))

    for x in range(x0, x1):
        for z in range(z0, z1):
            add(x, y0 - 1, z, "U")
            add(x, y1, z, "D")
        for y in range(y0, y1):
            add(x, y, z0 - 1, "S")
            tile = TILE_WOOD if -1 <= x <= 0 else ORE_TILE if x >= 1 else TILE_STONE
            add(x, y, z1, "N", tile)
    for y in range(y0, y1):
        for z in range(z0, z1):
            add(x0 - 1, y, z, "E")
            add(x1, y, z, "W")


def first_person_geometry(space, coords, normal):
    vertices = b"".join(struct.pack(">5f4B3b3B", *position, u, v, 185, 182, 179, 255, *normal, 0, 0xA0, 0)
                        for position, (u, v) in zip(coords, ((0, 0), (1, 0), (1, 1), (0, 1))))
    mesh = frame(30, struct.pack(">IBIIBBI", SCENE, space, 1, 0, 0, 4, 4) + vertices)
    batch = frame(31, struct.pack(">IBfHII3d5f", SCENE, space, 68.0 if space == 1 else 0.0, 1,
                                  1, 0, 0, 0, 0, 0, 0, 0, 1, 1))
    return mesh + batch


def capture(bridge, directory, name, settle=0.9):
    end = time.monotonic() + settle
    while time.monotonic() < end:
        bridge.receive(0.03)
    shot = directory / f"{name}.png"
    request = directory / "capture-request.txt"
    request.write_text(name, encoding="ascii")
    bridge.wait_until(lambda: shot.is_file() and shot.stat().st_size > 0, timeout=25)
    return read_image(shot)


def read_image(path):
    for _ in range(30):
        try:
            return np.asarray(Image.open(path).convert("RGB"))
        except (OSError, PermissionError):
            time.sleep(0.05)
    raise RuntimeError(f"Could not read {path}")


def patch(image, x0, y0, x1, y1):
    h, w, _ = image.shape
    return image[round(y0 * h):round(y1 * h), round(x0 * w):round(x1 * w)]


def beacon(*segments):
    return frame(42, struct.pack(">I3iH", SCENE, 32, 65, 256, len(segments))
                 + b"".join(struct.pack(">HI", height, rgb) for height, rgb in segments))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--captures", type=Path, required=True)
    parser.add_argument("--minecraft-client", type=Path, required=True)
    args = parser.parse_args()
    output = args.captures
    output.mkdir(parents=True, exist_ok=True)

    sections = defaultdict(lambda: [bytearray() for _ in range(6)])
    room(sections, -4, 5, 25, 31, -5, 5)
    room(sections, 0, 1, 26, 28, 20, 41)
    for z in (0, 256):
        for x in range(30, 35):
            sections[x // 16, 4, z // 16][0].extend(box_quads(
                x % 16, 0, 0, x % 16 + 1, 1, 4, TILE_STONE, TILE_STONE))

    with BridgeReplay(args.port, timeout=25) as bridge:
        assert struct.unpack_from("<Q", bridge.control, 16)[0] & (1 << 8)
        bridge.sendall(frame(11, struct.pack(">Iii", SCENE, -64, 384)))
        bridge.sendall(frame(16, struct.pack(">BHBBB", 16, 0, 0, 2, 4)))
        bridge.sendall(b"".join(texture_atlas(args.minecraft_client)))
        bridge.sendall(environment())
        bridge.sendall(pose((0.5, 27.5, 0.5), (0, 0, 1)))
        for key, buckets in sections.items():
            bridge.sendall(encode_section(*key, buckets, 30) + encode_lights(SCENE, *key, ()))
        for x in (-1, 0):
            for z in range(-1, 3):
                bridge.sendall(encode_chunk_precip(SCENE, x, z, [(1 << 14) | (57 + 64)] * 256))
        bridge.sendall(frame(15, struct.pack(">I", SCENE)))
        bridge.wait_until(lambda: bridge.ready_scene == SCENE and not bridge.terrain_leases)

        off = capture(bridge, output, "cave-off", 3)
        bridge.sendall(environment(night=1))
        on = capture(bridge, output, "cave-night-vision", 2)
        bridge.sendall(environment())
        restored = capture(bridge, output, "cave-restored", 1.5)

        # The hand plane has zero packed light. The hidden world body projects a world shadow in this view.
        bridge.sendall(first_person_geometry(1, ((0.20, -0.37, -0.8), (0.53, -0.37, -0.8),
                                                (0.53, -0.13, -0.8), (0.20, -0.13, -0.8)), (0, 0, 127)))
        bridge.sendall(first_person_geometry(2, ((-0.30, 0, 0.23), (0.30, 0, 0.23),
                                                (0.30, 1.80, 0.23), (-0.30, 1.80, 0.23)), (0, 0, -127)))
        bridge.sendall(pose((0.58, 27.62, 23.0), (0, 0, 1), local=True))
        hand_off = capture(bridge, output, "hand-off", 2)
        bridge.sendall(environment(held=14))
        hand_on = capture(bridge, output, "hand-warm", 2)

        log = output / "renderer.log"
        motion_start = log.stat().st_size
        motion = []
        for step in range(56):
            phase = step / 55
            x = 0.70 + 0.24 * math.sin(phase * 2 * math.pi)
            angle = 1.30 * math.sin(phase * 2 * math.pi)
            bridge.sendall(pose((x, 27.62, 23 + 7 * phase), (math.sin(angle), 0, math.cos(angle)), local=True))
            motion.append(capture(bridge, output, f"held-motion-{step:02d}", 0.035))
        motion_end = log.stat().st_size

        bridge.sendall(environment(outside=True))
        bridge.sendall(pose((32.5, 75, 0.5), (0, 0, 1)))
        no_beam = capture(bridge, output, "beacon-before", 2)
        bridge.sendall(beacon((8, 0xFFFFFF), (2048, 0xD22A8D)))
        beam = capture(bridge, output, "beacon-256-blocks", 1.5)
        bridge.sendall(frame(3, struct.pack(">ii", 2, 16)))
        drop = capture(bridge, output, "beacon-chunk-unloaded", 1)
        bridge.sendall(beacon())

    region = patch(off, 0.18, 0.23, 0.82, 0.77)
    recovered = patch(restored, 0.18, 0.23, 0.82, 0.77)
    assert np.max(region) == 0 and np.array_equal(region, recovered), (int(region.max()), int(recovered.max()))
    textures = [patch(on, left, 0.41, right, 0.57) for left, right in ((0.22, 0.30), (0.46, 0.54), (0.66, 0.74))]
    texture_std = [round(float(tile.std(axis=(0, 1)).mean()), 2) for tile in textures]
    assert min(texture_std) > 3.0, texture_std

    hand_roi = (0.63, 0.66, 0.70, 0.73)
    warm = patch(hand_on, *hand_roi).mean(axis=(0, 1))
    unlit = patch(hand_off, *hand_roi).mean(axis=(0, 1))
    assert warm[0] > unlit[0] + 12 and warm[0] > warm[2] + 12, (unlit, warm)
    hand_rgb = np.asarray([patch(shot, *hand_roi).mean(axis=(0, 1)) for shot in motion])
    hand_luma = hand_rgb @ [0.2126, 0.7152, 0.0722]
    max_luma_delta = float(np.abs(np.diff(hand_luma)).max())

    raw_log = log.read_bytes()
    trace = raw_log[motion_start:motion_end].decode("utf-8", errors="replace")
    telemetry = re.findall(r"HeldLight level=(\d+) anchor=X=[-0-9.]+ Y=([-0-9.]+) Z=[-0-9.]+ "
                           r"offset=X=([-0-9.]+) Y=([-0-9.]+) Z=([-0-9.]+) "
                           r"actual=X=([-0-9.]+) Y=([-0-9.]+) Z=([-0-9.]+) intensity=(\d+(?:\.\d+)?)", trace)
    assert len(telemetry) >= 56
    telemetry = np.asarray(telemetry, dtype=float)
    assert np.all(telemetry[:, 0] == 14) and np.ptp(telemetry[:, 8]) == 0
    assert np.all((-100 < telemetry[:, 1] + telemetry[:, 6]) & (telemetry[:, 1] + telemetry[:, 6] < 0))
    retracts = int(np.count_nonzero(np.linalg.norm(telemetry[:, 5:8], axis=1) + 0.5 <
                                    np.linalg.norm(telemetry[:, 2:5], axis=1)))
    assert retracts > 0
    # Turns change the view angle and exposure. Reject a loss of direct light or a large brightness jump.
    assert hand_luma.min() > unlit @ [0.2126, 0.7152, 0.0722] + 70 and max_luma_delta < 45, hand_luma

    def magenta(image):
        pixels = patch(image, 0.48, 0.1, 0.52, 0.5).astype(int)
        return int(np.count_nonzero((pixels[:, :, 0] - pixels[:, :, 1] > 30) & (pixels[:, :, 2] - pixels[:, :, 1] > 10)))

    beacon_pixels = magenta(beam)
    assert beacon_pixels > 80 and magenta(no_beam) == 0 and magenta(drop) == 0, beacon_pixels
    assert b"pos=(32,65,256) segments=2" in raw_log

    results = dict(cave_rgb_off_max=int(region.max()), cave_return_matches=True, texture_std_srgb=texture_std,
                   hand_unlit_rgb=unlit.round(1).tolist(), hand_warm_rgb=warm.round(1).tolist(),
                   hand_motion_captures=len(motion), held_render_samples=len(telemetry), held_wall_retractions=retracts,
                   held_luma_range_srgb=np.round([hand_luma.min(), hand_luma.max()], 2).tolist(),
                   held_max_adjacent_luma_delta=round(max_luma_delta, 2),
                   beacon_distance_blocks=256, beacon_magenta_pixels=beacon_pixels, beacon_unload_pixels=magenta(drop))
    (output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
