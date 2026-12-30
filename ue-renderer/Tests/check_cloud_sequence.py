#!/usr/bin/env python3
"""Measure adjacent UE captures. Requires NumPy/Pillow. --flow also uses OpenCV.

Pass the output directory of preview_regional_weather.py --frames 16.
A gap in the shot indices starts a new measurement, never a camera-cut delta.
For --hold-frames, report moving deltas separately from the residual after
stopping. The reference is the last eight frozen frames of this same view.
--trace709 adds individual RGB8 luma deltas to catch isolated discontinuities
that a pooled histogram can hide. The original metrics still use Pillow L.
"""
import argparse
import csv
import json
from pathlib import Path

import numpy as np
from PIL import Image


def sequences(folder):
    run = []
    with (folder / "views.csv").open(encoding="utf-8-sig", newline="") as source:
        for row in csv.reader(source):
            if not int(row[20]):
                continue
            if run and int(row[0]) != int(run[-1][0]) + 1:
                yield run
                run = []
            run.append(row)
    if run:
        yield run


def compensated(a, b):
    import cv2
    # Estimate motion from softened images so the solver cannot simply track
    # individual noise dots. Report residuals on the unsmoothed input.
    def solve(x, y):
        return cv2.calcOpticalFlowFarneback(x, y, None, .5, 3, 23, 3, 5, 1.2, 0)

    def warp(image):
        return cv2.remap(image, uv, None, cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)

    x, y = (cv2.GaussianBlur(im, (7, 7), 1.4) for im in (a, b))
    h, w = x.shape
    flow = solve(x, y)
    uv = np.stack(np.meshgrid(np.arange(w), np.arange(h)), -1).astype(np.float32) + flow
    # Reject off-screen and inconsistent forward/backward tracks.
    valid = ((uv[:, :, 0] >= 1) & (uv[:, :, 0] < w - 2) &
             (uv[:, :, 1] >= 1) & (uv[:, :, 1] < h - 2) &
             (np.linalg.norm(flow + warp(solve(y, x)), axis=-1) <= 1.))
    return abs(a.astype(np.float32) - warp(b.astype(np.float32)))[valid]


