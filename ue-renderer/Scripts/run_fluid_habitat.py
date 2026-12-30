"""Run the F4.6F visual/correctness suite using the isolated 1.20.1 Fabric + Create runner.

Do not use these audit timings as performance measurements. --self-test starts no game.
"""
import hashlib
import json
import math
from pathlib import Path
import re
import sys

SKY, SNOW, RAIN, COLD, FREE, COVER, VALID = (1 << n for n in (14, 15, 16, 17, 18, 19, 21))
MODES = {"off": 0, "optics": 1, "full": 2}
ERRORS = ("Rejected invalid Minecraft", "Fatal error:", "Failed to compile Material",
          "Habitat: fragment material unavailable", "Habitat: invalid material binding")
STAGES = (
    "Base", "Ice", "Under", "Ocean", "Deep", "Sand", "Rock", "Coral", "Mud", "Wade",
    "Canopy", "Leaves", "Roof", "Roots", "Desert", "Honey", "Back", "Stack", "Rain", "Snow", "Clear", "Empty",
)
COMPARE = {"Ice", "Sand", "Leaves"}
FIELDS = "mode rev x z layer group source valid preset depth ice optical silt rain shards leaves petals litter snow floats wet atlas mesh mist kicks".split()


def records(text):
    for line in text.splitlines():
        prefix, sep, tail = line.partition("HabitatState ")
        if not sep:
            continue
        fields = dict(re.findall(r"(\w+)=([-+.0-9]+)", tail))
        if not all(key in fields for key in FIELDS):
            continue
        row = {key: (float(fields[key]) if "." in fields[key] else int(fields[key])) for key in FIELDS}
        if any(not math.isfinite(n) for n in row.values()) or not (0 <= row["floats"] <= 96):
            raise ValueError(f"Bad audit sample {row}")
        if row["valid"] and (row["group"] != 1 or row["source"] & (VALID | FREE) != VALID | FREE):
            raise ValueError(f"Invalid water domain reached the habitat model: {row}")
        if row["mode"] == 0 and any(row[k] for k in ("wet", "mesh", "atlas", "mist", "floats", "valid")):
            raise ValueError(f"Resources survived disable: {row}")
        if row["mode"] == 1 and any(row[k] for k in ("floats", "kicks", "mesh", "mist", "silt")):
            raise ValueError(f"Dynamic effect survived optics-only transition: {row}")
        yield row


def matches(stage, mode, pair):
    a, b = pair
    if (a["mode"], a["x"], a["z"]) != (MODES[mode], -6 if stage == "Under" else -3, 6):
        return False
    if mode == "off":
        return True
    s = a["source"]
    if stage == "Honey":
        return a["group"] > 1 and not a["valid"] and s == 0
    if stage == "Under":
        return bool(s & COVER) and not a["valid"] and not (s & FREE)
    if stage == "Empty":
        return a["group"] == 0 and not a["valid"] and s == 0
    if not (a["valid"] and a["atlas"]):
        return False
    if stage == "Base":
        return a["depth"] > 5 and bool(s & COLD) and a["ice"] == 0
    if stage in ("Ice", "Desert", "Back"):
        return (a["ice"] >= .99 and bool(s & 8) and (stage != "Desert" or not s & COLD)
                and (mode == "optics" or (a["shards"] > 0 and a["mesh"])))
    if stage == "Ocean":
        return bool(s & COLD) and a["ice"] == 0 and a["shards"] == 0
    if stage == "Deep":
        return a["preset"] == 2 and s & 7 == 1 and a["depth"] > 5 and a["optical"] == 0
    if stage in ("Sand", "Rock", "Coral", "Mud"):
        bed, sign = {"Sand": (1, -1), "Rock": (3, 0), "Coral": (5, -1), "Mud": (2, 1)}[stage]
        return (a["preset"] == 2 and s & 7 == bed and .6 < a["depth"] < 1.1
                and (sign*a["optical"] > 0 if sign else a["optical"] == 0) and a["silt"] == 0)
    if stage == "Wade":
        return s & 7 == 2 and a["kicks"] > 0 and a["silt"] > 0
    if stage in ("Canopy", "Leaves"):
        kind, count = (2, "petals") if stage == "Canopy" else (1, "leaves")
        return (s >> 11) & 7 == kind and (mode == "optics" or (a[count] > 0 and a["mesh"]))
    if stage == "Roof":
        return not (s & SKY or (s >> 11) & 7 or a["petals"] or a["leaves"])
    if stage == "Roots":
        return (a["preset"] == 1 and (s >> 11) & 7 == 3 and a["optical"] > .25
                and a["litter"] > 0 and a["mesh"])
    if stage == "Stack":
        return (a["group"] == b["group"] == 1 and b["valid"] and a["source"] & 7 == 1
                and b["source"] & 7 == 2 and not (b["source"] & SKY) and b["ice"] == 0)
    if stage == "Rain":
        return bool(s & RAIN) and a["rain"] > .1 and a["snow"] == 0
    if stage == "Snow":
        return bool(s & SNOW) and a["rain"] > .1 and a["snow"] > 0 and a["ice"] == 0
    if stage == "Clear":
        return bool(s & SNOW) and a["rain"] < .005 and a["snow"] == 0
    raise ValueError(f"Unknown stage {stage}")


