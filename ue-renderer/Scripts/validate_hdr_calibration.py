"""Check a VoxGlint HDR calibration EXR in scRGB, without applying a display LUT.

Example (PowerShell, Development build, active HDR game viewport):
  # Launch with -BridgeHdrCaptureExr -BridgeWaterP2CaptureDir=D:\\qa\\hdr
  # Open the calibration chart. While HdrCalibrationActive=1, request a frame:
  Set-Content D:\\qa\\hdr\\capture-request.txt calibration -NoNewline -Encoding ascii
  python validate_hdr_calibration.py D:\\qa\\hdr\\calibration.exr --peak 400 --paper 203 --ui 160

Use an empty capture directory and the *effective* values reported by UE. The
sidecar precedes calibration.png. This checks the rendered frame before OS/display
processing, not the panel's measured luminance. Requires ffprobe and ffmpeg.
"""

import argparse
import json
import math
from pathlib import Path
import statistics
import struct
import subprocess
import sys


def read_exr(path):
    # Keep the original planar float format. Converting RGBA to integer RGB,
    # even as an intermediate, would discard the highlights being tested.
    info = subprocess.check_output([
        "ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
        "stream=codec_name,width,height,pix_fmt", "-of", "json", str(path),
    ])
    stream = json.loads(info)["streams"][0]
    fmt = stream["pix_fmt"]
    if stream["codec_name"] != "exr" or fmt not in ("gbrpf32le", "gbrapf32le", "gbrpf16le", "gbrapf16le") or sys.byteorder != "little":
        raise ValueError(f"Expected a planar float EXR on a little-endian host, got {stream}")
    width, height = stream["width"], stream["height"]
    raw = subprocess.check_output([
        "ffmpeg", "-v", "error", "-threads", "1", "-i", str(path), "-frames:v", "1",
        "-pix_fmt", "+" + fmt, "-f", "rawvideo", "-threads", "1", "pipe:1",
    ])
    size = 2 if "16" in fmt else 4
    if len(raw) != width * height * (4 if "a" in fmt else 3) * size:
        raise ValueError("Truncated EXR decode")
    if size == 2:
        return width, height, lambda i: struct.unpack_from("<e", raw, i * 2)[0]
    return width, height, memoryview(raw).cast("f").__getitem__


def references(peak, paper, ui):
    # Patch centers are independent of aspect ratio. Restrict sampling to the
    # chart (13%..63%): the settings UI can draw instructions below it.
    yield "black", .35, .38, 0.
    for step, target in enumerate((.01, .03, .1, .3, 1., 3.)):
        yield f"dark_{step}", .065 + .045 * (step + .45), .38, target
    yield "paper_white", .50, .25, paper
    yield "ui_white", .50, .50, ui
    yield "peak", .715, .20, peak
    yield "plus", .80, .32, min(10000., 1.1 * peak)
    for step in range(3):
        yield f"peak_{80 + step * 10}", .71 + .09 * step, .58, peak * (.8 + .1 * step)


def validate(image, peak, paper, ui, probe_hud=False):
    width, height, data = image
    if width < 240 or height < 135:
        raise ValueError("Frame too small for reliable chart sampling")
    results = {}
    failed = []
    radius = max(1, round(.004 * min(width, height)))
    patches = list(references(peak, paper, ui))
    if probe_hud:
        # The replay sends independent 8-bit premultiplied HUD patches over
        # the chart's black background. Test their composite, not just the chart.
        # Minecraft's CPU shared texture is bottom-up.
        y = 1 - 22 / 360
        patches.extend([("hud_white", 52 / 640, y, ui),
                        ("hud_half", 92 / 640, y, ui * 128 / 255)])
    for name, x, y, expected in patches:
        cx, cy = int(x * width), int(y * height)
        channels = []
        for plane in (2, 0, 1):  # FFmpeg stores planar GBR.
            samples = [data((plane * height + iy) * width + ix) * 80.
                       for iy in range(cy - radius, cy + radius + 1)
                       for ix in range(cx - radius, cx + radius + 1)]
            if not all(map(math.isfinite, samples)):
                raise ValueError(f"Non-finite values in {name}")
            channels.append(statistics.median(samples))
        # Allow PQ code quantization near black, and up to 1.5% elsewhere.
        tolerance = max(.001, expected * .015)
        if max(abs(value - expected) for value in channels) > tolerance:
            failed.append(name)
        results[name] = {"expected_nits": round(expected, 5), "rgb_nits": [round(v, 5) for v in channels]}
    return {"size": [width, height], "failed": failed, "patches": results}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exr", type=Path)
    parser.add_argument("--probe-hud", action="store_true", help="Check the replay's two premultiplied HUD patches")
    for option in ("peak", "paper", "ui"):
        parser.add_argument("--" + option, type=int, required=True, metavar="NITS")
    args = parser.parse_args()
    if not (0 < min(args.paper, args.ui) <= max(args.paper, args.ui) <= args.peak <= 10000):
        parser.error("Paper white and UI must be positive and at most the active peak (up to 10000 nits)")
    result = validate(read_exr(args.exr), args.peak, args.paper, args.ui, args.probe_hud)
    print(json.dumps(result, indent=2))
    return 1 if result["failed"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
