"""Offline checks for the MC and renderer sides of R09. Never infer an MC state from a command."""
from dataclasses import dataclass, field
from math import isfinite, sqrt
import re

import run_fluid_falls as falls

PREFIX = "fallsR09"
# x, drop. None requires no contact anywhere in the isolated test volume.
STAGES = dict(GateInit=None, GateMain=(0,8), DivertA=(3,8), BackA=(0,8), DivertB=(3,8), BackB=(0,8),
              Bank=None, Breach=(2,8), Pool=(0,8), Direct=None, Recycle=(0,8), Drain=None,
              Lava=None, Touch=None, OverRock=None, Revive=(0,8),
              Long=(0,48), LongCut=None, LongBack=(0,48), LongCutB=None)
VIEW = "tp @a 1.5 154 8.5 180 -4"
POWER = ["setblock -2 158 -1 redstone_block", "setblock 1 159 -3 air"]
BACK = ["setblock 1 159 -3 redstone_block", "setblock -2 158 -1 air"]
ACTIONS = dict(GateMain=["setblock 0 159 -1 water"],DivertA=POWER,DivertB=POWER,BackA=BACK,BackB=BACK,
               Breach=["summon minecraft:tnt 1.5 159 -0.5 {Fuse:36s,NoGravity:1b,Motion:[0d,0d,0d]}"],
               Direct=["setblock 0 151 0 lava"],Recycle=["setblock 0 151 0 water"],
               Drain=["setblock 0 159 -1 air"],Lava=["setblock 0 151 -1 glass","setblock 0 151 0 lava"],
               Touch=["setblock 0 151 -1 water"],
               OverRock=["setblock 0 151 -1 air","setblock 0 159 -1 water"],Revive=["setblock 0 151 0 water"],
               LongCut=["setblock 0 199 -1 air"],LongBack=["setblock 0 199 -1 water"],LongCutB=["setblock 0 199 -1 air"])


def commands(stage, batch, hold=False):
    if stage not in STAGES:
        raise ValueError(stage)
    if hold:
        if batch:
            raise ValueError("passive confirmation modified the fixture")
        return
    if not batch or batch[-1]!=VIEW or stage in ACTIONS and batch[:-1]!=ACTIONS[stage]:
        raise ValueError(f"unexpected intervention {stage}: {batch}")


def parse(raw):
    result = []
    for line in raw.splitlines():
        row = dict(s.split("=",1) for s in line.split())
        for k in ("tick","world","ms","stable","camera","fuse"):
            row[k] = int(row[k])
        if any(len(row[k])!=n for k,n in dict(A=49,B=9,C=9,pool=3,gate=6,bank=4).items()):
            raise ValueError("truncated MC sample")
        if result and (row["tick"]!=result[-1]["tick"]+1 or row["ms"]<result[-1]["ms"]):
            raise ValueError("gap in the MC trace or clock went backwards")
        result.append(row)
    return result


def state(row):
    return tuple(row[k] for k in ("A","B","C","pool","gate","bank","camera","fuse"))


def dry(col):
    return col[0] in ".1234567" and set(col[1:])=={"."}


def terminal(stage, data, held=False):
    tail = data[-12:]
    if len(tail)!=12 or [r["stable"] for r in tail]!=list(range(1,13)) or len({state(r) for r in tail})!=1:
        raise ValueError(f"{stage}: insufficient stable MC evidence")
    if held and len(data)!=12:
        raise ValueError(f"{stage}: MC changed during passive confirmation")
    r = tail[-1]
    a,b,c = r["A"],r["B"],r["C"]
    pool,gate = r["pool"],r["gate"]
    jet = a[:9]=="8"*8+"0"
    if stage=="GateInit":
        ok = pool[:2]=="00" and gate=="p.PH.R" and dry(a) and dry(b)
    elif stage in ("GateMain","BackA","BackB"):
        ok = pool[:2]=="00" and gate=="p8PH.R" and jet and dry(b)
    elif stage in ("DivertA","DivertB"):
        ok = pool[:2]=="00" and gate=="PHp1R." and a[7:9]=="H0" and dry(a[:7]) and b=="8"*8+"3"
    elif stage=="Bank":
        ok = pool[2]=="0" and r["bank"]=="0D.." and dry(c)
    elif stage=="Breach":
        ok = pool[2]=="0" and r["bank"]=="0123" and c=="8"*8+"3"
    elif stage in ("Pool","Recycle","Revive"):
        ok = pool[0]=="0" and jet
    elif stage in ("Direct","OverRock"):
        ok = pool[0]=="O" and jet
    elif stage=="Drain":
        ok = pool[0]=="0" and dry(a)
    elif stage=="Lava":
        ok = pool[0]=="L" and a[0]=="G"
    elif stage=="Touch":
        ok = pool[0]=="O" and a[0]=="0"
    elif stage in ("Long","LongBack"):
        ok = pool[0]=="0" and a=="8"*48+"0"
    elif stage in ("LongCut","LongCutB"):
        ok = pool[0]=="0" and dry(a)
    else:
        raise ValueError(stage)
    if not ok or r["camera"]!=1 or r["fuse"]!=-1:
        raise ValueError(f"{stage}: wrong terminal state {r}")
    return tail[0]


