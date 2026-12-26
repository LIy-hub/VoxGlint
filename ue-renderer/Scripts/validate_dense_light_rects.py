"""Compare native block lights and merged Rect Lights at a fixed Metal or DX12 camera."""

import argparse
import csv
import json
import re
import statistics
import struct
import time
from pathlib import Path

from validate_glass_lighting import DEFAULT_CONTRACTS, SCENE_READY, launch, read_performance
from validate_lighting_lod import Fixture, begin, settle
from bridge_v27_replay import frame
from bench_sky_lake import encode_section


FAR = ((8.0, 6.5, -3.0), (8.0, 4.0, 8.0), 55)
NEAR = ((7.0, 8.5, 7.0), (7.0, 12.0, 10.0), 55)
LIGHTS = re.compile(
    r"PointLightBreakdown active=(\d+).*? visible=(\d+) shadows=(\d+).*? mergedRects=(\d+) mergedSources=(\d+)"
)
FIELDS = ("active", "visible", "shadows", "merged_rects", "merged_sources")


def scene(*, missing=(), two_colors=False, partition=False):
    fixture = Fixture()
    for x in range(16):
        for z in range(16):
            fixture.floor(x, z, sky=0)
    for x in range(2, 12):
        for z in range(2, 12):
            if (x, z) in missing:
                continue
            fixture.faces((x, 11, z), (x + 1, 12, z + 1), (0,), tile=1, light=15)
            color = (255, 128, 64) if two_colors and x < 7 else (255, 223, 180)
            fixture.light(x, 11, z, color=color, flags=0x41)
    if partition:
        for z in range(2, 12):
            fixture.faces((6, 4, z), (7, 11, z + 1), (4, 5), light=0)
    return fixture


def send_material_emitters(trial, count):
    fixture = scene()
    body = bytearray(struct.pack(">I3iH", 1, 0, 0, 0, count))
    for x, y, z, r, g, b, level, flags in fixture.sources[(0, 0, 0)][:count]:
        body.extend(struct.pack(">H6BI", x | y << 4 | z << 8, r, g, b, level | 0xC0, flags, 1, 1))
        body.extend(struct.pack(">3h6b2H3Bf", 512, 0, 512, 0, -127, 0, 127, 0, 0, 1024, 1024,
                                r, g, b, 1.0))
        uv = round(0.375 * 65535) << 16 | 32768
        body.extend(struct.pack(">4IB3Bf", uv, uv, uv, uv, 3, 255, 255, 255, 1.0))
    trial.stream.sendall(encode_section(0, 0, 0, fixture.meshes[(0, 0, 0)]) + frame(25, body))


class LavaFixture(Fixture):
    """Sampled liquid top faces at wire precision, with an optional stepped front."""
    def __init__(self, step=0, hybrid=False):
        super().__init__()
        body = bytearray(struct.pack(">I3iH", 1, 0, 0, 0, 144))
        uv = round(0.375 * 65535) << 16 | 32768
        for x in range(2, 14):
            for z in range(2, 14):
                h = 909 if z >= step else 512
                self.faces((x, 4, z), (x+1, 4+h/1024, z+1), tile=1, light=15, flags=0x80 if hybrid else 0)
                body.extend(struct.pack(">H6BI", x | 4 << 4 | z << 8, 255, 128, 32, 0xef if hybrid else 0xcf, 0x42, 1, 1))
                body.extend(struct.pack(">3h6b2H3Bf", 512, h, 512, 0, 127, 0, 0, 0, 127,
                                        1024, 1024, 255, 128, 32, 1.0))
                body.extend(struct.pack(">4IB3Bf", uv, uv, uv, uv, 3, 255, 255, 255, 1.0))
        self.faces((2, 4, 14), (14, 10, 15), (2,), light=0)
        self.packet = encode_section(0, 0, 0, self.meshes[(0, 0, 0)]) + frame(25, body)

    def send(self, stream):
        stream.sendall(self.packet)


def light_state(trial):
    states = LIGHTS.findall((trial.output / "renderer.log").read_text(errors="replace"))
    if not states:
        raise AssertionError("PointLightBreakdown is missing")
    return dict(zip(FIELDS, map(int, states[-1])))


