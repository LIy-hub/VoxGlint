"""R09 live Minecraft dynamic outlets. Does not force a ripple or synthesize water-column packets."""
import csv
import json
from pathlib import Path
import time

import fluid_falls_dynamic_checks as check
import run_fluid_falls as falls
import run_fluid_ripple_live as live


def write(path, value):
    tmp = path.with_suffix(".partial")
    tmp.write_text(json.dumps(value,indent=2),encoding="utf8")
    tmp.replace(path)


def now():
    return time.time_ns()//1_000_000


class Replay(live.Trial):
    def launch_viewer(self, mc):
        # Trial.prepare created a new game directory and the copied Ripples save.
        if ((self.game/"saves/Ripples").resolve() != self.out.resolve()/"game/saves/Ripples" or
                Path(mc[mc.index("--gameDir")+1]).resolve()!=self.game.resolve() or
                mc[mc.index("--quickPlaySingleplayer")+1]!="Ripples" or
                "-Dfluidqa.extraProbe=FluidFallsScenes" not in mc):
            raise ValueError("R09 must use a separate QA save and opted-in fixture")
        (self.game/"r09.local").touch(exist_ok=False)
        super().launch_viewer(mc)

    def observe(self, row, acknowledged):
        with (self.out/"ue.log").open("rb") as log:
            log.seek(self.offset)
            chunk = log.read()
            self.offset = log.tell()
        for snap in self.stream.feed(chunk):
            stamp = now()
            if self.last_number and int(snap["snap"])!=self.last_number+1:
                raise ValueError("missing or non-monotonic fall snapshot counter")
            self.last_number = int(snap["snap"])
            sample = dict(host_ms=stamp, after_ack=acknowledged, snapshot=snap)
            with (self.out/"r09-ue.jsonl").open("a",encoding="utf8") as output:
                output.write(json.dumps(dict(stage=row.stage,**sample))+"\n")
            self.frames.append(sample)
            row.feed(snap,acknowledged)

    def command(self, row, hold=False):
        name = check.PREFIX+row.stage+("Hold" if hold else "")
        done = self.game/(name+".done")
        request = self.game/"scene.request"
        if done.exists() or request.exists():
            raise RuntimeError("stale or concurrent scene request")
        sent = now()
        live.publish(request,name)
        def finished():
            # Conservatively count snapshots observed before reading the marker as in flight.
            self.observe(row,hold)
            return done.exists()
        self.wait(name,finished,100)
        ack = now()
        batch = (self.game/(name+".commands")).read_text(encoding="utf8").splitlines()
        check.commands(row.stage,batch,hold)
        raw = (self.game/(name+".r09")).read_text(encoding="ascii")
        data = check.parse(raw)
        write(self.out/(name+".json"),dict(sent_ms=sent,ack_ms=ack,commands=batch,samples=data))
        return data, sent, ack

    def stage(self, tag, previous, retired, scene):
        witness = check.Witness(tag,retired,scene)
        self.frames = []
        data,sent,ack = self.command(witness)
        physical = check.transition(tag,data)
        def confirmed():
            self.observe(witness,True)
            return witness.proven
        try:
            self.wait("confirmed UE endpoint "+tag,confirmed,45)
        except TimeoutError as error:
            raise ValueError(f"{tag}: {witness.reason}") from error
        identity,_,start = witness.candidate
        if identity is not None and identity==previous:
            raise ValueError(f"{tag}: different outlet or height reused a source ID")
        p3_start = self.offset
        first_bracket = len(self.frames)-1
        held,_,end = self.command(witness,True)
        before = self.last_number
        check.terminal(tag,held,held=True)
        if check.state(held[-1])!=check.state(data[-1]):
            raise ValueError("MC endpoint changed while the viewer settled")
        self.wait("additional stable snapshot",lambda: confirmed() and self.last_number>before,10)
        with (self.out/"ue.log").open("rb") as log:
            log.seek(p3_start)
            trace = log.read(self.offset-p3_start).decode("utf8",errors="replace")
        injections = check.p3(tag,trace,[s["snapshot"] for s in self.frames[first_bracket:]])
        if previous is not None:
            retired.add(previous)
        observed = [dict(snap=f["snapshot"]["snap"],host_ms=f["host_ms"],after_ack=f["after_ack"],
                         time=f["snapshot"]["time"],rev=f["snapshot"]["rev"],
                         ids=[int(e["id"]) for e in check.contacts(f["snapshot"])])
                    for f in self.frames]
        matching = next(r for r in observed if r["snap"]==start)
        first = next((r for r in observed if identity in r["ids"]),None) if identity else None
        gone = next((r for r in observed if previous not in r["ids"]),None) if previous else None
        self.timeline(tag,data,held,observed)
        return dict(scene=witness.session,stage=tag,id=identity,old=previous,request_ms=sent,ack_ms=ack,
                    hold_ack_ms=end,mc=physical,first_seen=first,first_absent=gone,p3=injections,
                    stable_after_ack=matching,timeline=observed)

    def timeline(self, tag, data, held, observed):
        # Host observation time is for side-by-side review only. Neither clock
        # is the terrain commit time, and simultaneous samples are unordered.
        path = self.out/"r09-timeline.csv"
        rows = []
        for name,trace in (("MC",data),("MC-hold",held)):
            for r in trace:
                rows.append((r["ms"],tag,name,r["tick"],r["world"],r["A"],r["B"],r["C"],
                             r["gate"],r["bank"],r["pool"],r["fuse"],"","",""))
        for r in observed:
            rows.append((r["host_ms"],tag,"UE-log","","","","","","","","","",
                         r["snap"],r["rev"],"|".join(map(str,r["ids"]))))
        with path.open("a",newline="",encoding="utf8") as f:
            writer = csv.writer(f)
            if not f.tell():
                writer.writerow("host_ms stage source tick world A B C gate bank pool fuse snap rev ids".split())
            writer.writerows(sorted(rows,key=lambda r:r[0]))

    def exercise(self):
        self.wait("shared mappings",lambda: "both shared mappings ready" in
                  (self.out/"mc.log").read_text(encoding="utf8",errors="replace"))
        self.offset = (self.out/"ue.log").stat().st_size
        self.last_number = 0
        self.stream = falls.Stream()
        result,retired = [],set()
        previous = scene = None
        for tag in check.STAGES:
            try:
                record = self.stage(tag,previous,retired,scene)
            except Exception as error:
                write(self.out/"r09-failure.json",dict(stage=tag,error=repr(error),host_ms=now()))
                raise
            previous,scene = record["id"],record["scene"]
            result.append(record)
            write(self.out/"r09-progress.json",result)
            print(f"{tag}: MC verified and stable UE id={previous}",flush=True)
        log = (self.out/"ue.log").read_text(encoding="utf8",errors="replace")
        if any(s in log for s in ("Fatal error:","Assertion failed:","Failed to compile Material",
                                   "Ensure condition failed:","Rejected invalid Minecraft")):
            raise RuntimeError("viewer errors")
        write(self.out/"r09-structure.json",dict(stages=result,retired=sorted(retired),
              client_and_contact_checks=True,isolated_counts=all(r["p3"]["isolated"] for r in result),
              exact_commit_latency=False,packet_reorder_replay=False,
              wave_history_or_visual_acceptance=False))


if __name__=="__main__":
    args = live.arguments()
    if args.mc_only or args.natural or args.with_fft or args.output.exists():
        raise ValueError("new output directory, offscreen viewer, no FFT or item probe")
    args.extra_probe = "FluidFallsScenes"
    args.falls_audit = True
    args.natural = True  # Enables -BridgeWaterP3Trace. Replay overrides exercise() and never summons items.
    Replay(args).run()
