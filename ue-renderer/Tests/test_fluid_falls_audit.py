"""Offline parser and negative controls. No launch, no world access."""
from copy import deepcopy
import math
import os
from pathlib import Path
import subprocess
import tempfile
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Scripts"))
import run_fluid_falls as falls

CAMERA = [0.5, 154, 9, 180, 4]


def audit(stage):
    columns, height = falls.shape(stage)
    rows = [f"LogTemp: Display: FluidFalls snap=32 scene=2 rev=7 time=1.0 eye=0.5,155.62,9.0 "
            f"stitched={len(columns)} width={len(columns)} active={len(columns)} culled=0"]
    for i,(x, direction) in enumerate(columns.items()):
        base,z,drop = (157,-0.5,8) if stage == "fallsCascade" and x == 0 else (
            (151,0.5,6) if stage == "fallsCascade" else (151,-0.5,height))
        speed = -min(15.0,(2.56 + 16*drop)**0.5) if height else direction*1.2
        source = f"{x+0.5},{base+0.875+drop},{z}" if height else f"{x+0.5},148.5,1.5"
        target = f"{x+0.5},{base+0.875},{z+0.75 if height else 1.5}"
        sections = {0:0, 1:1, 3:1, 6:1, 8:1, 14:2, 20:2, 48:4}[drop]
        if base == 157:
            sections = 2
        rows.append(f"LogTemp: Display: FluidFall snap=32 id={123456+i} kind={'fall' if height else 'bubble'} "
                    f"lip={source} fromLayer=0 fromGroup=1 fromRev=7 target={target} "
                    f"layer=0 group=1 rev=7 speed={speed:.4f} depth=3.8750 force=1.0 radius=0.52 blocks={drop} sections={sections}")
    rows.append("LogTemp: Display: FluidFallsEnd snap=32")
    return ("\r\n".join(rows)+"\r\n").encode()


def one(stage):
    snapshot, = falls.Stream().feed(audit(stage))
    return snapshot


class FallsTest(unittest.TestCase):
    def test_stages(self):
        matrix = list(falls.stages(False))
        self.assertEqual(len(matrix),27)
        self.assertEqual(len(set(matrix)),27)
        self.assertEqual(len(list(falls.stages(True))),15)
        self.assertLess(matrix.index("fallsWall"),matrix.index("fallsOpen"))
        self.assertLess(matrix.index("fallsReroute"),matrix.index("fallsOff"))
        for stage in matrix:
            with self.subTest(stage=stage):
                values = falls.validate(stage,one(stage),CAMERA)
                self.assertEqual(values.keys(),falls.shape(stage)[0].keys())

    def test_incomplete_and_interleaved(self):
        reader = falls.Stream()
        data = audit("fallsW1H3")
        result = []
        for byte in data:
            result.extend(reader.feed(bytes([byte])))
        self.assertEqual(result,[one("fallsW1H3")])
        self.assertEqual(list(reader.feed(data[:-3])),[])
        with self.assertRaises(ValueError):
            list(falls.Stream().feed(data.replace(b"active=1",b"active=2")))
        self.assertEqual(list(falls.Stream().feed(data.replace(b"FluidFallsEnd snap=32",
                                                              b"FluidFallsEnd snap=50"))),[])

    def test_wrong_endpoint(self):
        snapshot = one("fallsW3H8")
        for field,value in (("fromGroup","2"),("group","2"),("layer","1"),("fromLayer","1"),
                            ("fromRev","6"),("rev","5"),("speed","-0.5"),("speed","nan"),
                            ("target","0.5,156,0.25"),("lip","-0.5,154.8,-0.5"),
                            ("blocks","0"),("sections","2"),("radius","0"),("force","0"),("depth","-1"),("id","123457")):
            with self.subTest(field=field):
                bad = deepcopy(snapshot)
                bad["events"][0][field] = value
                with self.assertRaises(ValueError):
                    falls.validate("fallsW3H8",bad,CAMERA)
        with self.assertRaises(ValueError):
            falls.validate("fallsOff",snapshot,CAMERA)
        with self.assertRaises(ValueError):
            falls.validate("fallsOpen",one("fallsWall"),CAMERA)
        with self.assertRaises(ValueError):
            falls.validate("fallsW3H8",snapshot,[30.0,154,9,180,4])
        with self.assertRaises(ValueError):
            falls.validate("fallsW3H8",dict(snapshot, width="1"),CAMERA)

    def test_bubble_controls(self):
        for stage in ("fallsSwap","fallsCap","fallsStop"):
            with self.assertRaises(ValueError):
                falls.validate(stage,one("fallsBubbles"),CAMERA)
        with self.assertRaises(ValueError):
            falls.validate("fallsStop",dict(one("fallsStop"),culled="1"),CAMERA)


def check_plan(args):
    """Compile just the optional class and enumerate command batches; do not start Fabric."""
    cache = args.cache / ".fabric"
    client, = cache.glob("remappedJars/minecraft-1.20.1-*/client-intermediary.jar")
    stages = list(falls.stages(False))
    args.output.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output) as directory:
        temp = Path(directory)
        game = falls.live.game_command(args,temp,"Ripples")
        cp = os.pathsep.join([str(client),game[game.index("-cp")+1]])
        source = Path(__file__).with_name("FluidFallsScenes.java")
        subprocess.run([args.java.with_name("javac.exe"),"--release","17","-proc:none",
                        "-cp",cp,"-d",temp,source],check=True)
        commands = subprocess.check_output([args.java,"-cp",str(temp)+os.pathsep+cp,
                                            "fluidqa.FluidFallsScenes",*stages],text=True)
    counts = dict.fromkeys(stages,0)
    for row in commands.splitlines():
        name, action, *fields = row.split()
        if action == "tp":
            if fields[0] != "@a" or len(fields) != 6 or not all(math.isfinite(float(v)) for v in fields[1:]):
                raise ValueError(row)
            counts[name] += 1
        elif action in ("fill","setblock"):
            start = tuple(map(int,fields[:3]))
            end = tuple(map(int,fields[3:6])) if action == "fill" else start
            if not all(-13 <= x <= 9 and 147 <= y <= 211 and -8 <= z <= 9 for x,y,z in (start,end)):
                raise ValueError(row)
            if math.prod(abs(a-b)+1 for a,b in zip(start,end)) > 32768:
                raise ValueError(row)
            if "level=" in row or "bubble_column" in row:
                raise ValueError("must let Minecraft generate the stream")
        else:
            raise ValueError(row)
    if set(counts.values()) != {1}:
        raise ValueError(counts)
    print(f"Compiled and inspected {len(commands.splitlines())} commands for {len(stages)} cameras.")


if __name__ == "__main__":
    if "--client-plan" in sys.argv:
        sys.argv.remove("--client-plan")
        check_plan(falls.live.arguments())
    else:
        unittest.main()
