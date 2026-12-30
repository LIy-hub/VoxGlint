"""Offline contract tests. No Java, UE, driver imports or real screenshots needed."""
from copy import deepcopy
import json
from pathlib import Path
import tempfile
import unittest

from PIL import Image

import run_fluid_impact_visual as visual


SIZE = (80, 45)


def sample(variant="B", scale=67, view="side"):
    b = variant.startswith("B")
    mask = visual.VARIANTS[variant][0]
    w, h = SIZE
    dims = round(w * scale / 100) | (round(h * scale / 100) << 16) | (w << 32) | (h << 48)
    rows = []
    for i in range(17):
        rows.append(dict(n=i, frame=700+i, sim=4+i*.1, wall=400+i*.101, dt=.101, gap=0, skipped=0,
                         dims=dims, mask=mask, active=int(b), transport=3 if b else 0,
                         particles=int(variant != "A"), aa=4, dynamic=0, scale=scale, fft=0, hdr=0,
                         flow=2 if b else 0, foam=int(b),
                         eye=[3.5, 153.27, 5.5] if view == "side" else [3.5, 158.62, .5],
                         forward=[0, -.17365, -.98481] if view == "side" else [0, -1, 0],
                         entries=int(i == 2), id=441 if i == 2 else 0,
                         at=[3.5, 151.875, .5] if i == 2 else [0, 0, 0],
                         speed=[0, -11, 0] if i == 2 else [0, 0, 0],
                         legacy=int(i == 2 and variant == "ALegacy"),
                         draw=[int(b and i == 3 and bool(mask & (1 << k))) for k in range(4)]))
    return rows


def mock_log(rows, view):
    def value(v):
        return ",".join(map(str, v)) if isinstance(v, list) else str(v)
    samples = [f"[000] LogTemp: Display: ImpactSequence sample view={view} " +
               " ".join(f"{k}={value(v)}" for k, v in row.items()) for row in rows]
    startup = ["LogInit: Command Line: -BridgeImpactSequence -BridgeImpactMask=15"]
    return "\n".join(startup + samples + [f"ImpactSequence done view={view} count={len(rows)}\n"])


class Replay(unittest.TestCase):
    def test_visual_flags_do_not_force_old_default(self):
        with tempfile.TemporaryDirectory(dir=".") as tmp:
            for name, (mask, _) in visual.VARIANTS.items():
                ue = ["-BridgeRippleProbe=qa", "-ExecCmds=r.ScreenPercentage 75"]
                visual.configure(ue, Path(tmp), name, 67)
                self.assertEqual("SurfaceParticles" in ue[1], name != "A")
                self.assertEqual("FoamTransport 3" in ue[1], name.startswith("B"))
                self.assertIn(f"-BridgeImpactMask={mask}", ue)
                self.assertIn("r.ScreenPercentage 67", ue[1])
                self.assertNotIn("75", ue[1])

    def test_masks_times_and_poses(self):
        for name in visual.VARIANTS:
            for view in visual.VIEWS:
                for scale in (50, 67, 100):
                    with self.subTest(name=name, view=view, scale=scale):
                        rows = visual.parse(mock_log(sample(name, scale, view), view), view)
                        hit, dims = visual.validate(rows, name, scale, view, SIZE)
                        self.assertEqual(hit["n"], 2)
                        self.assertEqual(dims[0], round(SIZE[0] * scale / 100))

    def test_false_evidence(self):
        rows = sample()
        for field, bad in dict(frame=800, n=1, gap=1, skipped=1, sim=2, wall=400, dt=0, at=[0, 0, 0],
                               eye=[0, 0, 0], forward=[0, 0, 0], entries=0, speed=[0, 0, 0], active=0,
                               particles=0, hdr=1, legacy=1, transport=0, scale=100, aa=2).items():
            with self.subTest(field=field), self.assertRaises(ValueError):
                altered = deepcopy(rows)
                altered[2][field] = bad
                visual.validate(altered, "B", 67, "side", SIZE)
        for variant, i, bad in [
                ("B", 5, dict(entries=1)), ("ALegacy", 2, dict(legacy=0)),
                ("B", 3, dict(draw=[0, 2, 1, 1])), ("BOff", 3, dict(draw=[2, 0, 0, 0])),
                ("BCrown", 3, dict(draw=[2, 1, 0, 0])), ("BDrops", 3, dict(draw=[1, 1, 1, 0]))]:
            with self.subTest(variant=variant), self.assertRaises(ValueError):
                altered = sample(variant)
                altered[i].update(bad)
                visual.validate(altered, variant, 67, "side", SIZE)
        for row in rows:
            row["scale"] = 50  # requested scale changed, observed dimensions did not
        with self.assertRaisesRegex(ValueError, "observed dimensions"):
            visual.validate(rows, "B", 50, "side", SIZE)
        for log in (mock_log(rows, "side").split("ImpactSequence done")[0],
                    mock_log(rows, "side") * 2, "ImpactSequence failed view=side"):
            with self.assertRaises(ValueError):
                visual.parse(log, "side")

    def test_local_viewer_and_png_gate(self):
        with tempfile.TemporaryDirectory(dir=".") as tmp:
            root = Path(tmp)
            visual.dump(root / "plan.json", {"takes": ["B@67"], "views": ["side"]})
            directory = root / "B@67"
            directory.mkdir()
            rows = sample()
            (directory / "ue.log").write_text(mock_log(rows, "side"), encoding="utf-8")
            for i in range(len(rows)):
                Image.new("RGB", SIZE, (2, 3, 5)).save(directory / f"side-{i:04d}.png")
            with self.assertRaisesRegex(ValueError, "frozen"):
                visual.build(root, SIZE)
            changed = directory / "side-0002.png"
            Image.new("RGB", SIZE, (8, 9, 11)).save(changed)
            visual.build(root, SIZE)
            frames = json.loads((root / "index.json").read_text(encoding="utf-8"))["clips"][0]["frames"]
            self.assertEqual(frames[2]["time"], 0)
            self.assertEqual(frames[2]["water"], 6)
            self.assertEqual(frames[2]["file"], changed.relative_to(root).as_posix())
            self.assertEqual(len(frames[2]["sha256"]), 64)
            html = (root / "index.html").read_text(encoding="utf-8")
            self.assertNotIn("__IMPACT_INDEX__", html)
            self.assertNotIn("fetch(", html)
            self.assertIn("B@67/side-0002.png", html)
            Image.new("RGB", (10, 7)).save(changed)
            with self.assertRaisesRegex(ValueError, "invalid PNG"):
                visual.build(root, SIZE)
            changed.unlink()
            with self.assertRaises(FileNotFoundError):
                visual.build(root, SIZE)

    def test_reject_unknown_and_duplicate_choices(self):
        for takes, views in [(["B@67", "B@67"], ["side"]), (["../../B@67"], ["side"]),
                             (["B@1"], ["top"]), (["A@50"], ["X"])]:
            with self.assertRaises(ValueError):
                visual.selection(takes, views)


if __name__ == "__main__":
    unittest.main()
