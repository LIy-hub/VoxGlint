import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Scripts"))
from run_fluid_lease import check, drained, events, require_growth, require_wake


LOG = """[time] FluidLeaseGT epoch=2 scene=1 state=live pulse=1 reset=1 grow=0 history=700 working=900
FluidLeaseRT epoch=2 dispatch=1 steps=4 size=512 layers=1
FluidLeaseGT epoch=3 scene=1 state=drain pulse=0 reset=0 grow=0 history=700 working=900
FluidLeaseEnergy epoch=3 flags=4 consecutive=0
FluidLeaseEnergy epoch=3 flags=0 consecutive=1
FluidLeaseEnergy epoch=3 flags=0 consecutive=2
FluidLeaseEnergy epoch=3 flags=0 consecutive=3
FluidLeaseGT epoch=4 scene=1 state=sleep history=500 working=500
FluidLeaseGT epoch=5 scene=1 state=free history=0 working=0
FluidLeaseRelease epoch=5 owned=0"""

GROW = """FluidLeaseGT epoch=6 scene=1 state=drain layers=2 pulse=0 reset=0 grow=1 history=1200 working=2500
FluidLeaseRT epoch=6 dispatch=6 steps=4 size=512 layers=2"""


class LeaseReplay(unittest.TestCase):
    def test_wake(self):
        require_wake(list(events(LOG)))
        with self.assertRaises(ValueError):
            require_wake(list(events(LOG.replace("RT epoch=2", "RT epoch=1"))))

    def test_quiet(self):
        self.assertTrue(drained(list(events(LOG))))
        for corrupt in ("Energy epoch=3 flags=0 consecutive=1", "Release epoch=5", "GT epoch=4"):
            self.assertFalse(drained(list(events(LOG.replace(corrupt, "omitted")))))
        self.assertFalse(drained(list(events(LOG.replace("Energy epoch=3 flags=0 consecutive=3",
                                                        "Energy epoch=2 flags=0 consecutive=3")))))
        with self.assertRaises(ValueError):
            drained(list(events(LOG + "\nFluidLeaseRT epoch=5 dispatch=2")))

    def test_faults(self):
        for a, b in [("flags=4", "flags=8"), ("working=900", "working=123456789"), ("owned=0", "owned=1")]:
            with self.assertRaises(ValueError):
                check(list(events(LOG.replace(a, b))))

    def test_growth(self):
        require_growth(list(events(GROW)))
        for bad in (GROW.replace("reset=0", "reset=1"), GROW + "\n" + GROW, GROW.splitlines()[0]):
            with self.assertRaises(ValueError):
                require_growth(list(events(bad)))


if __name__ == "__main__":
    unittest.main()
