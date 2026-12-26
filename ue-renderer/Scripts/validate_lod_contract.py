"""Run LOD contract acceptance through UE D3D12, v30 shared memory and an isolated Anvil fixture."""

import argparse
from contextlib import contextmanager
import json
import mmap
import socket
import struct
import subprocess
import sys
import time
import uuid
from pathlib import Path

from bridge_v27_replay import BridgeReplay, frame
from validate_v23_renderer import atlas, dynamic_mesh, instance, quad, section


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from lod_capture_contract import read_json, required_near_columns, write_json
from prism_foundry.nbt_anvil import (DATA_VERSION, TAG_COMPOUND, dumps_nbt, nbt_byte,
                                    nbt_compound, nbt_int, nbt_list, nbt_string, write_mca_file)


RADIUS = 96
POSE = frame(5, struct.pack(">I3d8fIB3d", 1, 8, 29, 8, 0, 0, 1, 0, 1, 0, 68, 16 / 9, 0, 1, 8, 27.38, 8))
FACE = quad(1, ((0, 15, 0), (0, 15, 16), (16, 15, 16), (16, 15, 0)))
ENVIRONMENT = frame(24, struct.pack(">IBBBB6fI3ff", 1, 0, 0, 0, 0, .58, 0, 0, 0, 0, 0, 0x88A9FF, .6, .7, .9, 1.0))
CASES = ("near-strict", "budget-game", "budget-strict", "game-default", "strict-pass", "strict-drift", "tile-cap", "near-intent-missing")


def prepare_save(save):
    if (save / "fixture.ready").is_file():
        return
    # Two disjoint opaque slabs give a predictable working set, independent of generated terrain and resources.
    sections = [{"Y": nbt_byte(y), "block_states": nbt_compound({
        "palette": nbt_list(TAG_COMPOUND, [{"Name": nbt_string("minecraft:stone")}])})} for y in (0, 4)]
    for rz in range(-RADIUS // 32, RADIUS // 32):
        for rx in range(-RADIUS // 32, RADIUS // 32):
            chunks = {(x, z): dumps_nbt(nbt_compound({
                "DataVersion": nbt_int(DATA_VERSION), "xPos": nbt_int(rx * 32 + x), "zPos": nbt_int(rz * 32 + z),
                "Status": nbt_string("minecraft:full"), "sections": nbt_list(TAG_COMPOUND, sections),
            })) for z in range(32) for x in range(32)}
            write_mca_file(str(save / "region" / f"r.{rx}.{rz}.mca"), chunks)
    (save / "fixture.ready").touch()


def near_state(effective, requested, synced=0):
    # Client option stays at the request while the announced server radius caps it.
    reasons = 8 | (2 if effective < requested else 0)
    return frame(47, struct.pack(">IBBBBHii", 1, effective, requested, effective, reasons, synced, 0, 0))


def columns(rd):
    return [(x, z) for z in range(-rd, rd + 1) for x in range(-rd, rd + 1)
            if max(abs(x) - 1, 0)**2 + max(abs(z) - 1, 0)**2 < rd**2]


@contextmanager
def start_renderer(editor, directory, port, options):
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    cmd = [str(editor), str(ROOT / "ue-renderer/MinecraftUEViewer.uproject"), "-game", "-d3d12", "-sm6",
           "-noraytracing", "-RenderOffscreen", "-windowed", "-ResX=640", "-ResY=360", "-ForceRes",
           "-NoSplash", "-NoLiveCoding", "-NoSound", "-unattended", "-NoCrashDialog", "-NoPauseWhenUnfocused",
           "-forcelogflush", "-stdout", "-FullStdOutLogOutput",
           f"-BridgePort={port}", f"-UserDir={directory / 'profile'}", f"-AbsLog={directory / 'renderer.log'}",
           f"-ClipmapTelemetryDir={directory}", *options]
    write_json(directory / "command.json", cmd)
    with (directory / "console.log").open("wb") as log:
        process = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, startupinfo=startup)
        try:
            deadline = time.monotonic() + 180
            while True:
                if process.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError(f"Renderer failed to initialize: {directory / 'renderer.log'}")
                if (directory / "lod_status.json").is_file():
                    # The status writer starts on the first world tick, after the bridge opens its listener.
                    break
                time.sleep(.1)
            yield process
        except Exception:
            if process.poll() is None:
                time.sleep(2)
            (directory / "renderer-returncode.txt").write_text(str(process.poll()), encoding="ascii")
            raise
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=30)


def write_take(directory, frame_count):
    output = directory / "take"
    trajectory = directory / "trajectory.csv"
    trajectory.write_text("".join(
        f"{i},{i / 30:.4f},{8 + min(i, 4) * 16},29,8,0,8,68,0,0,0,.2,1,1,2200,8000,9500,.9,1,1,1\n"
        for i in range(frame_count)), encoding="ascii")
    config = directory / "shot.ini"
    config.write_text(f"Trajectory={trajectory}\nOutputDir={output}\nWarmupFrames=5\nFixedFps=30\n"
                      "Passes=clean\nRequireClipmap=1\nWriteRaw=0\nWritePng=1\nLodPreflightTimeoutSeconds=180\n",
                      encoding="utf-8")
    return config