def timing(trial, batches):
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        result = read_performance(trial.output / "performance.csv", batches)
        if result:
            return result
        trial.stream.receive(0.10)
    raise TimeoutError(f"GPU timing missing from {trial.output}")


def profile_gpu(trial, *, cycle=None):
    root = trial.output / "profiles"
    root.mkdir(exist_ok=True)
    previous = set(root.glob("capture-*"))
    (root / "capture.request").touch()
    deadline = time.monotonic() + 75.0
    next_edit = time.monotonic() + 1.0
    edits = 0
    while time.monotonic() < deadline:
        for capture in set(root.glob("capture-*")) - previous:
            status = capture / "status.txt"
            if not status.exists():
                continue
            if status.read_text().strip() != "complete":
                raise RuntimeError(f"Incomplete GPU profile at {capture}")
            with (capture / "frames.csv").open(newline="") as source:
                rows = list(csv.DictReader(source))
            samples, tails = {}, {}
            for field in ("GPUTime", "GPU/Lights", "GPU/ShadowDepths", "GPU/LumenSceneLighting",
                          "GPU/LumenScreenProbeGather", "GPU/LumenReflections", "GPU/MegaLights"):
                numbers = []
                for row in rows:
                    try:
                        numbers.append(float(row[field]))
                    except (KeyError, TypeError, ValueError):
                        continue
                if numbers:
                    samples[field] = statistics.mean(numbers)
                    if field == "GPUTime":
                        q = statistics.quantiles(numbers, n=100, method="inclusive")
                        tails = {"p95": q[94], "p99": q[98], "frames": len(numbers)}
            return {"path": str(capture.relative_to(trial.output)), "mean_ms": samples,
                    "gpu_tail_ms": tails, "edits": edits}
        if cycle and time.monotonic() >= next_edit:
            cycle[edits % len(cycle)].send(trial.stream)
            edits += 1
            next_edit = time.monotonic() + 0.55
        trial.stream.receive(0.07)
    raise TimeoutError(f"GPU profiler did not complete in {root}")


def trial_run(args, enabled):
    label = "merged" if enabled else "baseline"
    args.renderer_arg = [
        f"-ini:Engine:[SystemSettings]:mcue.BlockLights.MergeRects={int(enabled)}",
        f'-BridgePerformanceDir="{args.output / label / "profiles"}"',
        "-csvGpuStats",
        f"-ini:Engine:[SystemSettings]:r.LumenScene.DirectLighting.OrientedRectCardCull={int(args.oriented_cull)}",
    ]
    if args.lava:
        args.renderer_arg[0] = "-ini:Engine:[SystemSettings]:mcue.BlockLights.MergeRects=2"
    if args.mac_editor:
        args.renderer_arg += ["-NoEnginePlugins", "-EnablePlugins=ProceduralMeshComponent,Niagara,EnhancedInput,MinecraftAnvil,MinecraftVoxelClipmap"]

    with launch(args, args.output / label, enabled=True, gi=args.mode != "raster") as trial:
        if args.lava:
            view = ((8, 6.6, -2), (8, 5, 9), 65)
            begin(trial, LavaFixture(hybrid=enabled), view, args)
            trial.capture("shore", view, 3.0)
            shore = light_state(trial)
            steady = profile_gpu(trial)
            cycle = [LavaFixture(7, enabled), LavaFixture(9, enabled)]
            change = profile_gpu(trial, cycle=cycle)
            cycle[0].send(trial.stream)
            trial.capture("step", view, 3.0)
            return dict(shore=shore, step=light_state(trial), steady=steady, changing=change)
        begin(trial, scene(), FAR, args)
        trial.capture("steady", FAR, 3.0)
        stable = light_state(trial)
        gpu_profile = profile_gpu(trial)
        gpu = timing(trial, args.batches)

        trial.capture("near", NEAR, 3.0)
        near = light_state(trial)
        # A partial removal followed by recoloring forces a local topology rebuild.
        edited = scene(missing={(5, 5), (5, 6), (6, 5), (6, 6)}, two_colors=True)
        edited.send(trial.stream)
        trial.capture("edited", FAR, 4.0)
        edit = light_state(trial)
        dynamic_gpu = profile_gpu(trial, cycle=(scene(), edited))
        edited.send(trial.stream)
        settle(trial, 2.0)

        if trial.capabilities & (1 << 6):
            trial.stream.sendall(trial.data["green"] + SCENE_READY)
            trial.capture("glass-guard", FAR, 4.0)
            glass = light_state(trial)
            trial.stream.sendall(trial.data["clear"])
            trial.capture("glass-removed", FAR, 4.0)
            restored = light_state(trial)
        else:
            glass = restored = None

        scene(partition=True).send(trial.stream)
        trial.capture("partition", FAR, 4.0)
        partition = light_state(trial)

        send_material_emitters(trial, 100)
        trial.capture("material", FAR, 4.0)
        material = light_state(trial)
        send_material_emitters(trial, 1)
        trial.capture("single", FAR, 4.0)
        single = light_state(trial)

        # Drop the source section and ensure its pooled lights retire.
        trial.stream.sendall(frame(3, struct.pack(">2i", 0, 0)))
        settle(trial, 4.0)
        unloaded = light_state(trial)

        return {"steady": stable, "near": near, "edited": edit, "glass": glass,
                "glass_removed": restored, "partition": partition, "material": material, "single": single, "unloaded": unloaded, "gpu": gpu, "gpu_profile": gpu_profile,
                "dynamic_gpu_profile": dynamic_gpu, "captures": trial.probes}


