"""Real D3D12, same MC scene, no synchronous readbacks during timed windows."""
import json
import time
import psutil
import run_fluid_ripple_live as live

class Lab(live.Trial):
    def competitors(self):
        ours={p.pid for p in self.processes}
        return [(q.pid,q.info["name"]) for q in psutil.process_iter(["name"]) if q.pid not in ours
                and (q.info["name"] or "").lower() in {"unrealeditor.exe","unrealeditor-cmd.exe",
                    "minecraftueviewer-win64-shipping.exe","shadercompileworker.exe","cl.exe","link.exe"}]

    def guard(self):
        super().guard()
        if not getattr(self,"timing",False): return
        if time.monotonic()<self.next_check: return
        self.next_check=time.monotonic()+.55
        other=self.competitors()
        if other:
            with (self.out/"competition.log").open("a") as log:
                log.write(f"{self.timing} {time.monotonic()} {other}\n")

    def cool(self):
        # The safety limit in Trial.guard remains active throughout the run.
        first=self.gpu_rows
        checked=-1
        quiet=0
        def ready():
            nonlocal checked,quiet
            if self.gpu_rows==checked: return False
            checked=self.gpu_rows
            quiet=0 if self.competitors() else quiet+1
            if self.gpu_rows<first+3 or quiet<3: return False
            rows=(self.out/'gpu.csv').read_text().splitlines()[self.gpu_rows-2:self.gpu_rows]
            return len(rows)==2 and max(float(v.split(',')[1]) for v in rows)<58
        self.wait("idle with no other renderer or compiler before timing",ready,600)

    def run_case(self,label,model,count,wet,phase=None,stack=False):
        if count>1: self.cool()
        result=self.out/"result.csv"
        if result.exists(): raise ValueError("stale result")
        self.next_check=0
        self.timing=label if count>1 else None
        before=self.gpu_rows
        clock="" if phase is None else f" {phase:.8f}"
        if stack:clock=" 6 stack"
        live.publish(self.out/"request.txt",f"{model} {wet} {count}"+clock)
        self.wait(label,lambda: result.exists() or (self.out/"failed.txt").exists(),100)
        if not result.exists(): raise ValueError("renderer rejected "+label)
        self.next_check=0
        self.guard()
        self.settle(.12)
        result.rename(self.out/(label+".csv"))
        if count>1:
            (self.out/"completed.csv").rename(self.out/(label+".completed.csv"))
        self.timing=None
        self.intervals[label]=[before,self.gpu_rows]
        (self.out/'intervals.json').write_text(json.dumps(self.intervals,indent=2))
        print(round(time.monotonic()-self.start,2),label,flush=True)

    def exercise(self):
        (self.game/"flow.audit").touch()
        self.intervals={}
        self.settle(4)
        for scene in ('channel','rightOnly','both','side','along','blocked'):
            self.scene(scene)
            self.settle(4)
            wet=55 if scene in ('both','side','along') else 52
            if scene=='both':
                log=(self.out/'ue.log').read_text(encoding='utf8',errors='replace')
                if 'fpsLimit=0 (0=unlimited), vsync=off' not in log or 'UE effective frame limit: 20 ' in log:
                    raise RuntimeError('Minecraft display settings are not uncapped')
                self.run_case("warm",0,120,55)
                if (self.out/'competition.log').exists():
                    (self.out/'competition.log').rename(self.out/'warmup-competition.log')
                for run,order in enumerate(((-1,0,1,2),(1,2,-1,0),(2,1,0,-1))):
                    for attempt in range(5):
                        if (self.out/'competition.log').exists():
                            raise RuntimeError('competition outside controlled block')
                        labels=[f"run{run}-m{m}" for m in order]
                        for label,m in zip(labels,order):
                            self.run_case(label,m,160,wet)
                        log=self.out/'competition.log'
                        if not log.exists(): break
                        # Discard the whole randomized block regardless of timing,
                        # retaining its raw rows, clocks and collision evidence.
                        rejected=self.out/f"discarded-run{run}-attempt{attempt}"
                        rejected.mkdir()
                        log.rename(rejected/log.name)
                        for label in labels:
                            for suffix in ('.csv','.completed.csv'):
                                (self.out/(label+suffix)).rename(rejected/(label+suffix))
                        (rejected/'intervals.json').write_text(json.dumps({k:self.intervals.pop(k) for k in labels}))
                    else: raise RuntimeError("could not isolate timed block")
            for m in (-1,0,1,2):
                label=f"{scene}-m{m}"
                self.run_case(label,m,1,wet)
                if m>=0:
                    (self.out/'field.csv').rename(self.out/(label+'.field.csv'))
                if wet==55:
                    self.settle(1.0)
                    live.request_capture(self.out,label)
                    live.wait_image(self.out/(label+".png"))
                if scene=="along":
                    # One 0.64 Hz material cycle. Do not advance or re-seed
                    # physical time between these phase-locked samples.
                    for k in range(1,9):
                        shot=f"{label}-phase{k}"
                        self.run_case(shot,m,1,wet,6+k/(8*.64))
                        if m>=0:
                            (self.out/'field.csv').rename(self.out/(shot+'.field.csv'))
                        self.settle(.8)
                        live.request_capture(self.out,shot)
                        live.wait_image(self.out/(shot+".png"))
        (self.out/"complete.json").write_text(json.dumps(self.intervals))

if __name__=="__main__":
    args=live.arguments()
    if args.mc_only or args.with_fft: raise ValueError("Requires UE and FFT off")
    args.flow_lab=True
    Lab(args).run()
