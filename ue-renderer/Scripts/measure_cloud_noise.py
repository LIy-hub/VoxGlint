"""Compare raw fixed-camera PNG bursts from validate_fab_atmosphere.py --cloud-burst."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image

# Exclude nearby terrain and the horizon when measuring the individual decks.
REGIONS = {"sky": (.22, .04, .68, .32), "deck": (.07, .45, .93, .95),
           "over": (.07, .30, .93, .92), "horizon": (.07, .05, .93, .46)}


def measure(directory, view):
    residuals, changes, contrasts = [], [], []
    prev = None
    for frame in range(6):
        with Image.open(directory / f"{view}-{frame}.png") as image:
            width, height = image.size
            box = tuple(round(k * size) for k, size in zip(REGIONS[view], (width, height, width, height)))
            y = np.array(image.crop(box).convert("L"), dtype=np.float32)
        # A high-pass residual at one pixel, plus a 16 px box-average contrast check.
        # Motion of real cloud edges also contributes, so neither measurement is a pure noise estimate.
        high = y[1:-1, 1:-1] - .25 * (y[:-2, 1:-1] + y[2:, 1:-1] + y[1:-1, :-2] + y[1:-1, 2:])
        residuals.append(float(np.sqrt(np.mean(high ** 2))))
        if prev is not None:
            changes.append(float(np.sqrt(np.mean((high - prev) ** 2))))
        prev = high
        h, w = (size // 16 for size in y.shape)
        contrasts.append(float(y[:16*h, :16*w].reshape(h, 16, w, 16).mean(axis=(1, 3)).std()))
    return dict(size=[width, height], spatial_rms=float(np.median(residuals)),
                temporal_rms=float(np.median(changes)), contrast_16px=float(np.median(contrasts)))


def compare(reference, candidate):
    def settings(directory):
        text = (directory / 'minecraftue-quality.txt.effective').read_text(encoding='utf-8-sig')
        fields = dict(token.split("=", 1) for token in text.split() if "=" in token)
        return {name: fields[name] for name in ("QualityPreset", "r.ScreenPercentage", "FogDensity")}
    if settings(reference) != settings(candidate):
        raise ValueError("Compare captures at the same quality tier, render scale and fog density")
    report = {}
    for name in REGIONS:
        before, after = measure(reference, name), measure(candidate, name)
        if before["size"] != after["size"] or min(before["contrast_16px"], after["contrast_16px"]) < 1:
            raise ValueError(f"Unusable cloud sample: {name}, {before}, {after}")
        delta = {key: round((after[key] / before[key] - 1.) * 100, 2)
                 for key in ("spatial_rms", "temporal_rms", "contrast_16px")}
        report[name] = dict(before=before, after=after, percent_change=delta)
        print(name, delta)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    result = compare(args.reference, args.candidate)
    (args.candidate / "cloud-noise.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