def measure(folder, rows, roi, flow=False, take="clean", trace709=False):
    trace = []
    previous_luma = None

    def read(index):
        with Image.open(folder / take / f"frame_{index:05d}.png") as image:
            w, h = image.size
            box = tuple(int(edge * scale) for edge, scale in zip(roi, (w, h, w, h)))
            if box[2] - box[0] < 8 or box[3] - box[1] < 8:
                raise ValueError("Measure at least 8 x 8 pixels")
            return image.crop(box)

    if len(rows) < 2:
        raise ValueError("Need consecutive PNGs. Timing runs (--profile-gpu) have one readback per pose.")
    # Keep the first frame at rest as the endpoint of the movement. Mixing a
    # long hold into the motion histogram would understate the moving error.
    stop = len(rows) - 1
    while stop and rows[stop - 1][1:8] == rows[-1][1:8]:
        stop -= 1
    hold = rows[stop:] if stop and len(rows) - stop >= 17 else []
    if hold:
        rows = rows[:stop+1]
    first = int(rows[0][0])
    previous = None
    peak_mean = -1.
    delta = np.zeros(256, dtype=np.int64)
    residual = delta.copy()
    for row in rows:
        i = int(row[0])
        crop = read(i)
        current = np.asarray(crop.convert("L"))
        if trace709:
            rgb = np.asarray(crop.convert("RGB"), dtype=np.float32)
            luma = rgb @ np.array((.2126, .7152, .0722), dtype=np.float32)
            sample = dict(index=i, height=float(row[3]), luma=round(float(luma.mean()), 4))
            if previous_luma is not None:
                error = np.abs(luma - previous_luma)
                sample.update(mean=round(float(error.mean()), 4),
                              p95=round(float(np.percentile(error, 95)), 4))
            trace.append(sample)
            previous_luma = luma
        if previous is None:
            total = np.zeros_like(current, dtype=np.float64)
        total += current
        if previous is not None:
            diff = abs(current.astype(np.int16) - previous)
            step = np.bincount(diff.ravel(), minlength=256)
            delta += step
            step_mean = float(diff.mean())
            if step_mean > peak_mean:
                peak_mean, peak_step, peak_index = step_mean, step, i
            if flow:
                err = compensated(previous, current)
                residual += np.bincount(np.rint(err).astype(np.int16), minlength=256)
        previous = current
    mean = total / len(rows)
    # Spatial high frequency in the time average includes genuine scene
    # details. Compare the same flat region and preserve the original PNGs.
    high = mean[1:-1, 1:-1] - .25 * (mean[1:-1, :-2] + mean[1:-1, 2:] + mean[:-2, 1:-1] + mean[2:, 1:-1])

    def metrics(hist):
        n = int(hist.sum())
        if not n:
            raise ValueError("No valid pixels")
        return dict(mean=round(float(np.dot(hist, np.arange(256))) / n, 4),
                    p95=int(np.searchsorted(hist.cumsum(), .95 * n)),
                    over8_pct=round(100. * float(hist[9:].sum()) / n, 4))

    result = dict(first=first, frames=len(rows), position=list(map(float, rows[0][2:5])),
                  frozen=all(row[1:8] == rows[0][1:8] for row in rows),
                  delta=metrics(delta), peak_step=dict(index=peak_index, **metrics(peak_step)),
                  spatial_highpass=round(float(np.std(high)), 4),
                  contrast=round(float(np.std(mean)), 4))
    if trace709:
        result["trace709"] = trace
    if flow:
        result.update(flow_delta=metrics(residual),
                      tracked_pct=round(100. * float(residual.sum()) / float(delta.sum()), 3))
    if hold:
        def gray(row):
            return np.asarray(read(int(row[0])).convert("L"), dtype=np.float32)
        baseline = sum(gray(row) for row in hold[-8:]) / 8
        # Measure against a disjoint reference window. These residuals include
        # spatial jitter, exposure and history convergence, not input latency.
        trace = []
        for i, row in enumerate(hold[:-8]):
            signed = gray(row) - baseline
            err = np.abs(signed)
            # Keep the uncorrected result. A coherent brightness change
            # (e.g. exposure settling) can otherwise be mistaken for a trail.
            shift = float(signed.mean())
            local = np.abs(signed - shift)
            trace.append(dict(offset=i, mean=round(float(err.mean()), 4),
                              p95=round(float(np.percentile(err, 95)), 3),
                              shift=round(shift, 4), local_mean=round(float(local.mean()), 4),
                              local_p95=round(float(np.percentile(local, 95)), 3)))
        result["stop"] = dict(first=int(hold[0][0]), pose=list(map(float, hold[0][2:8])),
                              reference_first=int(hold[-8][0]), reference_frames=8, residual=trace)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, nargs="+")
    parser.add_argument("--roi", type=float, nargs=4, default=(.12, .12, .76, .71), metavar=("L", "T", "R", "B"))
    parser.add_argument("--flow", action="store_true")
    parser.add_argument("--trace709", action="store_true", help="Include a per-step Rec.709 luma trace.")
    parser.add_argument("--take", choices=("clean", "clean1", "clean2", "clean3", "clean4"),
                        default="clean", help="For PrismFoundry flight-local use clean1 (clear) or clean2 (low clouds).")
    args = parser.parse_args()
    left, top, right, bottom = args.roi
    if not (0 <= left < right <= 1 and 0 <= top < bottom <= 1):
        parser.error("ROI must be a nonempty rectangle in [0,1]")
    for folder in args.folder:
        for rows in sequences(folder):
            print(json.dumps(dict(folder=str(folder), take=args.take, roi=args.roi,
                                  **measure(folder, rows, args.roi, args.flow, args.take, args.trace709))))


if __name__ == "__main__":
    main()
