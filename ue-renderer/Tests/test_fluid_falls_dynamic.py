"""R09 acceptance logic only. All traces below are synthetic counterexamples or controls."""
from copy import deepcopy
from pathlib import Path
import sys
import unittest
import math
import re

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"Scripts"))
import fluid_falls_dynamic_checks as qa


def column(value):
    return value.ljust(49,".")


def end(stage):
    r = dict(A=column("."), B="."*9,C="."*9,pool="0QQ",gate="??????",bank="????",camera=1,fuse=-1)
    if stage=="GateInit":
        r.update(gate="p.PH.R",pool="00Q")
    if stage in ("GateMain","BackA","BackB"):
        r.update(A=column("888888880"),gate="p8PH.R",pool="00Q")
    if stage in ("DivertA","DivertB"):
        r.update(A=column("1......H0"),B="888888883",gate="PHp1R.",pool="00Q")
    if stage=="Bank":
        r.update(bank="0D..",pool="QQ0")
    if stage=="Breach":
        r.update(bank="0123",C="888888883",pool="QQ0")
    if stage in ("Pool","Recycle","Revive","Direct","OverRock"):
        r.update(A=column("888888880"),pool="OQQ" if stage in ("Direct","OverRock") else "0QQ")
    if stage=="Lava":
        r.update(A=column("G"),pool="LQQ")
    if stage=="Touch":
        r.update(A=column("0"),pool="OQQ")
    if stage in ("Long","LongBack"):
        r.update(A="8"*48+"0")
    return r


def trace(stage):
    r = end(stage)
    result = []
    if stage=="Breach":
        result = [dict(end("Bank"),fuse=t) for t in (20,19,18)]
        result.append(dict(end("Bank"),bank="0..."))
    if stage in ("LongCut","LongCutB","LongBack"):
        for n in (48,35,19,3):
            line = "8"*n+"."*(49-n) if stage!="LongBack" else "."*n+"8"*(48-n)+"0"
            result.append(dict(r,A=line))
    n = len(result)
    result += [dict(r) for _ in range(12)]
    for i,row in enumerate(result):
        row.update(world=100+i,tick=4+i,ms=1000+50*i,stable=max(0,i-n+1))
    return result


def frame(stage, stamp, t, identity=41):
    expected = qa.STAGES[stage]
    snap = dict(snap=str(stamp),time=str(t),scene="1",rev=str(stamp),eye="1.5,155.62,8.5",
                stitched="1",culled="0",events=[])
    if expected:
        x,h = expected
        speed = -min(15.,math.sqrt(2.56+16*h))
        snap["events"].append(dict(lip=f"{x+.5},{151.875+h},-0.5",target=f"{x+.5},151.875,0.25",
            id=str(identity),kind="fall",rev=str(stamp),fromRev=str(stamp),group="1",fromGroup="1",
            fromLayer="0",layer="0",blocks=str(h),sections="1" if h==8 else "4",speed=str(speed),force="1",depth="1"))
    return snap