def pairs(rows):
    for a, b in zip(rows, rows[1:]):
        if (a["layer"], b["layer"]) == (0, 1) and all(a[k] == b[k] for k in ("rev", "x", "z", "mode")):
            yield a, b


def self_test():
    src = (Path(__file__).resolve().parents[1] / "Tests/FluidHabitatScenes.java").read_text(encoding="utf8")
    cpp = (Path(__file__).resolve().parents[1] /
           "Source/MinecraftUEViewer/Private/BridgeFluidHabitat.cpp").read_text(encoding="utf8")
    audit = re.search(r'HabitatState ([^"]+)', cpp)
    if not audit or re.findall(r"(\w+)=%", audit.group(1)) != FIELDS:
        raise ValueError("UE audit format and parser drifted apart")
    for stage in STAGES:
        if src.count('"habitat' + stage + '"') < 2:
            raise ValueError(f"Java commands or client assertion missing for {stage}")
    sample = dict.fromkeys(FIELDS, 0)
    sample.update(mode=2, rev=1234, group=1, source=VALID | FREE | SKY | 8, x=-3, z=6, ice=1,
                  depth=.875, atlas=1, valid=1, mesh=1, shards=3, floats=3, wet=220)
    line = "HabitatState " + " ".join(f"{k}={v}" for k, v in sample.items())
    sample_pair, = pairs(list(records(line + "\n" + line.replace("layer=0", "layer=1"))))
    if not matches("Ice", "full", sample_pair) or matches("Honey", "full", sample_pair):
        raise ValueError("Positive/negative domain fixture failed")
    for invalid in ("group=3", "mode=0", "floats=97"):
        key = invalid.split("=")[0]
        try:
            list(records(line.replace(f"{key}={sample[key]}", invalid)))
        except ValueError:
            continue
        raise ValueError(f"Accepted invalid {invalid}")
    for stage in STAGES:
        for suffix in ("off", "off-repeat", "optics", "full", "full-restored"):
            if not re.fullmatch("[A-Za-z0-9-]{1,64}", stage + "-" + suffix):
                raise ValueError("UE capture name is not accepted")
    for field, value in (("rev", 42), ("x", 1), ("mode", 0), ("layer", 0)):
        a, b = sample_pair
        if list(pairs([a, dict(b, **{field: value})])):
            raise ValueError(f"Mixed audit frame accepted for {field}")
    valid = VALID | FREE
    for stage, extra in {
        "Base": dict(source=valid | COLD, depth=5.9, ice=0),
        "Under": dict(x=-6, source=VALID | COVER, valid=0),
        "Ocean": dict(source=valid | COLD, ice=0, shards=0),
        "Deep": dict(source=valid | 1, preset=2, depth=5.9),
        "Sand": dict(source=valid | 1, preset=2, optical=-.1),
        "Rock": dict(source=valid | 3, preset=2, optical=0),
        "Coral": dict(source=valid | 5, preset=2, optical=-.1),
        "Mud": dict(source=valid | 2, preset=2, optical=.1),
        "Wade": dict(source=valid | 2, kicks=1, silt=.2),
        "Canopy": dict(source=valid | 2 << 11, petals=1),
        "Leaves": dict(source=valid | 1 << 11, leaves=1),
        "Roots": dict(source=valid | 3 << 11, preset=1, litter=1, optical=.30),
        "Roof": dict(source=valid), "Desert": {}, "Back": {}, "Ice": {},
        "Honey": dict(group=2, valid=0, source=0),
        "Stack": dict(source=valid | 1),
        "Rain": dict(source=valid | SKY | RAIN, rain=.8),
        "Snow": dict(source=valid | SKY | SNOW, rain=.8, snow=2, ice=0),
        "Clear": dict(source=valid | SKY | SNOW, rain=0, snow=0),
        "Empty": dict(group=0, valid=0, source=0),
    }.items():
        a = dict(sample, **extra)
        b = dict(a, layer=1, source=valid | 2, ice=0)
        if not matches(stage, "full", (a,b)) or matches(stage, "full", (dict(a, z=5),b)):
            raise ValueError(f"Wrong checks for {stage}")
    print(f"habitat parser, capture labels and {len(STAGES)} stages verified (no game)")


