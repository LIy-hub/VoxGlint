"""Offline R05 controls. Optional --client-plan compiles only the isolated Java fixture."""
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"Scripts"))
import run_fluid_falls_optics as r05


def walls(tag):
    sky = 0 if tag in ("Seal","Torch") else 15
    screen = {"Glass":"glass","Rock":"stone"}.get(tag,"air")
    start = f"camera 6.5 154 5.5 132.7 -2\noptics time={r05.CLOCK.get(tag,6000)} sky={sky} eyeY=155.62\n"
    blocks = {"0 175 1":"air" if sky else "stone", "7 175 0":"stone","0 154 -7":"stone","5 154 4":screen,
              "4 152 1":"torch" if tag=="Torch" else "air","0 151 1":"water","0 153 -1":"water","0 171 -1":"water"}
    return (start+"".join(f"{p} Block{{minecraft:{b}}}\n" for p,b in blocks.items())).encode()


class Optics(unittest.TestCase):
    def test_pairs(self):
        self.assertEqual(len(r05.STAGES),len(set(r05.STAGES)))
        for a,b in r05.PAIRS:
            self.assertTrue({a,b}<=set(r05.STAGES))
        for tag in ("Sky","Seal","Torch","Reopen","Glass","Rock","Night","Return"):
            self.assertEqual(r05.geometry(tag,walls(tag)),(r05.FIXED,155.62))
        for tag,invalid in (("Seal",walls("Sky")),("Glass",walls("Rock")),("Sky",walls("Night")),
                            ("Sky",walls("Sky").replace(b"132.7",b"130.0"))):
            with self.assertRaises(ValueError):
                r05.geometry(tag,invalid)

    def test_light_medium_and_pose(self):
        snapshot = dict(snap="7",eye="6.5,155.62,5.5")
        row = dict(snap="7",view="70",wet="0",age="1",ev="8",sun="0,0.96,0.28",
                   forward=",".join(map(str,r05.direction(r05.FIXED))))
        args = ("Back",r05.FIXED,155.62,snapshot)
        self.assertGreater(r05.verify(*args,row,8),.6)
        for bad in (dict(wet="1"),dict(age="3"),dict(view="0"),dict(ev="7"),dict(snap="9"),
                    dict(sun="0,-0.96,0.28"),dict(sun="0,0,0"),dict(forward="0,1,0")):
            with self.assertRaises(ValueError):
                r05.verify(*args,{**row,**bad},8)
        with self.assertRaises(ValueError):
            r05.verify("Dip",r05.FIXED,155.62,snapshot,dict(row,sun="0,0,1"),8)

    def test_no_atmospheric_fog_underwater(self):
        fog = "FluidImpacts t=1 scene=1 input=8 sheets=1 drops=2 spray=3 bubbles=4 mist=0 fog=2\n"*3
        self.assertEqual(r05.impact_counts(fog,"Sky",2,"1")["fog"],2)
        self.assertEqual(r05.impact_counts(fog.replace("fog=2","fog=0"),"Deep",2,"1")["bubbles"],4)
        for tag,mode in (("Sheet",2),("Deep",2),("Sky",1),("Sky",-1)):
            with self.assertRaises(ValueError):
                r05.impact_counts(fog,tag,mode,"1")
        with self.assertRaises(ValueError):
            r05.impact_counts("","Sky",2,"1")

    def test_gallery_preserves_visual_review(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            r05.gallery(folder,{"Sky":{"images":{"one.png":"hash"}},"Seal":{"images":{"two.png":"hash"}}})
            report = (folder/"r05.html").read_text(encoding="utf8")
            self.assertIn("待人工核对",report)
            self.assertIn("Sky / Seal",report)


def plan(args):
    # Same optional class as the F4.8 stress run. No Minecraft or Fabric boot.
    stages = ["fallsR05"+s for s in r05.STAGES]
    client, = (args.cache/".fabric").glob("remappedJars/minecraft-1.20.1-*/client-intermediary.jar")
    with tempfile.TemporaryDirectory() as temp:
        command = r05.live.game_command(args,Path(temp),"Ripples")
        cp = os.pathsep.join([str(client),command[command.index("-cp")+1]])
        source = Path(__file__).with_name("FluidFallsScenes.java")
        subprocess.run([args.java.with_name("javac.exe"),"--release","17","-proc:none",
                        "-encoding","UTF-8","-cp",cp,"-d",temp,source],check=True)
        output = subprocess.check_output([args.java,"-cp",temp+os.pathsep+cp,"fluidqa.FluidFallsScenes",
                                          "fallsW8H8",r05.BASE,*stages],text=True)
    targets = set()
    clocks = set()
    for row in output.splitlines():
        stage,action,*fields = row.split()
        if action == "tp":
            if stage in targets or fields[0]!="@a" or len(fields)!=6:
                raise ValueError(row)
            targets.add(stage)
            if stage[8:] in r05.STATIC and list(map(float,fields[1:])) != r05.FIXED:
                raise ValueError(row)
        elif action == "time":
            if fields!=["set",str(r05.CLOCK.get(stage[8:],6000))] or stage in clocks:
                raise ValueError(row)
            clocks.add(stage)
        elif action in ("fill","setblock"):
            start = list(map(int,fields[:3]))
            end = list(map(int,fields[3:6])) if action=="fill" else start
            if any(not(-13<=x<=9 and 147<=y<=211 and -8<=z<=9) for x,y,z in (start,end)):
                raise ValueError(row)
            if math.prod(abs(a-b)+1 for a,b in zip(start,end))>32768:
                raise ValueError(row)
            if stage in stages and fields[-1] not in ("air","stone","glass","torch"):
                raise ValueError(row)
        else:
            raise ValueError(row)
    if targets!=set(stages+["fallsW8H8",r05.BASE]) or clocks!=set(stages):
        raise ValueError("incomplete command plan")
    print(f"checked {len(stages)} R05 poses and two falls fixtures")


if __name__ == "__main__":
    if "--client-plan" in sys.argv:
        sys.argv.remove("--client-plan")
        plan(r05.live.arguments())
    else:
        unittest.main()
