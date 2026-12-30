"""Synthetic positive/negative contract checks. Never start a client or viewer."""
from copy import deepcopy
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "Scripts"))
from run_fluid_impact_pressure import check, COUNTS, FRAME
from run_fluid_impacts import parse_row


def trace():
    blank = dict.fromkeys(FRAME + COUNTS, 0)
    return [dict(blank, t=i / 10, top=1, lower=0) for i in range(41)]


def layers():
    rows = trace()
    for row in rows:
        row["lower"] = 1
    rows[1]["body"] = 1
    rows[2].update(drops=5, vertices=100, active=1)
    rows[3].update(drops=4, hits=2, vertices=80, active=1)
    rows[4].update(lowreturns=1, returns=1)
    readback = dict(frames=96, active=True, fft=False, layers=2,
                    samples=dict(low=dict(group=1, layer=1, peak=.003), high=dict(group=1, layer=0, peak=0)))
    return rows, readback


def storm():
    rows = trace()
    for r in rows:
        r.update(rain=.98, rains=8, rainmade=2, falls=5, vertices=120, rainmesh=2, fallmesh=4)
    rows[8].update(fallmade=1, body=20, bodies=32, bodylost=12, limited=12, rainlost=4)
    rows[10].update(player=1, players=1, direct=1)
    rows[13].update(shot=1, wet=1, playermesh=9)
    return rows


class TestPressure(unittest.TestCase):
    def test_real_format(self):
        text = (ROOT / "Source/MinecraftUEViewer/Private/BridgeFluidImpacts.cpp").read_text(encoding="utf8")
        details = text.split("Detail = FString::Printf(", 1)[1].split("TopGroup, LowerGroup", 1)[0]
        main = text.split('TEXT("ImpactAudit stage=', 1)[1].split("*Label, F.Time", 1)[0]
        names = re.findall(r"(\w+)=%", main + details)
        self.assertEqual(len(names), len(set(names)))
        row = storm()[10]
        _, parsed = parse_row("ImpactAudit stage=storm " + " ".join(f"{k}={row.get(k,0)}" for k in names))
        self.assertEqual(row, {k: parsed[k] for k in row})

    def test_pressure_admission(self):
        check("storm", storm())
        for key in ("direct", "players", "player", "bodies", "body", "rain", "falls",
                    "rains", "fallmade", "rainmade", "limited", "wet", "shot", "playermesh", "fallmesh", "rainmesh"):
            rows = storm()
            for row in rows:
                row[key] = 0
            with self.subTest(key=key), self.assertRaises(ValueError):
                check("storm", rows)
        for field in ("playerlost", "crossed", "direct"):
            rows = storm()
            rows[14][field] = 1
            with self.assertRaises(ValueError):
                check("storm", rows)
        rows = storm()
        rows[30], rows[8] = dict(rows[8], t=3.), dict(rows[30], t=.8)
        with self.assertRaises(ValueError):
            check("storm", rows)

    def test_layers_and_wave_gate(self):
        rows, readback = layers()
        check("low", rows, readback)
        for field, value in (("peak", .002), ("peak", float("nan")), ("layer", 1), ("group", 4)):
            bad = deepcopy(readback)
            bad["samples"]["high"][field] = value
            with self.assertRaises(ValueError):
                check("low", rows, bad)
        rows[4].update(lowreturns=0, topreturns=1)
        with self.assertRaises(ValueError):
            check("low", rows, readback)
        readback["samples"]["high"]["peak"] = .002
        readback["samples"]["low"]["peak"] = 0
        check("high", rows, readback)
        rows[4]["crossed"] = 1
        with self.assertRaises(ValueError):
            check("high", rows, readback)

    def test_switch_in_flight(self):
        rows, _ = layers()
        rows[4].update(lower=0, lowreturns=0, returns=0)
        rows[5]["lower"] = 3
        check("switch", rows)
        for i, key, value in [(5, "lower", 1), (3, "drops", 0), (5, "vertices", 2), (15, "active", 1),
                              (40, "lower", 3), (0, "top", 0)]:
            bad = deepcopy(rows)
            bad[i][key] = value
            with self.subTest(i=i, key=key), self.assertRaises(ValueError):
                check("switch", bad)
        rows[15].update(returns=1, lowreturns=1)
        with self.assertRaises(ValueError):
            check("switch", rows)

    def test_turn_and_small_object(self):
        rows = trace()
        rows[6].update(hulls=1, hull=1, hx=4, vertices=100, hullmesh=2)
        check("east", rows)
        with self.assertRaises(ValueError):
            check("turn", rows)
        rows[6].update(hz=4, hx=.5)
        check("turn", rows)
        rows = trace()
        rows[6].update(items=1, item=1, pixels=5, itemmesh=2)
        check("item", rows)
        rows[6].update(bodies=1)
        with self.assertRaises(ValueError):
            check("item", rows)

    def test_stop(self):
        for stage in ("stop", "clear"):
            for key in ("hulls", "components", "vertices", "falls", "rains", "active"):
                rows = trace()
                check(stage, rows)
                rows[-2][key] = 1
                with self.assertRaises(ValueError):
                    check(stage, rows)
            with self.assertRaises(ValueError):
                check(stage, trace()[-4:])


if __name__ == "__main__":
    unittest.main()
