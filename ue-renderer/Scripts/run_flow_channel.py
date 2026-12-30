"""Capture the same game state with original, flow-only and flow+gradient modes."""
import json
import run_fluid_ripple_live as live


class Channels(live.Trial):
    def exercise(self):
        (self.game / "flow.audit").touch()
        self.settle(4)
        live.POINTS.clear()
        live.POINTS.update(source=(-2.5,151.875,.5),branch=(-1.5,151.7,.5),
                           left=(-.5,151.6,-.5),right=(-.5,151.6,1.5),
                           join=(.5,151.35,.5),lip=(1.5,151.2,.5),
                           still=(-4.5,151.875,-2.5),shoal=(-6.5,151.875,5.5))

        def capture(name):
            live.request_capture(self.out,name)
            live.wait_image(self.out/(name+".png"))

        for stage in ("channel","rightOnly","both","side","along","blocked"):
            self.scene(stage)
            self.settle(2.5)
            for attempt in range(25):
                state = self.probe(stage+str(attempt),source="source")["samples"]
                wet = {"source","branch","join","lip","still","shoal"}
                if stage!="rightOnly":
                    wet.add("left")
                if stage not in ("channel","blocked"):
                    wet.add("right")
                if all((s["group"]==1)==(name in wet) for name,s in state.items()):
                    break
                self.settle(.4)
            else:
                raise RuntimeError(f"incomplete channel {stage}: {state}")
            self.probe(stage,source="source")
            if stage in ("both","side","along"):
                for mode in ("original","velocity","gradient"):
                    # Label must be unique on disk, while the mode selector is fixed.
                    old=self.out/(mode+".json")
                    if old.exists():
                        raise RuntimeError("stale probe result")
                    self.probe(mode,source="source")
                    old.rename(self.out/(stage+"-"+mode+".json"))
                    self.settle(2)
                    capture(stage+"-"+mode)
            else:
                capture(stage)
        (self.out/"recorded.json").write_text(json.dumps(live.POINTS))


if __name__=="__main__":
    args=live.arguments()
    if args.mc_only or args.with_fft:
        raise ValueError("requires the D3D12 viewer with FFT disabled")
    args.flow_map=args.flow_audit=True
    Channels(args).run()
