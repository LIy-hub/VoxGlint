"""Replay Minecraft weather through the optional Unreal weather adapter."""

import argparse
from collections import Counter
import math
from pathlib import Path
import time

from bench_sky_lake import encode_lightning
from bridge_v27_replay import BridgeReplay
from validate_weather_data import (
    Capability,
    Condition,
    KNOWS_WEATHER,
    Precipitation,
    RAINING,
    THUNDERING,
    WORLD_WEATHER,
    WeatherProbe,
    camera,
    environment,
    expect,
    expect_strike,
    replay_columns,
    ue_position,
    world,
)


class UdwTrace:
    def __init__(self, directory, mode):
        self.log = directory / "renderer.log"
        self.graphics = directory / "minecraftue-graphics.txt"
        self.mode = mode
        self.active = mode in {"active", "declined"}

    def read(self):
        return self.log.read_text(encoding="utf-8", errors="replace")

    @staticmethod
    def rows(log, prefix):
        return [
            dict(field.split("=", 1) for field in line.split(prefix, 1)[1].split())
            for line in log.splitlines(keepends=True) if prefix in line and line.endswith("\n")
        ]

    def expect_frame(self, scene, tick, *, rain=None, snow=None, covered=0, scale=1, condition=None, min_thunder=0):
        if not self.active:
            return
        latest = None
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            for row in reversed(self.rows(self.read(), "UDW frame ")):
                if int(row["scene"]) != scene or float(row["time"]) != tick:
                    continue
                latest = row
                rain_matches = rain is None or rain[0] <= float(row["rain"]) <= rain[1]
                snow_matches = snow is None or snow[0] <= float(row["snow"]) <= snow[1]
                condition_matches = condition is None or int(row["condition"]) == int(condition)
                if (rain_matches and snow_matches and int(row["covered"]) == covered and
                        condition_matches and float(row["thunder"]) >= min_thunder and
                        math.isclose(float(row["scale"]), scale, abs_tol=0.001) and
                        row["ownsPrecipitation"] == str(int(self.mode == "active"))):
                    return
                break
            time.sleep(0.05)
        raise AssertionError(f"Missing expected UDW frame at scene={scene}, time={tick}. Latest frame: {latest}")

    def blueprints_stopped(self):
        log = self.read()
        stops = log.count("VOXGLINT_UDW_FIXTURE_STOPPED")
        return stops > 0 and stops == log.count("VOXGLINT_UDW_FIXTURE_INITIALIZED")

    def save_graphics(self, *, enabled, density):
        pending = self.graphics.with_suffix(".tmp")
        pending.write_text(f"weatherBackend={int(enabled)}\nprecipDensity={density}\n", encoding="ascii")
        pending.replace(self.graphics)

    def expect_complete(self, strikes):
        log = self.read()
        counts = Counter(line.rsplit(" ", 1)[-1] for line in log.splitlines() if "LogBlueprintUserMessages:" in line)
        actual_strikes = self.rows(log, "UDW lightning ")
        effective = [line for line in log.splitlines() if "WeatherBackend effective=" in line]
        if self.active:
            adapter_name = "BP_UdwFixture_C" if self.mode == "active" else "BP_UdwDecliningFixture_C"
            assert any("WeatherBackend effective=1:" in line and adapter_name in line for line in effective), effective
            assert counts["VOXGLINT_UDW_FIXTURE_INITIALIZED"] == 4, counts
            assert counts["VOXGLINT_UDW_FIXTURE_STOPPED"] == counts["VOXGLINT_UDW_FIXTURE_INITIALIZED"], counts
            assert counts["VOXGLINT_UDW_FIXTURE_LIGHTNING"] == len(strikes), counts
            assert len(actual_strikes) == len(strikes), actual_strikes
            for row, (sequence, scene, entity, seed, position) in zip(actual_strikes, strikes):
                assert tuple(int(row[key]) for key in ("sequence", "scene", "entity", "seed")) == (
                    sequence, scene, entity, seed), row
                location = tuple(float(part) for part in row["location"].strip("()").split(","))
                assert location == ue_position(position), row
                assert row["presented"] == str(int(self.mode == "active")), row
        else:
            assert not any("WeatherBackend effective=1:" in line for line in effective), effective
            assert not any(key.startswith("VOXGLINT_UDW_FIXTURE_") for key in counts), counts
            assert not any(row["presented"] == "1" for row in actual_strikes), actual_strikes
            assert not any(row["ownsPrecipitation"] == "1" for row in self.rows(log, "UDW frame ")), self.log
            if self.mode == "missing":
                assert any("WeatherBackend effective=0:" in line and "BP_Missing" in line for line in effective), effective
            else:
                assert not effective, effective


