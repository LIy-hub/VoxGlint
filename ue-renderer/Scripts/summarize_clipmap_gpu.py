"""Summarize the matched clipmap-on and clipmap-off GPU CSV windows."""

import argparse
import csv
import statistics
from collections import defaultdict
from pathlib import Path

VIEWS = ("day", "sunset", "aerial")
PASSES = ("GPU/Prepass", "GPU/Basepass", "GPU/Translucency", "GPU/HZB",
          "GPU/SSAO", "GPU/RenderDeferredLighting", "GPU/ReflectionEnvironment",
          "GPU/LumenSceneLighting", "GPU/LumenScreenProbeGather", "GPU/Fog")


def percentile(values, fraction):
    ordered = sorted(values)
    rank = (len(ordered) - 1) * fraction
    lower = int(rank)
    return ordered[lower] + (ordered[min(lower + 1, len(ordered) - 1)] - ordered[lower]) * (rank - lower)


def extract(path):
    phases = defaultdict(list)
    with path.open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            phase = row.get("ClipmapQualityPhase") or ""
            if phase.isdigit():
                phases[int(phase)].append(row)
    for index, name in enumerate(VIEWS, 1):
        active, baseline = [], []
        for sample in range(4):
            rows = phases[(index - 1) * 4 + sample + 1]
            if len(rows) != 120:
                raise ValueError(f"{path} has {len(rows)} frames in {name} phase {sample + 1}, expected 120")
            visible = sample in (0, 3)
            if any(row["ClipmapQualityView"] != str(index)
                   or row["ClipmapQualityTerrain"] != str(int(visible)) for row in rows):
                raise ValueError(f"{path} has inconsistent view or visibility markers in {name}")
            # Discard the immediate edges of the sample window for the pipeline delay.
            (active if visible else baseline).extend(rows[6:-6])

        on = [float(row["GPUTime"]) for row in active]
        off = [float(row["GPUTime"]) for row in baseline]
        if min(on + off) <= 0:
            raise ValueError(f"{path} did not record positive GPU timestamps")
        row = {"view": name, "samples_per_state": len(on)}
        for state, values in (("on", on), ("off", off)):
            row.update({f"{state}_p50_ms": statistics.median(values),
                        f"{state}_p95_ms": percentile(values, 0.95),
                        f"{state}_peak_ms": max(values)})
        row["delta_p50_ms"] = row["on_p50_ms"] - row["off_p50_ms"]
        row["delta_p95_ms"] = row["on_p95_ms"] - row["off_p95_ms"]
        for key in PASSES:
            if key in active[0]:
                row[f"{key}_delta_p50_ms"] = (
                    statistics.median(float(item.get(key) or 0) for item in active)
                    - statistics.median(float(item.get(key) or 0) for item in baseline)
                )
        yield {key: round(value, 4) if isinstance(value, float) else value for key, value in row.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", nargs="+", type=Path)
    parser.add_argument("--print-only", action="store_true")
    arguments = parser.parse_args()
    for path in arguments.csv:
        rows = list(extract(path))
        print(path.parent)
        for row in rows:
            print("  {view:6s}  on {on_p95_ms:7.3f} / {on_peak_ms:7.3f} ms"
                  "  off {off_p95_ms:7.3f} / {off_peak_ms:7.3f} ms"
                  "  delta P50/P95 {delta_p50_ms:7.3f} / {delta_p95_ms:7.3f} ms".format(**row))
        if not arguments.print_only:
            with path.with_name("gpu-summary.csv").open("w", encoding="utf-8", newline="") as stream:
                writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
                writer.writeheader()
                writer.writerows(rows)


if __name__ == "__main__":
    main()
