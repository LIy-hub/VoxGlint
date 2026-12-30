"""F4.8 live new-world lifecycle replay. Requires merged F4.5, F4.6, F4.8 and the 05 audit patch."""
import argparse
import json
import os
import math
from pathlib import Path
import subprocess
import sys
import time
from zipfile import ZipFile

import fluid_lease_stress_checks as audit
import fluid_lease_world as worlds
import run_fluid_lease as lease


def write(path, data):
    temp = path.with_suffix(".partial")
    temp.write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf8")
    temp.replace(path)


def run():
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    if "--help" in sys.argv or "-h" in sys.argv:
        print(__doc__, "\n  --stress-rounds N   Number of new-world transitions (1..20, default 20).")
        import run_fluid_ripple_live as help_driver
        help_driver.arguments()
        return
    parser.add_argument("--stress-rounds", type=int, default=20, choices=range(1,21))
    options, sys.argv[1:] = parser.parse_known_args()
    import psutil
    import run_fluid_ripple_live as live
    import run_fluid_falls as falls

    class Stress(falls.Falls):
        def mark(self):
            return (self.out / "ue.log").stat().st_size

        def log(self, mark):
            with (self.out / "ue.log").open("rb") as f:
                f.seek(mark)
                raw = f.read()
            return raw[:raw.rfind(b"\n")+1].decode("utf8", errors="replace")

        def scene(self, name):
            done = self.game / (name + ".done")
            if done.exists():
                raise RuntimeError(f"stale acknowledgement {done}")
            super().scene(name)
            done.rename(self.session / done.name)

        def probe(self, label, source="main", strength=0, frames=3, drop=False):
            # Guard the screenshot wait as well as the UE readback. Each label is
            # fresh across all clients sharing one BridgeRippleProbe directory.
            label = self.session.name + "_" + label
            x, y, z = live.POINTS[source]
            commands = [f"{label} {x} {y} {z} {strength} {frames}"]
            commands += [f"{k} {a} {b} {c}" for k,(a,b,c) in live.POINTS.items()]
            request = self.out / "wave-request.txt"
            live.publish(request, "\n".join(commands)+"\n")
            if drop:
                self.wait("passive probe armed", lambda: not request.exists())
                self.scene("drop")
                self.settle(.65)
            if strength or drop:
                if not drop:
                    self.settle(.38)
                live.publish(self.out / "capture-request.txt", label)
            path = self.out / (label + ".json")
            self.wait(label, lambda: path.exists() and path.read_bytes().rstrip().endswith(b"}"))
            data = json.loads(path.read_text(encoding="utf-8-sig"))
            if data["fft"] or data["frames"] != frames or data["samples"].keys() != live.POINTS.keys():
                raise ValueError(f"wrong FFT, sample count or probe set in {path}")
            if any(not math.isfinite(v["peak"]) or v["peak"] < 0 for v in data["samples"].values()):
                raise ValueError(f"invalid peak in {path}")
            if strength or drop:
                image = self.out / (label+".png")
                def ready():
                    try:
                        with image.open("rb") as f:
                            f.seek(-8, 2)
                            return f.read() == b"IEND\xaeB\x60\x82"
                    except OSError:
                        return False
                self.wait("complete image " + label, ready, 25)
            return data

        def connect(self, cmd, save):
            self.session = self.out / save.name
            self.session.mkdir()
            self.origin = self.mark()
            mc = list(cmd)
            mc[mc.index("--quickPlaySingleplayer")+1] = save.name
            log = self.session / "client.log"
            with log.open("wb") as output:
                self.client = subprocess.Popen(mc, cwd=self.game, stdout=output, stderr=subprocess.STDOUT,
                                               creationflags=subprocess.CREATE_NO_WINDOW)
            self.processes.append(self.client)
            self.scene("start")
            self.wait("shared mappings", lambda: "both shared mappings ready" in
                      log.read_text(encoding="utf8", errors="replace") and
                      "Minecraft bridge connected." in self.log(self.origin))
            start = self.mark()
            self.wait("empty flat world at pond coordinates", lambda: audit.idle(audit.rows(self.log(start))))
            self.settle(1.5)
            if not audit.idle(audit.rows(self.log(start))):
                raise ValueError("empty world did not remain idle")
            build = self.mark()
            self.scene("build")
            self.ready("Entrance", quiet=True)
            if any(r["kind"] in ("RT", "Clear") or r.get("state") == "live"
                   for r in audit.rows(self.log(build))):
                raise ValueError("unrequested dispatch before the first input in a new world")
            start = self.mark()
            initial = self.probe("first", "main", strength=4, frames=1)
            live.check_wave(initial, False, ("main",), ("right","east","upper","roof","honey","border","nectar"))
            lag = audit.first(audit.rows(self.log(start)))
            return start, dict(world=save.name, client_pid=self.client.pid, viewer_pid=self.viewer.pid,
                               first_us=lag, first_peak=initial["samples"]["main"]["peak"])

        def disconnect(self, save, before):
            stamp = self.mark()
            live.publish(self.game / "scene.request", "quit")
            self.processes.remove(self.client)
            try:
                self.wait("orderly client shutdown", lambda: self.client.poll() is not None, 90)
            finally:
                if self.client.poll() is None:
                    self.processes.append(self.client)
            if self.client.returncode:
                raise RuntimeError(f"client exited with {self.client.returncode}")
            self.wait("GT/RT release after disconnect", lambda: audit.disconnected(self.log(stamp)))
            sample = self.gpu_rows
            self.wait("post-disconnect telemetry", lambda: self.gpu_rows >= sample+2)
            rows = (self.out / "gpu.csv").read_text().split("\n")[sample:-1]
            self.after_disconnect = dict(gpu_csv_lines=[sample+1,self.gpu_rows],
                adapter_used_mib=[int(line.split(",")[4]) for line in rows],
                viewer_rss=psutil.Process(self.viewer.pid).memory_info().rss)
            if not audit.disconnected(self.log(stamp)):
                raise ValueError("lost disconnect acknowledgement")
            saved = worlds.confirm(save, before)
            session = audit.rows(self.log(self.origin))
            write(self.session / "leases.json", session)
            write(self.session / "world.json", dict(before=before, after=saved, monitor=self.after_disconnect))
            return session

        def exercise_round(self, start):
            self.wait("energy decay, three quiet checks, sleep and free",
                      lambda: lease.drained(audit.rows(self.log(start))), 120)
            self.settle(1.1)
            resting = audit.rows(self.log(start))
            if not lease.drained(resting):
                raise ValueError("quiet interval resumed dispatching")
            audit.returns(resting)
            self.ready("Rested", quiet=True)
            start = self.mark()
            both = self.probe("pair", frames=90, drop=True)
            live.check_wave(both, False, ("main","right"), ("gate","upper","roof","honey","border","nectar"))
            lag = audit.paired(self.log(start))
            stage = "fallsW8H8"
            self.scene(stage)
            blocks = self.game / (stage + ".falls-blocks")
            blocks.rename(self.session / blocks.name)
            camera = list(map(float,(self.session / blocks.name).read_bytes().splitlines()[0].split()[1:]))
            first, ids = self.stable(stage,camera)
            start = self.mark()
            wave = self.passive(stage)
            # Hold well past the legacy 5.5 s activity window, including the same IDs.
            deadline = time.monotonic() + 60
            while True:
                self.settle(1)
                final, next_ids = self.stable(stage,camera)
                if ids != next_ids or final["scene"] != first["scene"]:
                    raise ValueError("continuous waterfall identity changed")
                if float(final["time"]) - float(first["time"]) >= 6.5:
                    break
                if time.monotonic() > deadline:
                    raise TimeoutError("waterfall clock stopped")
            audit.wide(self.log(start))
            write(self.session / "waterfall.json", dict(start=first,end=final,waves=wave))
            start = self.mark()
            self.scene("away")
            def unloaded():
                data = audit.rows(self.log(start))
                return lease.released(data) and audit.idle(data, away=True)
            self.wait("origin chunks, falls, flow and P3 unloaded", unloaded, 100)
            self.settle(1.1)
            if not unloaded():
                raise ValueError("unexpected activity in unloaded world")
            audit.returns(audit.rows(self.log(start)))
            return dict(pair_us=lag, left=both["samples"]["main"]["peak"], right=both["samples"]["right"]["peak"])

        def series(self, mc, saves):
            results = []
            start, entrance = self.connect(mc, saves[0][0])
            for index in range(options.stress_rounds):
                pair = self.exercise_round(start)
                data = self.disconnect(*saves[index])
                stats = audit.summary(data)
                stats["after_disconnect"] = self.after_disconnect
                if results and (stats["size"],stats["layers"]) != (results[0]["size"],results[0]["layers"]):
                    raise ValueError("quality tier or lease shape changed between runs")
                start, reentry = self.connect(mc, saves[index+1][0])
                if entrance["viewer_pid"] != reentry["viewer_pid"] or entrance["world"] == reentry["world"]:
                    raise ValueError("viewer restart or old save reused")
                results.append(dict(entrance=entrance, reentry=reentry, **pair, **stats))
                write(self.out / "stress-progress.json", results)
                print(f"verified {index+1}/{options.stress_rounds} new-world transitions",flush=True)
                entrance = reentry
            # Disconnect once more with a live impulse, rather than relying on the far camera to free it.
            audit.returns(self.disconnect(*saves[-1]))
            self.guard()
            write(self.out / "stress-verified.json", dict(rounds=results, full=len(results)==20,
                  mode="fresh flat worlds, new client JVMs, persistent UE process",
                  max_logical_bytes=lease.MAX_BYTES, physical_memory_test=False))

        def run(self):
            if self.out.exists():
                raise FileExistsError("use a new output path")
            mc = live.prepare(self.args)
            with ZipFile(self.game / "mods/rippleqa.jar") as fixture:
                if "fluidqa/FluidFallsScenes.class" not in fixture.namelist():
                    raise RuntimeError("Trial.prepare must package extra_probe=FluidFallsScenes")
            saves = []
            for i in range(options.stress_rounds+1):
                save = self.game / f"saves/Lease{i:02d}"
                saves.append((save, worlds.create(self.args.save, save, 482026120000+i)))
            write(self.out / "new-worlds.json", [before for _,before in saves])
            if any((p.info["name"] or "").lower() in {"unrealeditor.exe","unrealeditor-cmd.exe",
                    "minecraftueviewer-win64-shipping.exe"} for p in psutil.process_iter(["name"])):
                raise RuntimeError("another renderer is running")
            if any(s.status == psutil.CONN_LISTEN and s.laddr.port == self.args.port
                   for s in psutil.net_connections(kind="tcp")):
                raise RuntimeError("bridge port in use")
            self.start = self.last_reading = time.monotonic()
            try:
                with (self.out / "gpu.csv").open("wb") as output:
                    self.processes.append(subprocess.Popen(
                        ["nvidia-smi", "--query-gpu=timestamp,temperature.gpu,power.draw,utilization.gpu,memory.used",
                         "--format=csv,noheader,nounits", "-l", "1"], stdout=output,
                        creationflags=subprocess.CREATE_NO_WINDOW))
                self.wait("starting GPU telemetry", lambda: self.gpu_rows > 0)
                self.launch_viewer(mc)
                self.viewer = self.processes[-1]
                command = " ".join(map(str,self.viewer.args))
                for flag in ("-BridgeFallsAudit", "-BridgeFluidLeaseAudit", "-BridgeWaterP3Trace",
                             "-FORCELOGFLUSH", "mc.Fluid.Falls 1", "mc.Fluid.Leases 1", "mc.Water.FoamTransport 3"):
                    if flag not in command:
                        raise RuntimeError(f"Trial.launch_viewer did not set {flag}")
                self.series(mc, saves)
            except BaseException as exc:
                write(self.out / "stress-failure.json",dict(session=getattr(self,"session",self.out).name,
                      error=repr(exc), elapsed=time.monotonic()-self.start))
                raise
            finally:
                for process in reversed(self.processes):
                    if process.poll() is None:
                        process.terminate()
                        process.wait(timeout=30)

    args = live.arguments()
    if os.name != "nt" or args.mc_only or args.with_fft:
        raise ValueError("requires isolated Windows UE viewer and Fabric 1.20.1 without FFT")
    args.extra_probe = "FluidFallsScenes"
    args.falls_audit = args.lease_audit = args.natural = args.flow_map = args.transport = True
    args.stress_rounds = options.stress_rounds
    Stress(args).run()


if __name__ == "__main__":
    run()