def transition(stage, data):
    stable = terminal(stage,data)
    report = {"stable_since_tick":stable["tick"],"stable_since_host_ms":stable["ms"]}
    if stage=="Breach":
        armed = [r for r in data if r["fuse"]>0 and r["bank"]=="0D.."]
        if len(armed)<2 or armed[0]["fuse"]<=armed[-1]["fuse"]:
            raise ValueError("no decreasing live TNT fuse behind an intact bank")
        broken = next(r for r in data if r["bank"][1]!="D")
        arrived = next(r for r in data if r["C"][0] in "89abcdef")
        if broken["tick"]<=armed[-1]["tick"] or arrived["tick"]<=broken["tick"]:
            raise ValueError("expected TNT, breach, then water at the foot")
        report.update(fuse_start=armed[0]["fuse"],fuse_last=armed[-1]["fuse"],
                      broken_tick=broken["tick"],foot_tick=arrived["tick"])
    if stage in ("LongCut","LongCutB","LongBack"):
        filling = stage=="LongBack"
        fronts = []
        for i in (47,31,15,0):
            change = next(r for r in data if (r["A"][i] in "89abcdef")==filling)
            fronts.append(dict(y=151+i,tick=change["tick"],world=change["world"],ms=change["ms"]))
        if any(lo["tick"]<=hi["tick"] for hi,lo in zip(fronts,fronts[1:])):
            raise ValueError("no ordered propagation through the four sections")
        if not any((r["A"][47]=="8")==filling and (r["A"][0]=="8")!=filling for r in data):
            raise ValueError("missing partial column witness")
        report["fronts"] = fronts
    return report


def p3(stage, text, bracket):
    """P3 only reports a global count. Do not assign it to a particular fall in a mixed scene."""
    pairs = [(int(a),int(b)) for a,b in re.findall(r"\bWaterP3 \d+x\d+ [^\r\n]*?falls=(\d+) fallImpulses=(\d+)",text)]
    if not pairs:
        raise ValueError("missing WaterP3 injection counters")
    isolated = bool(bracket) and all(len(s["events"])==len(contacts(s)) for s in bracket)
    count = int(STAGES[stage] is not None)
    if isolated and any(pair!=(count,count) for pair in pairs):
        raise ValueError(f"{stage}: extra or missing P3 injection {pairs}")
    return dict(isolated=isolated,global_counts=pairs)


def contacts(snap):
    if int(snap["culled"]):
        raise ValueError("contact cap obscures evidence")
    result = []
    for event in snap["events"]:
        p = falls.vector(event["lip"])
        if not (-13<=p[0]<10 and 147<=p[1]<212 and -8<=p[2]<10):
            continue
        if event["rev"]!=snap["rev"] or event["fromRev"]!=snap["rev"]:
            raise ValueError("mixed topology revisions")
        if event["kind"]!="fall" or any(int(event[k])!=1 for k in ("group","fromGroup")):
            raise ValueError("non-water contact in the fixture")
        if event["layer"]!="0" or event["fromLayer"]!="0":
            raise ValueError("unexpected layer in the one-level fixture")
        if int(event["id"])<=0 or any(e["id"]==event["id"] or e["lip"]==event["lip"] for e in result):
            raise ValueError("duplicate or invalid source ID")
        result.append(event)
    return result


def target(stage, snap):
    """Check exact endpoints, layer, impact direction and number of stitched sections."""
    events = contacts(snap)
    x,y,z = falls.vector(snap["eye"])
    if max(abs(x-1.5),abs(y-155.62),abs(z-8.5))>.08:
        raise ValueError("camera not at the common station")
    expected = STAGES[stage]
    if expected is None:
        if events:
            raise ValueError("withdrawn target is still active")
        return None
    if len(events)!=1 or int(snap["stitched"])<1:
        raise ValueError("missing or extra active outlets")
    e, = events
    lane, height = expected
    lip = falls.vector(e["lip"])
    foot = falls.vector(e["target"])
    if (abs(lip[0]-lane-.5)>.001 or abs(foot[0]-lane-.5)>.001 or
            abs(lip[2]+.5)>.001 or abs(foot[2]-.25)>.001 or not 151.5<foot[1]<=152 or
            not 151+height<lip[1]<=152+height or e["layer"]!="0" or e["fromLayer"]!="0"):
        raise ValueError(f"wrong path for {stage}: {e}")
    sections = ((150+height)>>4) - (151>>4) + 1
    speed = -min(15.,sqrt(2.56+16.*(lip[1]-foot[1])))
    if ((int(e["blocks"]),int(e["sections"]))!=(height,sections) or not abs(float(e["speed"])-speed)<.003
            or not 0<float(e["force"])<=1.65001 or not 0<float(e["depth"])<=4.01):
        raise ValueError(f"invalid discharge {e}")
    return int(e["id"])


@dataclass
class Witness:
    stage: str
    retired: set
    session: str | None = None
    candidate: tuple | None = None
    proven: bool = False
    reason: str = "no complete snapshots"
    prior_ids: set = field(default_factory=set)

    def feed(self, snap, acknowledged):
        if self.session is None:
            self.session = snap["scene"]
        if self.session!=snap["scene"]:
            raise ValueError("scene changed during the fixture")
        visible = {int(e["id"]) for e in contacts(snap)}
        self.retired.update(self.prior_ids-visible)
        self.prior_ids = visible
        if visible.intersection(self.retired):
            raise ValueError("retired source ID reappeared")
        if not acknowledged:
            return
        try:
            identity = target(self.stage,snap)
        except ValueError as error:
            if self.proven:
                raise
            self.reason = str(error)
            self.candidate = None
            return
        now = float(snap["time"])
        if not isfinite(now):
            raise ValueError("bad simulation clock")
        if self.candidate is None or identity != self.candidate[0]:
            if self.proven:
                raise ValueError("identity changed during confirmation")
            self.candidate = identity,now,snap["snap"]
        elif now-self.candidate[1]>=.8:
            self.proven = True