def image_differences(out, stage):
    # Untouched PNGs remain the visual evidence. The fixed lower-central region includes
    # some background; paired RGB differences are not a preference score or a water mask.
    import numpy as np
    from PIL import Image

    def crop(label):
        with Image.open(out / f"{stage}-{label}.png") as image:
            pixels = np.asarray(image.convert("RGB"), dtype=np.float32)
        h, w, _ = pixels.shape
        if min(h, w) < 100 or np.ptp(pixels) < 2:
            raise ValueError(f"Empty or unexpectedly small capture {stage}_{label}")
        return pixels[h*2//5:h*9//10, w//4:w*3//4]

    frames = {label: crop(label) for label in ("off", "off-repeat", "optics", "full")}
    values = {}
    for first, second in (("off", "off-repeat"), ("off", "optics"), ("optics", "full")):
        delta = np.abs(frames[first] - frames[second]).mean(axis=2)
        values[first + "_to_" + second] = dict(mean=float(delta.mean()), p95=float(np.percentile(delta, 95)),
                                                  pixels_gt_4=int((delta > 4).sum()), area=int(delta.size))
    return values


def run():
    from run_fluid_ripple_live import Trial, arguments, publish, request_capture, wait_image

    class HabitatTrial(Trial):
        def exercise(self):
            log = self.out / "ue.log"
            summary = {}
            for stage in STAGES:
                before = log.stat().st_size
                self.scene("habitat" + stage)
                for mode in (("off", "optics", "full") if stage in COMPARE else
                             ("full", "off", "full") if stage == "Clear" else ("full",)):
                    key = stage + "-" + mode
                    if key in summary:
                        key += "-restored"
                    publish(self.out / "habitat-mode.txt", mode)
                    self.settle(.25 if stage == "Wade" else 1.5)
                    if stage != "Wade":
                        before = log.stat().st_size
                    latest = []

                    def verified():
                        with log.open("rb") as file:
                            file.seek(before)
                            text = file.read().decode("utf8", errors="replace")
                        for error in ERRORS:
                            if error in text:
                                raise RuntimeError(error)
                        latest[:] = list(pairs(list(records(text))))
                        # One short-lived kick is enough; for static inputs require two successive samples.
                        if stage == "Wade":
                            return any(matches(stage, mode, item) for item in latest)
                        return len(latest) >= 2 and all(matches(stage, mode, item) for item in latest[-2:])

                    try:
                        self.wait(key, verified, 45 if stage in ("Rain", "Snow", "Clear") else 30)
                    finally:
                        (self.out / (key + ".samples.json")).write_text(json.dumps(latest, indent=2))
                    request_capture(self.out, key)
                    sha = wait_image(self.out / (key + ".png"))
                    summary[key] = dict(sha256=sha, evidence=next(item for item in reversed(latest)
                                                               if matches(stage, mode, item)))
                    if stage in COMPARE and mode == "off":
                        self.settle(.6)
                        request_capture(self.out, key + "-repeat")
                        summary[key]["repeat_sha256"] = wait_image(self.out / (key + "-repeat.png"))
                    if stage in COMPARE and mode == "full":
                        summary[key]["absolute_srgb8"] = image_differences(self.out, stage)
                    (self.out / "habitat.json").write_text(json.dumps(summary, indent=2))
                    print(key, summary[key]["evidence"][0], flush=True)
            all_logs = log.read_text(encoding="utf8", errors="replace")
            for error in ERRORS:
                if error in all_logs:
                    raise RuntimeError(error)
            (self.out / "habitat-complete.json").write_text(json.dumps(
                dict(captures=len(summary)+len(COMPARE), fixture_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                     scope="runtime evidence only, visual review and performance separate"), indent=2))

    args = arguments()
    if args.mc_only or args.natural:
        raise ValueError("Use the dedicated habitat replay without --mc-only or --natural")
    args.extra_probe = "FluidHabitatScenes"
    args.habitat_audit = True
    args.flow_map = True
    if not (Path(__file__).resolve().parents[1] / "Tests/FluidHabitatScenes.java").is_file():
        raise FileNotFoundError("Missing FluidHabitatScenes.java")
    HabitatTrial(args).run()


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test()
    else:
        run()