def replay_weather(stream, probe, trace):
    scene = 50
    rain_eye = (-5.5, 67, 2.5)
    snow_eye = (0.5, 67, 2.5)
    dry_eye = (0.5, 67, 9.5)
    covered_eye = (-3.5, 69.5, 4.5)
    rain_flags = WORLD_WEATHER | RAINING
    storm_flags = rain_flags | THUNDERING
    stream.sendall(world(scene) + replay_columns(scene))

    zero = (0, 0.001)
    wet = (0.6, 0.801)
    for label, tick, eye, strength, local_rain, local_snow, expected, covered, flags, expected_rain, expected_snow in (
        ("clear", 100, rain_eye, 0, 0, 0, Precipitation.NONE, 0, WORLD_WEATHER, zero, zero),
        ("warm_rain", 101, rain_eye, 0.8, 0.8, 0, Precipitation.RAIN, 0, rain_flags, wet, zero),
        ("cold_snow", 102, snow_eye, 0.8, 0, 0.8, Precipitation.SNOW, 0, rain_flags, None, wet),
        ("dry_biome", 103, dry_eye, 0.8, 0, 0, Precipitation.NONE, 0, rain_flags, (0, 0.11), (0, 0.11)),
        ("under_roof", 104, covered_eye, 0.8, 0.8, 0, Precipitation.NONE, 1, rain_flags, wet, None),
        ("clear_after_rain", 105, rain_eye, 0.15, 0.15, 0, Precipitation.NONE, 0, WORLD_WEATHER, (0.15, 0.3), None),
    ):
        stream.sendall(camera(scene, eye) + environment(
            scene, tick, rain=strength, local_rain=local_rain, local_snow=local_snow, flags=flags))
        report = probe.wait(label, stream, scene=scene, tick=tick, eye=eye, points={"eye": eye})
        expect(report["samples"]["eye"], actual_type=expected, covered=covered)
        trace.expect_frame(scene, tick, rain=expected_rain, snow=expected_snow, covered=covered,
                           condition=report["world"]["condition"])

    def storm(tick, flash=0):
        return environment(scene, tick, rain=0.8, local_rain=0.8, thunder=0.98, flash=flash, flags=storm_flags)

    stream.sendall(storm(106, flash=0.75))
    report = probe.wait("storm_flash_without_strike", stream, scene=scene, tick=106, points={})
    expect(report["world"], condition=Condition.THUNDERSTORM, sky_flash=0.75)
    expect(report["lightning"], exists=0)
    trace.expect_frame(scene, 106, rain=wet, condition=Condition.THUNDERSTORM, min_thunder=0.5)

    position = (-15.125, 68.875, 11.5)
    first_seed = 0xFEDCBA98
    first = encode_lightning(scene, 10437, *position, first_seed, 0.125)
    stream.sendall(first + first + storm(107))
    expect_strike(probe.wait("first_strike_and_duplicate", stream, scene=scene, tick=107, points={}),
                  1, scene, first_seed, position, reflash=False)

    time.sleep(0.25)
    stream.sendall(first + storm(108))
    expect_strike(probe.wait("duplicate_after_bolt_lifetime", stream, scene=scene, tick=108, points={}),
                  1, scene, first_seed, position, reflash=False)

    second_seed = 0x18273645
    reflash = encode_lightning(scene, 10437, *position, second_seed, 0.125)
    stream.sendall(reflash + first + reflash + storm(109))
    expect_strike(probe.wait("second_flash_same_entity", stream, scene=scene, tick=109, points={}),
                  2, scene, second_seed, position, reflash=True)

    next_scene = scene + 1
    stream.sendall(world(next_scene) + replay_columns(next_scene) + camera(next_scene, rain_eye) + first +
                   environment(next_scene, 110, rain=0.8, local_rain=0.8, flags=rain_flags))
    changed = probe.wait("world_reset_and_stale_lightning", stream, scene=next_scene, tick=110, points={})
    expect(changed["lightning"], exists=0)
    trace.expect_frame(next_scene, 110, rain=wet)

    next_strike = encode_lightning(next_scene, 10437, *position, first_seed, 0.125)
    stream.sendall(next_strike + environment(next_scene, 111, rain=0.8, local_rain=0.8, flags=rain_flags))
    expect_strike(probe.wait("entity_and_seed_reused_in_new_world", stream, scene=next_scene, tick=111, points={}),
                  3, next_scene, first_seed, position, reflash=False)

    stream.sendall(environment(next_scene, 112, rain=0.8, local_rain=0.8, flags=KNOWS_WEATHER, dimension=1))
    disabled_world = probe.wait("weather_disabled_dimension", stream, scene=next_scene, tick=112,
                                points={"eye": rain_eye}, check=lambda _: not trace.active or trace.blueprints_stopped())
    expect(disabled_world["world"], capability=Capability.DISABLED, condition=Condition.CLEAR)
    expect(disabled_world["samples"]["eye"], actual_type=Precipitation.NONE)

    if trace.active:
        trace.save_graphics(enabled=True, density=0)
        stream.sendall(environment(next_scene, 113, rain=0.8, local_rain=0.8, flags=rain_flags))
        probe.wait("zero_precipitation_density", stream, scene=next_scene, tick=113, points={})
        trace.expect_frame(next_scene, 113, rain=wet, scale=0, condition=Condition.RAIN)

        trace.save_graphics(enabled=False, density=100)
        stream.sendall(environment(next_scene, 114, rain=0.8, local_rain=0.8, flags=rain_flags))
        disabled = probe.wait("graphics_toggle_disables_adapter", stream, scene=next_scene, tick=114,
                              points={"eye": rain_eye}, check=lambda _: trace.blueprints_stopped())
        expect(disabled["samples"]["eye"], actual_type=Precipitation.RAIN)

        trace.save_graphics(enabled=True, density=100)
        stream.sendall(environment(next_scene, 115, rain=0.8, local_rain=0.8, flags=rain_flags))
        probe.wait("graphics_toggle_reenables_adapter", stream, scene=next_scene, tick=115, points={})
        trace.expect_frame(next_scene, 115, rain=wet, condition=Condition.RAIN)

    return [(1, scene, 10437, first_seed, position), (2, scene, 10437, second_seed, position),
            (3, next_scene, 10437, first_seed, position)]


