"""Lightweight acceptance and failure injection. Does not launch any viewer or game."""
import gzip
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Scripts"))
import fluid_lease_stress_checks as audit
import fluid_lease_world as worlds
import run_fluid_lease as lease
from nbt_anvil import dumps_nbt, nbt_compound, nbt_int


def grid(frame=12, away=False, wet=False, reset=False):
    pos = "x=320 y=201 z=320" if away else "x=0 y=157 z=7"
    n = int(wet)
    return (f"FluidLeaseGrid scene={int(not reset)} reset={int(reset)} {pos} chunks={n} origin={n} "
            f"faces={n} falls={n} flow={n} cells={n} cpu={n*400} reserved=1024 frame={frame}\n")


def plan(epoch, state):
    live = int(state == "live")
    return (f"FluidLeaseGT epoch={epoch} scene=1 state={state} size=512 layers=2 age=1 flow=1 "
            f"pulse={live} continuous=0 reset={live} grow=0 trim=0 history={int(state!='free')*5000} "
            f"working=7500 us=120\n")


def release(epoch):
    return (f"FluidLeaseReturn epoch={epoch} owned=0 us=200\n"
            f"FluidLeaseReadback owned=0 pending=0 dispatch={epoch*24}\n"
            f"FluidLeaseRelease epoch={epoch} owned=0 us=212\n")


def rt(epoch, dispatch):
    return f"FluidLeaseRT epoch={epoch} dispatch={dispatch} steps=4 size=512 layers=2 us=137\n"


def first(epoch):
    return plan(epoch,"live")+f"FluidLeaseClear epoch={epoch} reset=1 grow=0 bytes=2097152\n"+rt(epoch,1)


QUIET = first(1)+plan(2,"drain")+"".join(
    f"FluidLeaseEnergy epoch=2 flags=0 consecutive={i}\n" for i in (1,2,3))+plan(3,"sleep")+plan(4,"free")+release(4)
PAIR = "".join(f"WaterP3 entity entry impulse=1.00 radius=0.2\nWaterP3 body id={i} kind=1 impact=1.00 submerged=0\n"
               for i in (12,24))+first(5)
WIDE = grid(wet=True)+"".join(f"WaterP3 active=1 falls=8 fallImpulses=8 rain=0\n"+rt(5,i*24) for i in range(1,5))
FAR = plan(6,"free")+release(6)+grid(48,True)+grid(60,True)
EXIT = "Minecraft bridge disconnected.\n"+grid(reset=True)+release(7)


class Trace(unittest.TestCase):
    def test_valid_cycle(self):
        self.assertTrue(audit.idle(audit.rows(grid()+grid(24))))
        self.assertEqual(audit.first(audit.rows(QUIET)),17)
        self.assertTrue(lease.drained(audit.rows(QUIET)))
        self.assertEqual(audit.paired(PAIR),17)
        audit.wide(WIDE)
        self.assertTrue(audit.idle(audit.rows(FAR),away=True))
        self.assertTrue(audit.disconnected(EXIT))
        report = audit.summary(audit.rows(QUIET+PAIR+WIDE+FAR+EXIT))
        self.assertEqual((report["returns"],report["clears_bytes"],report["max_return_us"]),(3,4194304,12))

    def test_idle_needs_actual_unload_and_multiple_frames(self):
        for text in (grid(48,True), grid()+grid(24), FAR+grid(72,True,True), FAR+rt(6,90)):
            self.assertFalse(audit.idle(audit.rows(text),away=True))

    def test_wrong_pulse(self):
        for fake in (PAIR.replace("id=24","id=12"), PAIR.replace("bytes=2097152","bytes=0"),
                     PAIR.replace("reset=1","reset=0"), PAIR.replace("us=137","us=104"),
                     PAIR.replace("RT epoch=5","RT epoch=4")):
            with self.assertRaises(ValueError):
                audit.paired(fake)

    def test_lost_lane_or_restart(self):
        for text in (WIDE.replace("Impulses=8","Impulses=7"), WIDE+plan(6,"sleep"), WIDE+release(6), WIDE+first(7)):
            with self.assertRaises(ValueError):
                audit.wide(text)

    def test_reconnect_requires_real_disconnect(self):
        self.assertFalse(audit.disconnected(EXIT.replace("disconnected","refreshed")))
        self.assertFalse(audit.disconnected(EXIT.replace("scene=0","scene=1")))
        self.assertFalse(audit.disconnected(EXIT.replace("Return epoch=7","Return epoch=8")))
        for bad in (EXIT+rt(7,900),EXIT.replace("flow=0","flow=1"),EXIT.replace("pending=0","pending=1"),
                    EXIT.replace("owned=0","owned=1")):
            with self.assertRaises(ValueError):
                audit.disconnected(bad)

    def test_watchdog(self):
        for bad in (QUIET.replace("working=7500","working=100000000"),QUIET.replace("trim=0","trim=1"),
                    QUIET.replace("flags=0","flags=8"),"Ensure condition failed:"):
            with self.assertRaises(ValueError):
                audit.rows(bad)
        for invalid in (QUIET.replace("FluidLeaseRelease","absent"),QUIET.replace("FluidLeaseReadback","absent")):
            with self.assertRaises(ValueError):
                audit.returns(audit.rows(invalid))

    def test_new_world_only(self):
        with tempfile.TemporaryDirectory() as root:
            base = Path(root)
            seed_world = base/"template"
            seed_world.mkdir()
            dims = nbt_compound({"minecraft:overworld":nbt_compound({})})
            data = nbt_compound(dict(DataVersion=nbt_int(3465),WorldGenSettings=nbt_compound(dict(dimensions=dims))))
            source = gzip.compress(dumps_nbt(nbt_compound({"Data":data})))
            (seed_world/"level.dat").write_bytes(source)
            (seed_world/"region").mkdir()
            seen = set()
            for index in range(21):
                save = base / f"Lease{index:02d}"
                metadata = worlds.create(seed_world,save,1000+index)
                self.assertFalse((save/"region").exists())
                self.assertTrue((save/"datapacks/lease-pair/data/lease/functions/pair.mcfunction").is_file())
                with self.assertRaises(ValueError):
                    worlds.confirm(save,metadata)
                seen.add(metadata["seed"])
            with self.assertRaises(ValueError):
                worlds.create(seed_world,save,17)
            self.assertEqual(len(seen),21)
            self.assertEqual((seed_world/"level.dat").read_bytes(),source)


if __name__ == "__main__":
    unittest.main()
