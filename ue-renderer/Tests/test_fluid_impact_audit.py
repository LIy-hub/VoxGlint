"""Synthetic log-contract tests only. Never launch Minecraft or the renderer."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Scripts"))
from run_fluid_impacts import Impacts, check_case, metrics, parse_row


LINE = ("LogTemp: Display: ImpactAudit stage=side t=1.0000 muted=0 wet=0 entries=0 speed=0.000 "
        "wakes=0 wrong=0 accepted=0 player=0 body=0 wake=0 item=0 sheets=0 crown=0.0000 "
        "drops=0 pixels=0 bubbles=0 deepest=0.0000 hits=0 merged=0 returns=0 active=0 "
        "components=0 vertices=0 queries=0 shot=0")
GOOD = dict(group=1, layer=0, peak=.008, active=True)


def rows(**initial):
    _, row = parse_row(LINE)
    out = [dict(row, t=.1 * i) for i in range(8)]
    out[0].update(initial)
    return out


class AuditTest(unittest.TestCase):
    def test_drop(self):
        r = rows(entries=1, body=1, accepted=1, speed=8.9)
        r[1].update(crown=.43, sheets=7, bubbles=4, drops=3, vertices=64, shot=1)
        r[6].update(hits=2, merged=1, returns=1)
        check_case("side", r, GOOD)
        self.assertEqual(metrics(r)["returns"], 1)
        with self.assertRaises(ValueError):
            check_case("under", r, GOOD)
        r[2].update(wet=1, deepest=.27)
        check_case("under", r, GOOD)
        r[0].update(returns=1)
        with self.assertRaises(ValueError):
            check_case("top", r, GOOD)
        r[0].update(returns=0, wrong=1)
        with self.assertRaises(ValueError):
            check_case("side", r, GOOD)

    def test_controls(self):
        r = rows(entries=1, speed=7.1, shot=1)
        for frame in r:
            frame["muted"] = 1
        check_case("disabled", r, GOOD)
        with self.assertRaises(ValueError):
            check_case("disabled", r, dict(GOOD, peak=0))
        with self.assertRaises(ValueError):
            check_case("disabled", r, dict(GOOD, active=False))
        r[1]["queries"] = 1
        with self.assertRaises(ValueError):
            check_case("disabled", r, GOOD)
        check_case("ceiling", rows(), dict(GOOD, peak=0))
        for sample in (None, GOOD, dict(GOOD, layer=-1, peak=0), dict(GOOD, peak=float("nan"))):
            with self.assertRaises(ValueError):
                check_case("ceiling", rows(), sample)

    def test_stream(self):
        with tempfile.TemporaryDirectory() as directory:
            trial = Impacts.__new__(Impacts)
            trial.rows, trial.cursor, trial.label = [], 0, "side"
            trial.log = Path(directory) / "ue.log"
            trial.log.write_bytes((LINE.replace("stage=side", "stage=base") + "\n" + LINE[:60]).encode())
            self.assertFalse(trial.poll())
            with trial.log.open("ab") as handle:
                handle.write((LINE[60:] + "\r\n").encode())
            self.assertTrue(trial.poll())
            trial.poll()
            self.assertEqual(len(trial.rows), 1)

    def test_nonfinite(self):
        with self.assertRaises(ValueError):
            parse_row(LINE.replace("t=1.0000", "t=NaN"))


if __name__ == "__main__":
    unittest.main()