class Dynamic(unittest.TestCase):
    def test_java_interventions(self):
        # Static source check only. The integration run also checks the emitted batches.
        source = Path(__file__).with_name("FluidFallsScenes.java").read_text(encoding="utf8")
        body = source.split("private static String[] dynamics(String stage) {",1)[1].split("default ->",1)[0]
        self.assertIn('if (stage.endsWith("Hold")) return new String[0];',body)
        self.assertIn('private static final String VIEW = "'+qa.VIEW+'";',source)
        groups = re.split(r"case (.*?) -> ",body)[1:]
        keys = set()
        for names,code in zip(groups[::2],groups[1::2]):
            batch = re.findall(r'batch.add\("([^"]+)"\)',code)+[qa.VIEW]
            for name in re.findall(r'"(\w+)"',names):
                qa.commands(name,batch)
                keys.add(name)
        self.assertEqual(keys,set(qa.STAGES))

    def test_all_cases(self):
        self.assertEqual(len(qa.STAGES),20)
        for tag in qa.STAGES:
            data = trace(tag)
            text = "\n".join(" ".join(f"{k}={v}" for k,v in r.items()) for r in data)
            self.assertEqual(data,qa.parse(text))
            qa.transition(tag,data)
            qa.terminal(tag,data[-12:],held=True)
            check = qa.Witness(tag,set())
            check.feed(frame(tag,1,0),False)
            check.feed(frame(tag,2,1),True)
            self.assertFalse(check.proven)
            check.feed(frame(tag,3,2),True)
            self.assertTrue(check.proven)

    def test_gate_needs_both_heads(self):
        for tag in ("DivertA","DivertB","BackA","BackB"):
            data = trace(tag)
            for row in data:
                row["gate"]=row["gate"].replace("H",".")
            with self.assertRaises(ValueError):
                qa.transition(tag,data)
            with self.assertRaises(ValueError):
                qa.commands(tag,["setblock 0 159 -1 water",qa.VIEW])

    def test_tnt_not_setblock(self):
        with self.assertRaises(ValueError):
            qa.commands("Breach",["setblock 0 159 -1 air",qa.VIEW])
        with self.assertRaises(ValueError):
            qa.transition("Breach",trace("Breach")[-12:])
        seq = trace("Breach")
        seq[0]["C"]="8"*9
        with self.assertRaises(ValueError):
            qa.transition("Breach",seq)

    def test_solid_reaction_and_restoration(self):
        for tag,wrong in (("Touch","Lava"), ("Direct","Pool"), ("Revive","Direct"), ("OverRock","Touch")):
            with self.assertRaises(ValueError):
                qa.transition(tag,trace(wrong))
        with self.assertRaises(ValueError):
            qa.commands("Touch",["setblock 0 151 0 obsidian",qa.VIEW])
        with self.assertRaises(ValueError):
            qa.commands("Revive",["setblock 0 151 0 water"],hold=True)

    def test_partial_column_required(self):
        for tag in ("LongCut","LongBack","LongCutB"):
            with self.assertRaises(ValueError):
                qa.transition(tag,trace(tag)[-12:])
            with self.assertRaises(ValueError):
                qa.terminal(tag,trace(tag),held=True)

    def test_revoke_before_new_identity(self):
        state = qa.Witness("BackB",{41})
        with self.assertRaises(ValueError):
            state.feed(frame("BackB",9,9,41),True)
        for k in (10,11):
            state.feed(frame("BackB",k,k,42),True)
        with self.assertRaises(ValueError):
            state.feed(frame("BackB",12,12,43),True)
        with self.assertRaises(ValueError):
            state.feed(frame("GateInit",13,13),True)

    def test_p3_scope_and_reactivation(self):
        data = frame("BackA",1,1,11)
        line = "WaterP3 512x512 domain=48.0m active=1 bodies=0 hulls=0 falls=1 fallImpulses=1 rain=0 crowns=0"
        self.assertTrue(qa.p3("BackA",line,[data])["isolated"])
        with self.assertRaises(ValueError):
            qa.p3("BackA",line.replace("Impulses=1","Impulses=2"),[data])
        mixed = deepcopy(data)
        mixed["events"].append(dict(lip="30.5,159.75,-0.5"))
        self.assertFalse(qa.p3("BackA",line,[mixed])["isolated"])
        w = qa.Witness("BackA",set())
        w.feed(data,False)
        w.feed(frame("Bank",2,2),False)
        with self.assertRaises(ValueError):
            w.feed(frame("BackA",3,3,11),True)

    def test_bad_contacts(self):
        s = frame("Breach",1,1)
        for item in (dict(fromRev="0"),dict(group="2"),dict(target="2.5,152.8,0.25"),
                     dict(layer="1"),dict(sections="2"),dict(speed="nan"),dict(lip="0.5,159.875,-0.5")):
            bad = deepcopy(s)
            bad["events"][0].update(item)
            with self.assertRaises(ValueError):
                qa.target("Breach",bad)
        with self.assertRaises(ValueError):
            qa.target("Bank",s)
        with self.assertRaises(ValueError):
            qa.contacts(dict(s,events=s["events"]*2))


if __name__=="__main__":
    unittest.main()
