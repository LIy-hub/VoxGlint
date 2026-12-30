"""Exercise SDR -> native HDR -> SDR with the normal window, HUD, and scene bridge."""
import argparse
import json
import re
import struct
import time
import uuid
from pathlib import Path

from bridge_v27_replay import BridgeReplay, frame, frames
from validate_water_p2 import SCENE, env, pool_fixture, pose, request_capture, views, wait_image


def write_settings(folder, backend, **settings):
    temp = folder / "settings.pending"
    settings.setdefault("frameGenBackend", {"XeSS": 1, "FSR": 2, "DLSS": 3}[backend])
    settings.setdefault("frameGenMultiplier", 0)
    temp.write_text("exposureMode=0\nlocalExposure=0\n" +
                    "".join(f"{key}={value}\n" for key, value in settings.items()), encoding="ascii")
    for _ in range(40):
        try:
            temp.replace(folder / "minecraftue-graphics.txt")
            return
        except PermissionError:
            time.sleep(.025)
    raise TimeoutError("Cannot replace settings")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("port", type=int)
    parser.add_argument("--expected", choices=["HDR10", "scRGB", "Disabled", "NoHDR", "Unsupported"], required=True)
    parser.add_argument("--shipping", action="store_true")
    parser.add_argument("--fg", action="store_true")
    parser.add_argument("--backend", choices=["XeSS", "FSR", "DLSS"], default="FSR")
    parser.add_argument("--exit-in-sdr", action="store_true")
    args = parser.parse_args()
    folder = args.folder
    events = folder / "events.jsonl"
    status_file = folder / "quality.txt.effective"
    camera = views("dry")[0]

    def configure(**settings):
        write_settings(folder, args.backend, **settings)

    with BridgeReplay(args.port, timeout=90) as stream:
        stream.publish_camera(pose(*camera[1:], 0, 0))
        stream.sendall(pool_fixture("dry", "ocean"))
        stream.wait_until(lambda: stream.ready_scene == SCENE and not stream.terrain_leases, timeout=90)
        stream.sendall(env("NoonClear", False))

        def wait_for(**expected):
            last = {}
            deadline = time.monotonic() + 18
            while time.monotonic() < deadline:
                stream.receive(.05)
                try:
                    data = status_file.read_text(encoding="utf-8-sig")
                except (FileNotFoundError, PermissionError):
                    continue
                last = {k: v for k, v in re.findall(r"(\w+)=([^\s]+)", data)
                        if k.startswith(("Hdr", "FrameGen", "RenderOutput", "RendererPid"))}
                if all(last.get(k) == str(v) for k, v in expected.items()):
                    print(last, flush=True)
                    with events.open("a", encoding="utf-8") as handle:
                        handle.write(json.dumps(last) + "\n")
                    return last
            raise RuntimeError(f"Expected {expected}, received {last}")

        def screenshot(label):
            if not args.shipping:
                time.sleep(.55)
                request_capture(folder, label)
                wait_image(folder / f"{label}.png")

        # Transparent premultiplied Minecraft UI with solid and half-transparent white patches.
        w, h = 640, 360
        identifier = uuid.uuid4()
        with stream._mapping(identifier, 3 * 4096 * 4096 * 4) as ui:
            for y in range(12, 32):
                start = (y * w + 32) * 4
                ui[start:start + 320] = bytes([255] * 4) * 40 + bytes([128] * 4) * 40
            stream.socket.sendall(frame(10, identifier.bytes + struct.pack(">HHBBII", w, h, 0, 0, 0, 0)))
            stream.wait_until(lambda: stream.released_ui_slots & 1)
            wait_for(HdrOutput=0, HdrFormat="SDR", HdrReason="Off", FrameGenBackend=args.backend, FrameGenMultiplier=0)
            screenshot("start")
            configure(hdrOutput=1)
            if args.expected in ("scRGB", "HDR10"):
                actual = wait_for(HdrOutput=1, HdrFormat=args.expected, HdrReason="Active")
                assert 200 <= int(actual["HdrPeakNits"]) <= 10000
                screenshot("auto")
                # Calibration does not sample the image. Force the gameplay decoder
                # separately via v30 boss fog, then clear it before showing the chart.
                (kind, daylight), = frames(env("NoonClear", False))
                if kind != 24 or len(daylight) != 52:
                    raise ValueError("Unexpected daylight fixture layout")
                stream.sendall(frame(24, daylight + struct.pack(">4fBBH", 0, 0, 0, 1, 0, 0, 0)))
                time.sleep(1.0)
                screenshot("boss-fog")
                stream.sendall(env("NoonClear", False))
                configure(hdrOutput=2, hdrCalibrationRequest=1, hdrPeakNits=400,
                          hdrPaperWhiteNits=160, hdrUiNits=120)
                wait_for(HdrOutput=2, HdrFormat=args.expected, HdrReason="Active", HdrCalibrationActive=1,
                         HdrPaperWhiteNits=160, HdrPeakNits=400, HdrUiNits=120)
                screenshot("calibration")
                configure(hdrOutput=2, hdrCalibrationRequest=2, hdrPeakNits=600,
                          hdrPaperWhiteNits=180, hdrUiNits=150)
                wait_for(HdrOutput=2, HdrReason="Active", HdrCalibrationActive=0,
                         HdrPaperWhiteNits=180, HdrPeakNits=600, HdrUiNits=150)
                screenshot("manual")
                if args.fg:
                    configure(hdrOutput=2, frameGenMultiplier=2)
                    wait_for(HdrReason="Active", FrameGenMultiplier=2)
                    time.sleep(1.5)
            else:
                wait_for(HdrOutput=1, HdrFormat="SDR", HdrReason=args.expected)
                configure(hdrOutput=2, hdrCalibrationRequest=1)
                wait_for(HdrOutput=2, HdrFormat="SDR", HdrReason=args.expected, HdrCalibrationActive=0)
            configure(hdrOutput=0, frameGenMultiplier=2 if args.fg else 0)
            wait_for(HdrOutput=0, HdrFormat="SDR", HdrReason="Off", HdrCalibrationActive=0,
                     FrameGenMultiplier=2 if args.fg else 0)
            if args.fg:
                configure(hdrOutput=0)
                wait_for(HdrFormat="SDR", FrameGenMultiplier=0)
            screenshot("restored")
            if args.expected in ("scRGB", "HDR10") and not args.exit_in_sdr:
                configure(hdrOutput=2)
                wait_for(HdrOutput=2, HdrFormat=args.expected, HdrReason="Active")
                time.sleep(.5)
    # The renderer ignores Close from a dual-window client. Use a fresh, single-window
    # handoff so the normal exit path saves the instance-independent UE settings.
    time.sleep(.5)
    with BridgeReplay(args.port, timeout=20, single_window=True) as closer:
        closer.socket.sendall(frame(13))
        time.sleep(.35)


if __name__ == "__main__":
    main()
