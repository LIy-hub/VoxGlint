"""Exercise one UE process across fresh v30 connections and stale section handoffs.

Use a dedicated offscreen editor with -BridgeTrace -BridgeRegionTrace
-VoxArchSceneTransition -forcelogflush. This checks CPU receipts, not GPU fences.
"""
import argparse
import json
import math
from pathlib import Path
import re
import struct
import time

from bridge_v27_replay import BridgeReplay, frame
from validate_v23_renderer import Log, camera_frame, floor, section
from validate_v27_shm import ATLAS, empty_lights


def world(scene, height, layout):
    body = struct.pack(">Iii", scene, -64 if height else 0, height)
    if layout:
        body += struct.pack(">Bq", 1, 19)
    if layout == 2:
        name = b"minecraft:overworld"
        body += struct.pack(">HH", 0, len(name)) + name
    return frame(11, body)


def pose(scene):
    sample = bytearray(camera_frame(1, (7.5, 7.38, -16.5)))
    struct.pack_into(">I", sample, 5, scene)
    return sample


def cycle(port, log, index):
    start = log.end()
    mesh = section(0, 0, floor(8, 8) + floor(9, 8), b"")[5:]
    with BridgeReplay(port, timeout=40) as peer:
        peer.publish_camera(pose(1))
        peer.sendall(world(1, 384, index % 3) + ATLAS)
        first = peer.section(mesh, empty_lights(1, mesh), urgent=True)
        peer.socket.sendall(first + frame(15, struct.pack(">I", 1)))
        peer.wait_until(lambda: peer.ready_scene == 1 and not peer.terrain_leases)
        log.wait(r"V27 terrain near commit scene=1 token=1 ", after=start)
        # In one reliable write, supersede the same coordinates across a world boundary.
        stale = peer.section(mesh, empty_lights(1, mesh), urgent=True)
        peer.scene = 2
        fresh = peer.section(mesh, empty_lights(2, mesh), urgent=True)
        peer.publish_camera(pose(2))
        peer.socket.sendall(stale + world(2, 384, (index + 1) % 3)
                            + ATLAS + fresh + frame(15, struct.pack(">I", 2)))
        peer.wait_until(lambda: peer.ready_scene == 2 and not peer.terrain_leases)
        log.wait(r"V27 terrain near commit scene=2 token=3 ", after=start)
        if peer.release_order != [1, 2, 3]:
            raise AssertionError(f"lease order {peer.release_order}")
        peer.socket.sendall(world(3, 0, 0))
        log.wait(r"World 3: minY=0 height=0 ", after=start)
    log.wait("Minecraft bridge disconnected", after=start)
    log.wait(r"VoxArchSceneTransition actor=\d+ cause=1 .*completed=[01]", after=start)
    with log.path.open("rb") as source:
        source.seek(start)
        text = source.read().decode("utf8", errors="replace")
    if re.search(r"V27 terrain near commit scene=1 token=2 |Fatal error|Assertion failed|Ensure condition failed", text):
        raise AssertionError("stale work committed or renderer error")
    events = [dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", line))
              for line in text.splitlines() if "VoxArchSceneTransition actor=" in line]
    if [(e["cause"], e["newScene"]) for e in events] != [(0, 1), (0, 2), (0, 3), (1, 0)]:
        raise AssertionError(events)
    for e in events:
        if not e["completed"] or not e["identityKnown"] or e["connection"] != events[0]["connection"]:
            raise AssertionError(e)
    if any(e["oldGeneration"] != prev["newGeneration"] or e["ordinal"] != prev["ordinal"] + 1
           for prev, e in zip(events, events[1:])):
        raise AssertionError("broken generation chain")
    return events


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--cycles", type=int, default=30)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--duration", type=float, default=0, help="minimum soak duration in seconds")
    parser.add_argument("--interval", type=float, default=0)
    parser.add_argument("--renderer-pid", type=int,
                        help="Sample resident and private bytes, threads and handles after each disconnect (psutil)")
    args = parser.parse_args()
    if args.cycles < 1 or not all(math.isfinite(t) and t >= 0 for t in (args.duration, args.interval)) or not __debug__:
        parser.error("require positive cycles, nonnegative durations and Python assertions")
    process = None
    if args.renderer_pid is not None:
        import psutil
        process = psutil.Process(args.renderer_pid)
        if not any(c.laddr.port == args.port and c.status == psutil.CONN_LISTEN for c in process.net_connections("tcp")):
            parser.error("renderer PID does not own the listening port")
    start = time.monotonic()
    last = 0
    count = 0
    with args.output.open("x", encoding="utf8") as out:
        while count < args.cycles or time.monotonic() - start < args.duration:
            if count:
                time.sleep(args.interval)
            events = cycle(args.port, Log(args.log), count)
            if events[0]["connection"] <= last or events[0]["oldGeneration"] != 0:
                raise AssertionError("previous connection reused")
            last = events[0]["connection"]
            count += 1
            row = {"round": count, "elapsed": time.monotonic() - start, "events": events}
            if process is not None:
                with process.oneshot():
                    mem = process.memory_info()
                    row["renderer"] = dict(pid=process.pid, rss=mem.rss, private=mem.private,
                                           threads=process.num_threads(), handles=process.num_handles())
            print(json.dumps(row), file=out, flush=True)
            print(f"PASS cycle={count} connection={last} ordinal={events[-1]['ordinal']}", flush=True)


if __name__ == "__main__":
    main()
