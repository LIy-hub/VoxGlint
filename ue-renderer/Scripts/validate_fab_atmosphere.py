"""Off-screen D3D12 comparison, using protocol 30 and the same synthetic lake for all cases."""
import argparse
import csv
import json
import statistics
from collections import defaultdict
from pathlib import Path
import struct
import subprocess
import time

from bench_sky_lake import (TILE_GLASS, box_quads, build_atlases, build_scene, encode_chunk_precip, encode_lights,
                            encode_lightning, encode_section, encode_water_grid, terrain_height, water_column)
from bridge_v27_replay import BridgeReplay, frame
from validate_v30_gameplay import capture, pose, room
from validate_weather_data import RAINING, THUNDERING, WORLD_WEATHER, environment


def cloud_cost(output):
    """Record UE cloud GPU scopes that are present for the selected VRT mode."""
    keys = ("GPU/VolumetricCloud", "GPU/VolCloudReconstruction", "GPU/VolCloudComposeOverScene",
            "GPU/VolumetricCloudShadow", "GPU/CaptureConvolveSkyEnvMap")
    path = output / "gpu-events-001.csv"
    rows = []
    if path.is_file():
        with path.open(encoding="utf-8-sig", newline="") as f:
            rows = [row for row in csv.DictReader(f) if (row.get("GPUTime") or "").replace(".", "", 1).isdigit()
                    and float(row["GPUTime"]) > 0]
    recorded = [key for key in keys if any(float(row.get(key) or 0) > 0 for row in rows)]
    result = {"frames": len(rows), "recorded": recorded, "missing": [key for key in keys if key not in recorded]}
    if len(rows) > 1 and keys[0] in recorded:
        ms = [sum(float(row.get(key) or 0) for key in recorded) for row in rows]
        result.update(mean_ms=statistics.mean(ms), p50_ms=statistics.median(ms),
                      p95_ms=statistics.quantiles(ms, n=100, method="inclusive")[94], max_ms=max(ms))
        print(f"Cloud GPU {len(ms)} frames mean={result['mean_ms']:.3f} P95={result['p95_ms']:.3f} ms")
    else:
        print("Cloud GPU diagnostics unavailable")
    (output / "cloud-gpu.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


def check_cloud_quality(quality, tier):
    desired = {"High": (1, 256, 16, 3.0, 4), "Ultra": (1, 256, 16, 3.0, 6),
               "Cinematic": (3, 512, 32, 1.5, 6)}
    if tier not in desired:
        return
    fields = dict(token.split("=", 1) for token in quality.read_text(encoding="utf-8-sig").split() if "=" in token)
    keys = ("r.VolumetricRenderTarget.Mode", "r.VolumetricCloud.ViewRaySampleMaxCount",
            "r.VolumetricCloud.Shadow.ViewRaySampleMaxCount", "r.VolumetricCloud.DistanceToSampleMaxCount",
            "r.VolumetricCloud.SampleMinCount", "r.VolumetricCloud.StepSizeOnZeroConservativeDensity",
            "r.VolumetricRenderTarget.UpsamplingMode", "r.VolumetricCloud.EnableDistantSkyLightSampling")
    for key, expected in zip(keys, (*desired[tier], 1, 4, 1)):
        assert float(fields[key]) == expected, f"{tier} {key}={fields[key]}, expected {expected}"
    if tier == "Ultra":
        assert int(fields["r.VolumetricFog.GridPixelSize"]) == 8, "Ultra fog grid must be 8 px"


def add_glass_roof(sections, heights):
    # This canopy is behind the original lake camera. It contributes translucent
    # geometry and the same motion-blocking column top sent for an opaque roof.
    roof_y = 73
    for x in range(42, 56):
        for z in range(-12, 3):
            chunk = (x >> 4, z >> 4)
            bx, by, bz = x & 15, roof_y & 15, z & 15
            buckets = sections.setdefault((chunk[0], roof_y >> 4, chunk[1]), [bytearray() for _ in range(6)])
            buckets[5].extend(box_quads(bx, by, bz, bx + 1, by + 1, bz + 1, TILE_GLASS, TILE_GLASS, faces="UD"))
            index = bz * 16 + bx
            heights[chunk][index] = (heights[chunk][index] & ~2047) | (roof_y + 1 + 64)


def run(args):
    project = args.project.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    quality = output / 'minecraftue-quality.txt'
    quality.write_text(('Balanced' if args.local_fab else args.tier) + '\n', encoding='ascii')
    graphics = output / 'minecraftue-graphics.txt'
    enabled = int(not args.builtin and not args.local_fab)
    graphics.write_text(f'cloudBackend={enabled}\nweatherBackend={enabled}\nframeGenMultiplier=0\nmotionBlur=0\nfogDensity={args.fog_density}\n', encoding='ascii')
    log = output / 'renderer.log'
    cmd = [str(args.editor), str(project / 'MinecraftUEViewer.uproject'), '-game', '-RenderOffscreen', '-unattended', '-Multiprocess',
           '-windowed', f'-ResX={args.width}', f'-ResY={args.width * 9 // 16}', '-ForceRes', '-NoSplash', '-NoLiveCoding',
           '-NoSound', '-NoScreenMessages', '-NoPauseWhenUnfocused', '-NoCrashDialog', '-d3d12', '-sm6',
           '-BridgeTraceUDW', '-BridgeQualityTrace', '-BridgeHideDebugPanel', '-ForceLogFlush',
           '-LogCmds=LogVoxGlintCloud Verbose', '-ExecCmds=mcue.Aurora.Enabled 1,t.MaxFPS 0',
           f'-BridgePort={args.port}', f'-BridgeQualityFile={quality}', f'-BridgeWaterP2CaptureDir={output}',
           f'-UserDir={output / "profile"}', f'-AbsLog={log}', f'-BridgeQualityTraceCsv={output / "frames.csv"}',
           '-BridgeWaterP3Trace', '-csvGpuStats', '-csvCompression=0', '-BridgeGpuEventFrames=180']
    if args.local_fab:
        if args.builtin:
            raise ValueError('--local-fab cannot be combined with --builtin')
        cmd.extend(['-BridgeLocalFab', '-BridgeLockLaunchQuality', f'-BridgeQuality={args.tier}'])
    if args.missing and (project / 'Content' / 'UltraDynamicSky').exists():
        raise ValueError('--missing requires a --project directory without Fab content')
    with (output / 'stdout.txt').open('wb') as stdout:
        process = subprocess.Popen(cmd, cwd=project, stdout=stdout, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            deadline = time.monotonic() + 300
            while not log.exists() or 'bridge protocol 30 initialized' not in log.read_text(errors='replace'):
                if process.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError(f'UE startup failed, see {log}')
                time.sleep(0.4)
            with BridgeReplay(args.port, timeout=420) as bridge:
                replay(bridge, output, args)
                if not args.builtin and not args.missing:
                    check_cloud_quality(quality.with_suffix(".txt.effective"), args.tier)
                if args.gpu_diagnostics:
                    cloud_cost(output)
                if args.cloud_burst:
                    trace = log.read_text(errors="replace")
                    if not ("CloudBackend effective=1" in trace and "WeatherBackend effective=1" in trace):
                        raise AssertionError("Both local backends are required for the cloud comparison")
                    if any(e in trace for e in ("Failed to compile Material", "Ensure condition failed", ": Error:")):
                        raise AssertionError("Renderer reported errors during the cloud burst")
                    print("CLOUD_BURST_PASS", flush=True)
                    return
                from validate_udw_runtime import check_fab_replay
                check_fab_replay(log, args.tier, args.builtin, args.missing, args.quick)
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=30)


def replay(bridge, output, args):
    sections, heights, lights = build_scene()
    if not args.cloud_burst:
        add_glass_roof(sections, heights)
    cave = defaultdict(lambda: [bytearray() for _ in range(6)])
    room(cave, -4, 5, 21, 26, -4, 5)
    for key, buckets in cave.items():
        for dst, src in zip(sections.setdefault(key, [bytearray() for _ in range(6)]), buckets):
            dst.extend(src)
    send = bridge.sendall
    send(frame(11, struct.pack('>Iii', 1, -64, 384)))
    send(frame(16, struct.pack('>BHBBB', 16, 0, 0, 2, 4)))
    send(build_atlases())
    for key, buckets in sections.items():
        send(encode_section(*key, buckets, 30) + encode_lights(1, *key, lights.get(key, ())))
    for (cx, cz), cells in heights.items():
        water = []
        for i, cell in enumerate(cells):
            floor = terrain_height(cx * 16 + i % 16, cz * 16 + i // 16)
            water.append(water_column(63.88, min(31, 63 - floor), sky=(cell & 2047) == 128)
                         if floor < 63 else water_column())
        send(encode_water_grid(1, cx, cz, water))

    def biome(profile):
        mask = (0x5000, 0x4800, 0xe000, 0xd800)[profile]
        for (x, z), cells in heights.items():
            send(encode_chunk_precip(1, x, z, [(cell & 2047) | mask for cell in cells]))

    def weather(sun, rain=0., thunder=0., snow=0., dimension=0):
        flags = WORLD_WEATHER | 16 | (RAINING if rain or snow else 0) | (THUNDERING if thunder else 0)
        data = bytearray(environment(1, 120., rain=max(rain, snow), local_rain=rain, local_snow=snow,
                                     thunder=thunder, flags=flags, dimension=dimension))
        struct.pack_into('>f', data, 13, sun)
        send(data)

    def shot(name, delay):
        img = capture(bridge, output, name, settle=delay)
        print(name, img.shape, round(float(img.mean()), 2), flush=True)
        if img.shape[:2] != (args.width * 9 // 16, args.width):
            raise RuntimeError(f"Unexpected render size for {name}: {img.shape}")
        if name == 'cave' and img.max() > 2:
            raise AssertionError('Visible light in the sealed deep-cave fixture')
        if name != 'cave' and img.std() < 1.0:
            raise RuntimeError(f'Empty render for {name}')
        if name == 'noon' and not (args.missing or args.builtin) and args.tier in ('High', 'Ultra', 'Cinematic'):
            # A valid but empty cloud material can still pass every backend check.
            h, w = img.shape[:2]
            sky = img[h // 16:h // 4, w // 4:2 * w // 3].mean(axis=2)
            if sky.std(axis=1).mean() < 5:
                raise AssertionError('No visible cloud structure in the clear-sky reference area')

    eye = (34., 68.9, -6.)
    direction = (-1., .24, .11)
    biome(0)
    send(frame(15, struct.pack('>I', 1)))
    send(pose(eye, direction))
    weather(.52)
    bridge.wait_until(lambda: bridge.ready_scene == 1 and not bridge.terrain_leases, timeout=420)
    if not (args.builtin or args.missing):
        # The first camera publishes the scene before UDS and Niagara finish compiling.
        # Start the fixed-camera warm-up only when the requested backends are live.
        tokens = ["WeatherBackend effective=1"]
        if args.tier != 'Performance':
            tokens.append("CloudBackend effective=1")

        def backends_ready():
            log = (output / "renderer.log").read_text(encoding="utf-8", errors="replace")
            if any(error in log for error in ("Failed to compile Material", "Ensure condition failed", "Fatal error")):
                raise RuntimeError(f"Fab shader initialization failed, see {output / 'renderer.log'}")
            return all(token in log for token in tokens)

        bridge.wait_until(backends_ready, timeout=420)
    if args.cloud_burst:
        # Repeated captures are sampled at the rate the screenshot writer can sustain.
        def burst(view, wait):
            for n in range(6):
                shot(f"{view}-{n}", wait if not n else .025)
        burst('sky', 11)
        weather(1.32)
        shot('sun', 4)
        weather(.75, 1, 1)
        shot('storm', 11)
        weather(.52)
        send(pose((34., 1340., -6.), (-1., -.2, .11)))
        burst('deck', 8)
        send(pose((34., 1680., -6.), (-1., -.5, .11)))
        burst('over', 4)
        send(pose((34., 1340., -6.), (-1., .3, .1)))
        burst('horizon', 4)
        return
    shot('noon', args.warmup)
    if args.sweep:
        if args.local_fab or args.missing or args.builtin or args.tier != 'High':
            raise ValueError('--sweep requires High, installed Fab content and an unlocked tier')
        quality = output / 'minecraftue-quality.txt'
        effective = output / 'minecraftue-quality.txt.effective'
        for name, lens, foliage, rays in (('Balanced', 0, 1, 0), ('Ultra', 1, 1, 1), ('Cinematic', 2, 1, 1),
                                         ('Performance', 0, 0, 0), ('High', 1, 1, 0)):
            quality.write_text(name + '\n', encoding='ascii')
            shot(name, 5)
            values = effective.read_text().split()
            for key, value in (('QualityPreset', name), ('WeatherLensFx', lens), ('FoliageWind', foliage),
                               ('DynamicSnow', foliage), ('CloudLightRays', rays)):
                assert f'{key}={value}' in values, f'{name} did not apply {key}={value}'
        print('FIVE_TIER_TRANSITION_PASS', flush=True)
    weather(1.23)
    shot('evening', 3)
    weather(1.47)
    shot('sunset', 3.5)
    if not args.quick:
        send(pose(eye, (-.62, .65, .46)))
        shot('sunset-up', 2)
        send(pose(eye, direction))
    weather(3.65)
    # Allow the time-sliced sky capture and indirect-light history to settle after
    # the discontinuous jump from sunset to full moon, also on the native tier.
    shot('moon', 25 if args.tier == 'Cinematic' else 11)
    send(pose(eye, (-.49, .87, .04)))
    shot('moon-up', 2)
    send(pose(eye, direction))
    weather(.75, 1, 1)
    if not (args.builtin or args.missing) and args.tier in ('High', 'Ultra', 'Cinematic'):
        def storm_settled():
            # High GPU costs can make the smoothed world weather advance fewer
            # ticks per wall-clock second. Capture the mature storm state.
            log = (output / 'renderer.log').read_text(encoding='utf-8', errors='replace')
            frame_log = log.rpartition('LogVoxGlintWeather: Display: UDW frame ')[2].split('\n', 1)[0]
            fields = dict(token.split('=', 1) for token in frame_log.split() if '=' in token)
            return min(float(fields.get('thunder') or 0), float(fields.get('overcast') or 0)) >= .97

        bridge.wait_until(storm_settled, timeout=100)
        shot('storm', 2)
    else:
        shot('storm', 11)
    for phase, entity, delay in (('bolt', 201, .105), ('bolt-2', 202, .155)):
        # The PNG readback takes longer than one flash. Replay an independent
        # strike at the same location to sample the second part of the envelope.
        send(encode_lightning(1, entity, -35., 64., -1., 4389771, 1.7))
        shot(phase, delay)
    shot('bolt-3', .65)
    if not (args.builtin or args.missing or args.quick):
        send(pose((21.55, 68.85, 11.8), (-1., -.55, .09)))
        shot('under-eave', 4)
        send(pose((50.5, 71.15, -4.5), (-.55, -.60, .18)))
        shot('under-glass', 4)
    send(pose((0., 23., 0.), (-1., 0., .2)))
    shot('cave', 4)
    if args.quick:
        return
    send(pose((28., 73., -6.), (1., .26, -.1)))
    weather(1.33)
    shot('after-rain', 6)
    send(pose(eye, direction))
    biome(1)
    weather(.5, 1, .85)
    shot('dust', 6)
    biome(2)
    weather(.7, 0., .55, 1.)
    shot('snow', 8)
    send(pose((34., 2100., -6.), (-1., -.45, .11)))
    shot('snow-above', 3)
    weather(.5)
    biome(3)
    send(pose((34., 1340., -6.), (-1., -.2, .11)))
    shot('cloud-deck', 6)
    send(pose((34., 1360., -6.), (-1., -.18, .11)))
    shot('cloud-gap', 4)
    send(pose((34., 1680., -6.), (-1., -.5, .11)))
    shot('above-clouds', 3)
    send(pose((34., 2100., -6.), (-.8, -.65, .1)))
    shot('orbit-entry', 3)
    send(pose((34., 2600., -6.), (-.8, -.65, .1)))
    shot('orbit-handoff', 3)
    send(pose((34., 8000., -6.), (-.32, -1., .10)))
    shot('orbit', 3)
    send(pose(eye, direction))
    weather(.5, dimension=1)
    shot('nether', 2)
    weather(.5, dimension=2)
    shot('end', 2)
    weather(.52)
    shot('return', 4)
    with (output / 'minecraftue-graphics.txt').open('a', encoding='ascii') as graphics:
        graphics.write('cloudCoverage=68\n')
    shot('partly-cloudy', 6)
    assert 'mcue.Clouds.Coverage=0.68' in (output / 'minecraftue-quality.txt.effective').read_text(encoding='utf-8-sig')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--project', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--editor', type=Path, default=Path(r'D:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe'))
    parser.add_argument('--tier', default='High', choices=['Performance', 'Balanced', 'High', 'Ultra', 'Cinematic', 'RasterHigh'])
    parser.add_argument('--port', type=int, default=39736)
    parser.add_argument('--fog-density', type=int, default=100, help='Fog density setting in percent (0 to 200)')
    parser.add_argument('--width', type=int, default=2560)
    parser.add_argument('--warmup', type=float, default=18)
    parser.add_argument('--local-fab', action='store_true', help='Test session overrides against disabled saved backends')
    parser.add_argument('--builtin', action='store_true')
    parser.add_argument('--missing', action='store_true')
    parser.add_argument('--cloud-burst', action='store_true', help='Capture six samples at each of four cloud viewpoints')
    parser.add_argument('--sweep', action='store_true', help='Switch all five presets and check effective settings')
    parser.add_argument('--gpu-diagnostics', '--check-budget', action='store_true',
                        help='Record cloud GPU timings without a performance threshold')
    parser.add_argument('--quick', action='store_true')
    options = parser.parse_args()
    if not 0 <= options.fog_density <= 200:
        parser.error('Fog density must be between 0 and 200')
    if options.cloud_burst and (options.tier == 'Performance' or options.builtin or options.missing or
                                options.sweep or options.quick):
        parser.error('--cloud-burst requires a separate run with volumetric Fab clouds')
    run(options)