def verify_report(results, mode, size):
    baseline, merged = results["baseline"], results["merged"]
    for run in (baseline, merged):
        capture = run["captures"]["steady"]
        settings = capture["effective_settings"]
        assert tuple(capture["view_size"]) == tuple(capture["output_size"]) == tuple(size), capture
        assert settings["fixed_exposure"] and settings["local_exposure_strength"] == 0, settings
        assert settings["view_uses_lumen_method"] == (mode != "raster"), settings
    baseline_hdr = baseline["captures"]["steady"]
    merged_hdr = merged["captures"]["steady"]
    assert baseline_hdr["pre_exposure"] == merged_hdr["pre_exposure"], (baseline_hdr, merged_hdr)
    assert baseline["steady"]["visible"] == 100, baseline["steady"]
    assert merged["steady"]["merged_sources"] == 100, merged["steady"]
    assert merged["steady"]["visible"] == 4, merged["steady"]
    assert merged["near"]["merged_sources"] < merged["steady"]["merged_sources"], merged["near"]
    if merged["glass"] is not None:
        assert merged["glass"]["merged_rects"] == 0, merged["glass"]
        assert merged["glass_removed"]["merged_rects"] > 0, merged["glass_removed"]
    assert merged["partition"]["merged_sources"] < 100, merged["partition"]
    assert merged["material"]["merged_sources"] == 100, merged["material"]
    assert merged["single"]["visible"] == 1 and merged["single"]["merged_rects"] == 0, merged["single"]
    assert merged["unloaded"]["visible"] == 0, merged["unloaded"]
    edited = merged["edited"]
    assert edited["visible"] - edited["merged_rects"] + edited["merged_sources"] == 96, edited


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--mode", choices=("raster", "software", "hardware"), default="software")
    parser.add_argument("--lava", action="store_true")
    parser.add_argument("--mac-editor", action="store_true")
    parser.add_argument("--oriented-cull", action="store_true")
    parser.add_argument("--contracts", type=Path, default=DEFAULT_CONTRACTS)
    parser.add_argument("--batches", type=int, default=2)
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    args.path = "hardware" if args.mode == "hardware" else "software"
    args.quality, args.render_percent, args.lights, args.port = "High", 100, 128, 0
    args.disable_screen_traces = False
    args.size, args.startup_timeout = (854, 480), 900

    baseline = trial_run(args, False)
    merged = trial_run(args, True)
    results = {"baseline": baseline, "merged": merged}
    (args.output / "report.json").write_text(json.dumps(results, indent=2) + "\n")
    if args.lava:
        for scene_name in ("shore", "step"):
            assert merged[scene_name]["visible"] < baseline[scene_name]["visible"]
            state = merged[scene_name]
            assert state["visible"] - state["merged_rects"] + state["merged_sources"] == 144, state
        assert merged["step"]["merged_rects"] > merged["shore"]["merged_rects"]
    else:
        verify_report(results, args.mode, args.size)


if __name__ == "__main__":
    main()