def check_fab_replay(log_path, tier, builtin=False, missing=False, quick=False):
    """Validate actual D3D12 lake replay. Never accept a fallback frame as Fab rendering."""
    log = log_path.read_text(encoding="utf-8", errors="replace")
    errors = [line[:350] for line in log.splitlines() if any(message in line for message in (
        "Failed to compile Material", "Fatal error", "Ensure condition failed", "LogNiagara: Error:",
        "LogMaterial: Error:", "LogShaderCompilers: Error:", "LogWindows: Error:"))]
    if errors:
        raise AssertionError(errors[:8])
    if builtin or missing:
        assert "WeatherBackend effective=1" not in log and "CloudBackend effective=1" not in log
        if missing:
            assert "WeatherBackend effective=0" in log and "CloudBackend effective=0" in log
        print("FAB_FALLBACK_PASS" if missing else "BUILTIN_PASS")
        return

    assert "WeatherBackend effective=1" in log and "Fab V10 UDW bound" in log
    if tier == "Performance":
        assert "CloudBackend effective=1" not in log
    else:
        layers = 1 if tier == "Balanced" else 2
        assert any("CloudBackend effective=1" in line and f"layers={layers}" in line
                   for line in log.splitlines()), "UDS cloud variant not ready"
    if tier in ("Ultra", "Cinematic"):
        assert "UDS god rays:" in log and "UDS Niagara light rays unavailable" not in log, "Missing UDS light rays"
    chunks = {}
    start = 0
    for line in log.splitlines(keepends=True):
        key = "Bridge screenshot requested: "
        if key in line:
            end = log.index(line, start)
            chunks[line.split(key)[-1].strip().rstrip(".")] = log[start:end]
            start = end + len(line)

    def last(label, prefix="Fab UDW frame "):
        records = UdwTrace.rows(chunks[label], prefix)
        assert records, f"{prefix}missing for {label}"
        return {k: float(v) for k, v in records[-1].items()}

    rain = last("storm")
    assert rain["rainActive"] and rain["grid"] and not rain["covered"], rain
    storm = UdwTrace.rows(chunks["storm"], "Fab UDW frame ")
    for event in ("splashes", "drips", "waterSkips", "debrisActive"):
        assert any(int(row[event]) > 0 for row in storm), f"No storm {event}"
    rain_paths = {"High": 3072, "Ultra": 3584, "Cinematic": 4096}
    if tier in rain_paths:
        assert 24.0 <= rain["rainTilt"] <= 35.0 and rain["rainPaths"] == rain_paths[tier], rain
    assert any("Fab UDW sheet " in line and "active=1" in line for line in log.splitlines()), "No active sheet lightning"
    assert "presented=1" in log, "Missing ground lightning"
    cave = last("cave")
    indoor = last("cave", "Atmosphere ")
    assert cave["covered"] and not cave["splashes"] and not cave["drips"], cave
    assert not any(indoor[k] for k in ("exposed", "mist", "drops", "blizzard", "frost")), indoor
    if not quick:
        for view in ("under-eave", "under-glass"):
            if view in chunks:
                roof = last(view)
                assert roof["grid"] and roof["covered"] and roof["roofSkips"] > 0, roof
                assert not any(roof[k] for k in ("splashes", "drips")), roof
        assert last("dust")["dustActive"] and not last("dust")["rainActive"]
        assert last("snow")["snowActive"] and last("snow", "Atmosphere ")["blizzard"] > .05
        above = last("snow-above")
        assert not any(above[k] for k in ("rainActive", "snowActive", "dustActive", "debrisActive")), above
        assert last("after-rain")["rainbow"] and last("after-rain")["rainbowStrength"] > .05
        assert "UDW adapter stopped" in chunks["nether"] and "Fab UDW frame " not in chunks["end"]
        assert "WeatherBackend effective=1" in chunks["return"] and last("return")["grid"]
    print(f"FAB_RUNTIME_PASS {tier} {len(chunks)} views")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--mode", choices=("active", "missing", "disabled", "declined"), required=True)
    options = parser.parse_args()
    trace = UdwTrace(options.output, options.mode)
    probe = WeatherProbe(options.output, read_gpu=False)
    with BridgeReplay(options.port, timeout=20) as stream:
        strikes = replay_weather(stream, probe, trace)
    disconnected = probe.wait(
        "disconnect", None, points={},
        check=lambda report: not report["world"]["has_world"] and (not trace.active or trace.blueprints_stopped()))
    expect(disconnected["grid"], valid=0, texture=0)
    expect(disconnected["lightning"], exists=0)
    trace.expect_complete(strikes)
    print(f"UDW_RUNTIME_PASS {options.mode} {len(probe.results)} Minecraft states", flush=True)


if __name__ == "__main__":
    main()
