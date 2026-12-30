"""Live Flow preflight. Record independent fixtures before evaluating any threshold."""
import json
import run_fluid_ripple_live as ripple

class FlowTrial(ripple.Trial):
    def change(self, stage, delay=1.4):
        self.scene(stage)
        self.settle(delay)
        with (self.out / "stages.txt").open("a") as log:
            log.write(f"{stage} {(self.out/'ue.log').stat().st_size}\n")

    def exercise(self):
        (self.game/"flow.audit").touch()
        self.settle(4)
        self.ready("Initial", quiet=True)
        ripple.POINTS.update(focus=(6.5,151.875,0.5), lip=(4.5,152.7,-4.5),
            top=(2.5,152.875,-4.5), toe=(5.5,151.65,-4.5), base=(6.5,151.55,-4.5),
            rim=(-8.5,152.875,0.5))
        for stage in ("cap","raise","lowerHoney","open","swap","restore","seal","reopen","reload"):
            self.change(stage, 6 if stage=="reload" else 1.6)
            for attempt in range(30):
                ready=self.probe(f"ready{stage}{attempt}")["samples"]
                expected=2 if stage=="swap" else 1 if stage in ("open","restore","reopen","reload") else 0
                if (ready["west"]["group"]==ready["main"]["group"]==ready["right"]["group"]==1 and
                        ready["gate"]["group"]==expected and ready["upper"]["group"]==1 and
                        ready["rim" if stage=="raise" else "border"]["group"]==2):
                    break
                self.settle(.4)
            else:
                raise ValueError("Unmatched grid and terrain after "+stage)
            self.probe(stage, "west" if stage in ("cap","raise","lowerHoney") else "main",4,48)
        self.change("drain",4)
        self.change("walk",2)
        self.change("out1",8)
        self.probe("outside","focus",4,12)
        # The camera moves while the same GPU wave is alive. No reseeding between cuts.
        for i,start in enumerate(("in","out")):
            label="move"+str(i)
            lines=[f"{label} 6.5 151.875 0.5 4 90"]
            lines.extend(f"{k} {x} {y} {z}" for k,(x,y,z) in ripple.POINTS.items())
            request=self.out/"wave-request.txt"
            ripple.publish(request,"\n".join(lines)+"\n")
            self.wait("armed",lambda:not request.exists())
            self.settle(.36)
            self.change(start+str(i+2),.2)
            self.wait(label,lambda:(self.out/(label+".json")).exists())
        self.change("back",3)
        self.change("step",4)
        for name,src in (("down","top"),("up","base")):
            self.probe(name,src,4,80)
        for stage in ("stepTop","stepBase"):
            if stage=="stepBase":
                self.change("clearDrop",.5)
            self.settle(6.5)
            self.probe("quiet"+stage,frames=5)
            self.change(stage,.2)
            self.probe(stage,frames=60)
        (self.out/"recorded.json").write_text(json.dumps(ripple.POINTS))

if __name__=="__main__":
    args=ripple.arguments()
    args.flow_audit=True
    args.natural=True
    if args.mc_only or args.with_fft:
        raise ValueError("This fixture needs D3D12 with FFT off")
    FlowTrial(args).run()
