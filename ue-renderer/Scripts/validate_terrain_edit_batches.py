"""Exercise terrain edits over the live v30 transport in a separate UE process."""

import argparse
import json
import os
import re
import struct
import subprocess
import time
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageStat

from bridge_v27_replay import BridgeReplay, CAP_TERRAIN_EDIT_BATCH, VERSION, frame, terrain_edit_batch
from validate_v23_renderer import Log, atlas, quad
from validate_v27_shm import empty_lights, verify_priority
from validate_water_p2 import request_capture

SCENE = 1
SIZE = 640, 360
BLUE = 24, 45, 255
GREEN = 28, 255, 30
RED = 255, 28, 24
GRAY = 200, 200, 200


@dataclass
class Boundary:
    name: str
    camera: bytes
    front: tuple[int, int, int]
    back: tuple[int, int, int]
    front_intact: bytes
    front_removed: bytes
    back_hidden: bytes
    back_exposed: bytes


def mesh(section, faces):
    return struct.pack(">3i6I", *section, len(faces) // 101 * 4, 0, 0, 0, 0, 0) + faces + bytes(8)


def boundary(vertical):
    def surface(face, points, color):
        if vertical:
            face = {0: 2, 1: 3, 2: 0, 4: 4, 5: 5}[face]
            points = tuple((x, z, y) for x, y, z in reversed(points))
        return quad(face, points, (*color, 255))

    def panel(x, y, z, color):
        return surface(2, ((x, y, z), (x, y + 1, z), (x + 1, y + 1, z), (x + 1, y, z)), color)

    # Horizontal sections straddle a boundary between UE terrain regions. The vertical pair shares one.
    front, back = ((0, 0, 0), (0, 1, 0)) if vertical else ((0, 0, 3), (0, 0, 4))
    eye, forward, up = ((8.5, 12.0, 8.5), (0, 1, 0), (0, 0, 1)) if vertical else (
        (8.5, 8.5, 60.0), (0, 0, 1), (0, 1, 0))
    pose = frame(5, struct.pack(">I3d8fIB3d", SCENE, *eye, *forward, *up, 55, SIZE[0] / SIZE[1],
                                0, 0, eye[0], eye[1] - 1.62, eye[2]))
    far_wall = b"".join(panel(x, y, 8, RED) for x in range(6, 11) for y in range(6, 11))
    surround = b"".join(panel(x, y, 15, GRAY) for x in range(6, 11) for y in range(6, 11) if (x, y) != (8, 8))
    cavity = b"".join(surface(face, points, GRAY) for face, points in (
        (5, ((8, 8, 15), (8, 9, 15), (8, 9, 16), (8, 8, 16))),
        (4, ((9, 8, 15), (9, 8, 16), (9, 9, 16), (9, 9, 15))),
        (1, ((8, 8, 15), (8, 8, 16), (9, 8, 16), (9, 8, 15))),
        (0, ((8, 9, 15), (9, 9, 15), (9, 9, 16), (8, 9, 16))),
    ))
    return Boundary("vertical" if vertical else "horizontal", pose, front, back,
                    mesh(front, surround + panel(8, 8, 15, BLUE)), mesh(front, surround + cavity),
                    mesh(back, far_wall), mesh(back, far_wall + panel(8, 8, 0, GREEN)))


class Trace:
    def __init__(self, path):
        self.path = path

    def end(self):
        return self.path.stat().st_size

    def lines(self, start):
        with self.path.open("rb") as stream:
            stream.seek(start)
            return stream.read().decode("utf-8", errors="replace").splitlines()

    def wait(self, pattern, start, count=1, timeout=8):
        expression = re.compile(pattern)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            lines = [line for line in self.lines(start) if expression.search(line)]
            if len(lines) >= count:
                return lines
            time.sleep(.005)
        raise AssertionError(f"Missing {pattern!r} ({count} lines) in {self.path} from byte {start}")


def descriptor(bridge, data, batch=0):
    payload = bridge.section(data, empty_lights(SCENE, data), urgent=True, batch=batch)
    assert payload is not None
    return bridge.token, payload


def check_picture(work, label, channel):
    path = work / f"{label}.png"
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        try:
            if path.read_bytes().endswith(b"IEND\xaeB\x60\x82"):
                with Image.open(path) as image:
                    assert image.size == SIZE, (path, image.size)
                    x, y = SIZE[0] // 2, SIZE[1] // 2
                    rgb = ImageStat.Stat(image.convert("RGB").crop((x - 5, y - 5, x + 5, y + 5))).mean
                expected = rgb[channel]
                assert expected > 15 and expected > 1.3 * max(c for i, c in enumerate(rgb) if i != channel), (label, rgb)
                return tuple(round(c, 1) for c in rgb)
        except (FileNotFoundError, PermissionError):
            pass
        time.sleep(.005)
    raise AssertionError(f"No complete screenshot before the deadline for {label}")


def capture(work, label, channel):
    request_capture(work, label)
    return check_picture(work, label, channel)


def stage(trace, start, batch, token):
    line, = trace.wait(rf"Terrain edit batch staged scene={SCENE} batch={batch} token={token} ", start)
    return submitted_frame(line)


def committed(trace, start, token, batch):
    line, = trace.wait(rf"terrain near commit scene={SCENE} token={token} .* batch={batch} ", start)
    return submitted_frame(line)


def submitted_frame(line):
    return int(re.search(r"\bframe=(\d+)\.", line)[1])


def check_commit(trace, start, batch, tokens, expected=None, status="complete"):
    expected = len(tokens) if expected is None else expected
    line, = trace.wait(rf"Terrain edit batch submit scene={SCENE} batch={batch} status={status} "
                       rf"ready={len(tokens)} expected={expected} ", start)
    frame_id = submitted_frame(line)
    assert all(committed(trace, start, token, batch) == frame_id for token in tokens), line
    return frame_id


def exercise_boundary(bridge, trace, work, test, batch, require_rt):
    bridge.publish_camera(test.camera, viewport_generation=bridge.viewport_generation)
    time.sleep(.35)
    capture(work, f"{test.name}-intact", 2)
    for held_picture in (False, True):
        staged_frames = []
        for mining in (True, False):
            mode = "mine" if mining else "place"
            a, b = (test.front_removed, test.back_exposed) if mining else (test.back_hidden, test.front_intact)
            label = f"{test.name}-{mode}-{'held' if held_picture else '50ms'}"
            start = trace.end()
            token_a, first = descriptor(bridge, a, batch)
            token_b, second = descriptor(bridge, b, batch)
            begin = terrain_edit_batch(SCENE, batch, (test.front, test.back))
            sent_at = time.perf_counter()
            bridge.socket.sendall(begin + first)
            # Stage, screenshot and commit are checked in order below. Waiting for
            # two buffered log writes here can exhaust the 200 ms batch deadline.
            if held_picture:
                time.sleep(.050)
                request_capture(work, label)
            due = sent_at + (.150 if held_picture else .050)
            while (remaining := due - time.perf_counter()) > 0:
                time.sleep(remaining)
            gap = (time.perf_counter() - sent_at) * 1000
            bridge.socket.sendall(second)
            if held_picture:
                before = check_picture(work, label, 2 if mining else 1)
            bridge.wait_until(lambda: not bridge.terrain_leases, timeout=10)
            frame_id = check_commit(trace, start, batch, (token_a, token_b))
            stage_a = stage(trace, start, batch, token_a)
            stage_b = stage(trace, start, batch, token_b)
            if held_picture:
                lines = trace.lines(start)
                def position(marker):
                    indexes = [i for i, line in enumerate(lines) if marker in line]
                    assert len(indexes) == 1, (marker, indexes)
                    return indexes[0]
                staged = position(f"Terrain edit batch staged scene={SCENE} batch={batch} token={token_a} ")
                requested = position(f"Bridge screenshot requested: {label}.")
                second_staged = position(f"Terrain edit batch staged scene={SCENE} batch={batch} token={token_b} ")
                assert staged < requested < second_staged and stage_a < stage_b, (label, stage_a, stage_b, gap)
            staged_frames.append(stage_a != stage_b)

            n_regions = 1 if test.name == "vertical" else 2
            updates_per_region = 2 if n_regions == 1 else 1
            trace.wait(rf"Terrain render upload frame={frame_id} regions={n_regions}\.", start)
            commands = trace.wait(rf"TerrainRegion updates={updates_per_region} ", start, count=n_regions)
            assert len(commands) == n_regions, commands
            if require_rt:
                assert all("shadowNotify=1 blas=1 " in line for line in commands), commands
            after = capture(work, f"{label}-committed", 1 if mining else 2)
            detail = f" whileWaiting={before}" if held_picture else ""
            print(f"PASS {label} gap={gap:.1f}ms stages={stage_a},{stage_b} submitFrame={frame_id} "
                  f"regions={n_regions}{detail} committed={after}", flush=True)
            batch += 1
        assert any(staged_frames), f"{test.name}: no edit staged across multiple frames"
    return batch


def verify_fallback_and_overlap(bridge, trace, work, test, batch):
    bridge.publish_camera(test.camera, viewport_generation=bridge.viewport_generation)
    time.sleep(.35)
    start = trace.end()
    token_a, first = descriptor(bridge, test.front_removed, batch)
    bridge.socket.sendall(terrain_edit_batch(SCENE, batch, (test.front, test.back)) + first)
    frame_id = check_commit(trace, start, batch, (token_a,), expected=2, status="timeout")
    capture(work, "timeout-ready-only", 0)
    token_b, late = descriptor(bridge, test.back_exposed, batch)
    bridge.socket.sendall(late)
    committed(trace, start, token_b, batch)
    capture(work, "timeout-late-recovery", 1)
    print(f"PASS missing section timeout frame={frame_id}, late descriptor applied", flush=True)

    ids, restore = zip(*(descriptor(bridge, data) for data in (test.front_intact, test.back_hidden)))
    bridge.socket.sendall(b"".join(restore))
    for token in ids:
        committed(trace, start, token, 0)
    batch += 1
    old_batch, new_batch = batch, batch + 1
    start = trace.end()
    token_a, first = descriptor(bridge, test.front_removed, old_batch)
    bridge.socket.sendall(terrain_edit_batch(SCENE, old_batch, (test.front, test.back)) + first)
    stage(trace, start, old_batch, token_a)
    extra = (1, 0, 4)
    stale, stale_part = descriptor(bridge, test.back_hidden, old_batch)
    token_b, fresh = descriptor(bridge, test.back_exposed, new_batch)
    token_c, additional = descriptor(bridge, mesh(extra, b""), new_batch)
    bridge.socket.sendall(terrain_edit_batch(SCENE, new_batch, (test.back, extra)) + stale_part + fresh + additional)
    frame_id = check_commit(trace, start, new_batch, (token_a, token_b, token_c))
    bridge.wait_until(lambda: not bridge.terrain_leases, timeout=10)
    assert not any(f" token={stale} " in line and "near commit" in line for line in trace.lines(start))
    capture(work, "overlap-latest", 1)
    print(f"PASS overlapping batches merged, stale token {stale} released, submitFrame={frame_id}", flush=True)

    batch = new_batch + 1
    never_loaded = (2, 0, 4)
    start = trace.end()
    token_a, ready = descriptor(bridge, test.front_intact, batch)
    bridge.socket.sendall(terrain_edit_batch(SCENE, batch, (test.front, never_loaded)) + ready)
    stage(trace, start, batch, token_a)
    bridge.socket.sendall(frame(3, struct.pack(">ii", never_loaded[0], never_loaded[2])))
    check_commit(trace, start, batch, (token_a,))
    late_token, canceled = descriptor(bridge, mesh(never_loaded, b""), batch)
    bridge.socket.sendall(canceled)
    bridge.wait_until(lambda: not bridge.terrain_leases, timeout=10)
    assert not any(f"token={late_token} " in line and "near commit" in line for line in trace.lines(start))
    print("PASS unload cancels a missing member and releases a late lease", flush=True)


def isolated_edits(bridge, trace, work, test, count, early):
    """Only UE descriptor-to-commit time. Never label this as player input latency."""
    rows = []
    for i in range(count):
        start = trace.end()
        token, packet = descriptor(bridge, test.front_removed if i % 2 == 0 else test.front_intact)
        bridge.socket.sendall(packet)
        bridge.wait_until(lambda: not bridge.terrain_leases, timeout=10)
        line, = trace.wait(rf"terrain near commit scene={SCENE} token={token} .* batch=0 ", start)
        dispatch, = trace.wait(rf"terrain near dispatch scene={SCENE} token={token} ", start)
        assert f"early={int(early)}" in dispatch, dispatch
        elapsed = float(re.search(r"sinceDescriptorMs=([\d.]+) ", line)[1])
        rows.append(dict(token=token, frame=submitted_frame(line), descriptorToCommitMs=elapsed))
    values = sorted(row["descriptorToCommitMs"] for row in rows)
    summary = dict(early=early, count=len(rows), p50=values[(count * 50 - 1) // 100],
                   p95=values[(count * 95 - 1) // 100], maximum=values[-1])
    (work / "isolated-edits.json").write_text(json.dumps(dict(summary=summary, samples=rows), indent=2),
                                               encoding="utf-8")
    print("Isolated descriptor-to-commit (ms)", summary, flush=True)


def run_cases(port, work, require_rt, isolated=0, early=True, isolated_only=False):
    trace = Trace(work / "renderer.log")
    horizontal, vertical = boundary(False), boundary(True)
    environment = struct.pack(">IBBBB6fI3ff4fBBH", SCENE, 0, 0, 0, 0, .33, 0, 0, 0, 0, 0, 0x88A9FF,
                              .3, .45, .66, 120, 0, 0, 0, 0, 0, 0, 0)
    with BridgeReplay(port, timeout=30) as bridge:
        assert struct.unpack_from("<Q", bridge.control, 16)[0] & CAP_TERRAIN_EDIT_BATCH
        bridge.sendall(frame(11, struct.pack(">Iii", SCENE, 0, 256)) + atlas(6) + atlas(27) + atlas(28) + frame(24, environment))
        bridge.publish_camera(horizontal.camera)
        initial = b"".join(bridge.section(data, empty_lights(SCENE, data))
                           for test in (horizontal, vertical) for data in (test.front_intact, test.back_hidden))
        bridge.socket.sendall(initial + frame(15, struct.pack(">I", SCENE)))
        bridge.wait_until(lambda: bridge.ready_scene == SCENE and not bridge.terrain_leases, timeout=60)
        time.sleep(2)
        if isolated:
            isolated_edits(bridge, trace, work, horizontal, isolated, early)
            if isolated_only:
                return
        batch = exercise_boundary(bridge, trace, work, horizontal, 1, require_rt)
        batch = exercise_boundary(bridge, trace, work, vertical, batch, require_rt)
        verify_fallback_and_overlap(bridge, trace, work, horizontal, batch)
        closing = trace.end()
    trace.wait("Minecraft bridge disconnected", closing)
    if require_rt:
        print("PASS merged shadow invalidation and one BLAS rebuild per updated region", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, default=Path(__file__).resolve().parent.parent / "MinecraftUEViewer.uproject")
    parser.add_argument("--engine", type=Path, default=Path(r"D:\Program Files\Epic Games\UE_5.8"))
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--require-rt", action="store_true")
    parser.add_argument("--quality", choices=("Performance", "Balanced", "High", "Ultra", "Cinematic", "RasterHigh"),
                        help="pin the same UE quality preset on both runs, otherwise use the project default")
    parser.add_argument("--isolated-edits", type=int, default=0, help="even count of additional single-section edits")
    parser.add_argument("--isolated-only", action="store_true", help="time dispatch separately from screenshot validation")
    parser.add_argument("--defer-decode", action="store_true", help="control run without early UE dispatch")
    args = parser.parse_args()
    if args.isolated_edits < 0 or args.isolated_edits % 2:
        parser.error("--isolated-edits must be even and non-negative to restore the scene")
    if args.isolated_only and (not args.isolated_edits or args.require_rt):
        parser.error("--isolated-only requires --isolated-edits and cannot verify --require-rt")
    work = args.output.resolve()
    work.mkdir(parents=True)
    temp = work / "tmp"
    temp.mkdir()
    ready = work / "ready.txt"
    exe = args.engine / "Engine/Binaries/Win64/UnrealEditor.exe"
    project = args.project.resolve()
    (work / "minecraftue-graphics.txt").write_text("renderScale=100\nframeGenMultiplier=0\nmotionBlur=0\nphotoTrigger=0\n",
                                                  encoding="ascii")
    flags = ("-game -RenderOffscreen -unattended -windowed -ForceRes -d3d12 -sm6 -NoSplash -NoLiveCoding -NoSound -LOGFLUSHINTERVAL=0.005 "
             "-NoCrashDialog -NoScreenMessages -NoPauseWhenUnfocused -BridgeTrace -BridgeRegionTrace -BridgeQualityTrace "
             "-BridgeHideDebugPanel -ini:Engine:[/Script/Engine.Engine]:GameViewportClientClassName=/Script/Engine.GameViewportClient")
    params = {"ResX": SIZE[0], "ResY": SIZE[1], "AbsLog": work / "renderer.log", "UserDir": work / "profile",
              "BridgeWaterP2CaptureDir": work, "BridgeQualityFile": work / "quality.txt",
              "ExecCmds": f"t.MaxFPS 60,r.AntiAliasingMethod 1,r.VoxGlint.EarlyTerrainDecode {int(not args.defer_decode)}"}
    if args.quality:
        params["BridgeQuality"] = args.quality
    command = subprocess.list2cmdline((str(exe), str(project))) + " " + flags + " "
    command += " ".join(f'-{key}="{value}"' for key, value in params.items())
    env = {**os.environ, "MCUE_READY_FILE": str(ready), "TEMP": str(temp), "TMP": str(temp)}
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    print(f"Evidence {work}", flush=True)
    process = subprocess.Popen(command, executable=exe, cwd=project.parent, env=env, startupinfo=startup)
    try:
        deadline = time.monotonic() + 180
        while not ready.is_file():
            if process.poll() is not None or time.monotonic() >= deadline:
                raise RuntimeError(f"UE startup failed (exit={process.poll()}): see {work / 'renderer.log'}")
            time.sleep(.10)
        pid, version, port = map(int, ready.read_text(encoding="ascii").split())
        assert (pid, version) == (process.pid, VERSION)
        run_cases(port, work, args.require_rt, args.isolated_edits, not args.defer_decode, args.isolated_only)
        # The legacy path must receive and clear both sources. Selection of active lights depends on the quality preset.
        if not args.isolated_only:
            verify_priority(port, Log(work / "renderer.log"), require_active_lights=False)
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=15)


if __name__ == "__main__":
    main()