def run_cli(directory, phase, *args, expected_code, name=None):
    report = directory / ((name or phase) + ".json")
    command = [sys.executable, str(ROOT / "tools/lod_capture_contract.py"), phase, *map(str, args), "--report", str(report)]
    result = subprocess.run(command, capture_output=True, text=True, timeout=10)
    assert result.returncode == expected_code, result.stdout + result.stderr
    return read_json(report)


def run_case(editor, root, case, save=None, budget_mib=8, expect_budget_pass=False, backend=0):
    directory = root / case
    directory.mkdir()
    save = save or root / "AnvilFixture"
    requested = 32 if case == "near-strict" else 16
    effective = 16
    ultra = case in ("near-strict", "budget-game", "budget-strict", "tile-cap")
    strict = case not in ("budget-game", "game-default")
    density, max_voxel = (200, 4) if ultra else (100, 16)
    frame_count = 240 if case == "strict-drift" else 5
    options = [f"-ClipmapCache={root / 'cache'}", f"-ClipmapBackend={backend}"]
    if strict:
        options += [f"-BridgeShotConfig={write_take(directory, frame_count)}"]
    if case.startswith("budget-"):
        options += [f"-ClipmapMemoryBudgetMiB={budget_mib}"]
    if case == "tile-cap":
        options += ["-ClipmapTileCap=100"]
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    with start_renderer(editor, directory, port, options) as process, BridgeReplay(port, timeout=30) as bridge:
        capabilities, = struct.unpack_from("<Q", bridge.control, 16)
        assert capabilities & (1 << 20), hex(capabilities)
        save_bytes = str(save).encode("utf-8")
        dimension = b"minecraft:overworld"
        world = frame(11, struct.pack(">IiiBqHH", 1, -64, 384, 1, 0, len(save_bytes), len(dimension)) + save_bytes + dimension)
        config_sources = 4 if case == "near-intent-missing" else 5
        request = frame(46, struct.pack(">IBBHHBB", 1, int(strict), requested, RADIUS, density, max_voxel, config_sources))
        settings = frame(44, struct.pack(">BHBBHB", 3, RADIUS, 2, 3 if ultra else 1, density, max_voxel))
        hud_id = uuid.uuid4()
        with mmap.mmap(-1, 3 * 64 * 1024 * 1024, tagname="{" + str(hud_id).upper() + "}") as hud:
            hud[:16] = bytes(16)
            initial_rd = 10 if case == "strict-pass" else effective
            initial = settings + world + request + near_state(initial_rd, requested)
            initial += frame(16, struct.pack(">BHBBB", effective, 60, 0, 0, 1))
            initial += POSE + ENVIRONMENT + b"".join(map(atlas, (6, 27, 28)))
            initial += frame(10, hud_id.bytes + struct.pack(">HHBBII", 2, 2, 0, 0, 0, 0))
            bridge.sendall(initial)
            status_path = directory / "lod_status.json"
            if case == "strict-pass":
                def saw_bootstrap_view():
                    try:
                        bootstrap = read_json(status_path)
                        return bootstrap.get("FallbackFlags") == 1 and bootstrap.get("EffectiveNearRd") == initial_rd
                    except (OSError, ValueError):
                        return False
                bridge.wait_until(saw_bootstrap_view)
                bridge.sendall(near_state(effective, requested))
            pre_args = ("--status", status_path, "--near-rd", requested, "--radius", RADIUS,
                        "--density", density, "--max-voxel", max_voxel, "--timeout", 2)
            expected_flag = {"near-strict": 1, "budget-strict": 2, "tile-cap": 4}.get(case)
            if case == "budget-strict" and expect_budget_pass:
                expected_flag = None
            strict_success = case == "strict-pass" or (case == "budget-strict" and expect_budget_pass)
            if not expected_flag and case != "near-intent-missing":
                bridge.sendall(section(0, 0, FACE, b"") + frame(15, struct.pack(">I", 1)))
                bridge.wait_until(lambda: bridge.ready_scene == 1)
                if strict:
                    hand = bytearray(instance((0, 0, 0), space=1))
                    struct.pack_into(">f", hand, 10, 65.0)
                    bridge.sendall(dynamic_mesh(1) + hand)
                near_columns = columns(effective)
                for start in range(0, len(near_columns), 32):
                    batch = near_columns[start:start + 32]
                    bridge.sendall(near_state(effective, requested, start) + b"".join(
                        section(x, z, FACE, b"") for x, z in batch if (x, z) != (0, 0)))
                    bridge.wait_until(lambda: not bridge.terrain_leases)
                bridge.sendall(near_state(effective, requested, len(near_columns)))
            deadline = time.monotonic() + 170
            next_heartbeat = 0
            drifted = False
            ready = None
            while time.monotonic() < deadline:
                try:
                    status = read_json(status_path)
                except (OSError, ValueError):
                    status = {}
                missing_intent = case == "near-intent-missing" and status.get("BlockReason") == "ExplicitNearRequestRequired"
                settled = case != "near-strict" or status.get("bNearViewStable")
                if (expected_flag and settled and status.get("FallbackFlags", 0) & expected_flag) or missing_intent:
                    assert status["FallbackFlags"] == (expected_flag or 0), status
                    reason = status["BlockReason"] if missing_intent else status["FallbackNames"][0]
                    pre = run_cli(directory, "preflight", *pre_args, expected_code=2)
                    assert reason in pre["reason"], pre
                    process.wait(timeout=60)
                    assert not (directory / "take/DONE.txt").exists()
                    assert reason in (directory / "take/INVALID.txt").read_text()
                    ready = status
                    break
                if case == "budget-game" and not expect_budget_pass and status.get("LayoutEpoch"):
                    assert status["FallbackFlags"] == 2, status
                    assert (status["RequestedRadius"], status["RequestedDensity"], status["RequestedMaxVoxel"]) == (RADIUS, 200, 4), status
                    assert (status["CommittedDensity"], status["CommittedMaxVoxel"]) != (200, 4), status
                    assert status["bContractSatisfied"] is False
                    ready = status
                    break
                if (case == "game-default" or (case == "budget-game" and expect_budget_pass)) and status.get("bContractSatisfied"):
                    assert status["Policy"] == "GameMode" and status["FallbackFlags"] == 0, status
                    assert status["RenderedNearColumns"] == required_near_columns(effective), status
                    assert status["MaskedNearColumns"] >= status["RenderedNearColumns"], status
                    assert status["GpuMemoryBytes"] > 0 and status["StagingMemoryBytes"] > 0, status
                    assert status["FirstCommitSeconds"] > 0 and 0 <= status["CacheHitRate"] <= 1, status
                    ready = status
                    break
                if (strict_success or case == "strict-drift") and status.get("bContractSatisfied") and ready is None:
                    pre = run_cli(directory, "preflight", *pre_args, "--ticket", directory / "preflight-ticket.json", expected_code=0)
                    ready = pre["status"]
                if case == "strict-drift" and not drifted and status.get("Event") == "CaptureFrame":
                    drifted = True
                    bridge.sendall(near_state(8, requested, required_near_columns(effective)))
                if process.poll() is not None:
                    break
                now = time.monotonic()
                try:
                    if now >= next_heartbeat and not drifted:
                        bridge.sendall(near_state(effective, requested, required_near_columns(effective)))
                        next_heartbeat = now + .5
                    bridge.receive(.1)
                except ConnectionError:
                    if process.wait(timeout=15) is not None:
                        continue
            assert ready is not None, (case, status, directory / "renderer.log")
            if ready.get("LayoutEpoch"):
                assert ready.get("ClipmapBackend") == backend, ready
            if strict:
                post = run_cli(directory, "postflight", "--telemetry", directory / "lod_telemetry.jsonl", "--capture-name", "clean",
                               "--expected-frames", frame_count, expected_code=0 if strict_success else 2)
                if strict_success:
                    assert process.returncode == 0 and (directory / "take/DONE.txt").exists()
                    assert len(list((directory / "take/clean").glob("*.png"))) == frame_count
                    assert post["layout_epoch"] == ready["LayoutEpoch"] and post["frames"] == frame_count
                elif case == "strict-drift":
                    assert drifted and not (directory / "take/DONE.txt").exists()
                    assert "ClientViewMismatch" in post["status"]["CaptureFailure"], post
            write_json(directory / "asserted-status.json", ready)
            print(json.dumps({"case": case, "result": "PASS", "ready": ready["bContractSatisfied"],
                              "flags": ready["FallbackNames"], "requested": [ready["RequestedRadius"], density, max_voxel],
                              "committed": [ready["CommittedRadius"], ready["CommittedDensity"], ready["CommittedMaxVoxel"]]}), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--case", action="append", choices=CASES)
    parser.add_argument("--fixture-save", type=Path, help="Use the supplied existing isolated Anvil fixture without modifying it")
    parser.add_argument("--budget-mib", type=int, default=8, help="Memory limit for the two budget cases")
    parser.add_argument("--expect-budget-pass", action="store_true", help="Assert that the budget cases commit at requested quality")
    parser.add_argument("--backend", type=int, choices=(0, 1), default=0,
                        help="Clipmap renderer to validate (0 Legacy P0 regression, 1 PackedArena)")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    save = args.fixture_save.resolve() if args.fixture_save else args.output.resolve() / "AnvilFixture"
    if args.fixture_save:
        if not (save / "fixture.ready").is_file():
            parser.error("--fixture-save must point to an existing Anvil fixture")
    else:
        prepare_save(save)
    for case in args.case or CASES:
        run_case(args.editor.resolve(), args.output.resolve(), case, save, args.budget_mib, args.expect_budget_pass, args.backend)


if __name__ == "__main__":
    main()
