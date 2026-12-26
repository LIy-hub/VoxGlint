import json
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile

from interaction_latency import Event, analyze, distribution, read_pair


class InteractionTests(unittest.TestCase):
    def setUp(self):
        self.clock = dict(requestId=3, session="18446744073709551610", start=105, end=198, frequency=1000)
        self.summary = dict(status=0, requestId=3, timingDropped=0, invalidClocks=0)
        self.fabric = dict(self.clock, start=100, end=200, events=[], foregroundFrames=9, otherFrames=0,
                           timingDropped=0, invalidClocks=0, earlyEdit=True)
        self.rows = []

    def mc(self, name, key, at, detail=0, scene=4):
        self.fabric["events"].append(dict(scene=scene, stage=name, key=str(key), detail=str(detail),
                                           counter=at, value=0))

    def ue(self, name, key, at, detail=0, scene=4):
        self.rows.append(Event(scene, name, key, detail, at))

    def result(self):
        return analyze(self.fabric, self.clock, self.summary, self.rows)

    def test_raw_samples_and_ue_dispatch_are_independent_of_client_flag(self):
        self.fabric["earlyEdit"] = False
        for key, token, early in ((1, 42, 0), (2, 43, 1)):
            self.mc("editDirty", key, 110)
            self.mc("editDescriptorQueued", key, 122, token)
            self.ue("editDecodeDispatched", token, 124, early)
            self.ue("editSubmit", token, 150 + key)
        self.assertNotIn("samplesMs", self.result())
        report = analyze(self.fabric, self.clock, self.summary, self.rows, include_samples=True)
        self.assertEqual(report["samplesMs"]["edit.dirtyToSubmit"], [41, 42])
        self.assertEqual(report["outcomes"]["edit.earlyDecode"], 1)
        self.assertEqual(report["outcomes"]["edit.regularDecode"], 1)

    def test_join_and_multisection(self):
        self.mc("editMutation", 1, 110)
        for version, token, completed in ((2, 11, 160), (3, 12, 181)):
            self.mc("editMember", 1, 113, version)
            self.mc("editDirty", version, 112)
            self.mc("editCompileStart", version, 113, 1)
            self.mc("editCompileObsolete", version, 114, 1)
            self.mc("editCompileEarly", version, 116, 2)
            self.mc("editCompileStart", version, 117, 2)
            self.mc("editCompileEnd", version, 126, 2)
            self.mc("editCompileCollected", version, 128, 2)
            self.mc("editShmPublished", token, 129)
            self.mc("editDescriptorQueued", version, 131, token)
            self.mc("editDescriptorSent", token, 132)
            self.ue("editDescriptor", token, 133)
            self.ue("editSubmit", token, completed)
            self.ue("editRenderApplied", token, completed + 1)
        metrics = self.result()["metricsMs"]
        self.assertEqual(metrics["mutation.multipleToLastSubmit"]["p95"], 71)
        self.assertEqual(metrics["edit.collectWait"]["p95"], 2)
        self.assertEqual(metrics["edit.compile"]["p95"], 9)
        self.assertEqual(metrics["edit.dirtyToRenderThread"]["max"], 70)
        self.assertEqual(metrics["edit.dirtyToSubmit"]["samples"], 2)

    def test_do_not_hide_cancelled_or_light_only(self):
        self.mc("editMutation", 1, 110)
        self.mc("editMember", 1, 111, 2)
        self.mc("editDirty", 2, 111)
        self.mc("editSuperseded", 2, 112, 3)
        self.mc("lightDirty", 5, 115)
        self.mc("editDescriptorQueued", 5, 116, 4)
        self.ue("editSubmit", 4, 120)
        data = self.result()
        self.assertEqual(data["outcomes"]["edit.editSuperseded"], 1)
        self.assertEqual(data["outcomes"]["mutation.partialOrSuperseded"], 1)
        self.assertNotIn("edit.dirtyToSubmit", data["metricsMs"])
        self.assertEqual(data["metricsMs"]["light.dirtyToSubmit"]["p95"], 5)

    def test_missing_and_ambiguous(self):
        self.mc("editDirty", 1, 121)
        self.mc("editDescriptorQueued", 1, 125, 77)
        self.ue("editSubmit", 77, 135, scene=5)
        self.assertEqual(self.result()["outcomes"]["edit.notSubmitted"], 1)
        self.ue("editSubmit", 77, 135)
        self.ue("editSubmit", 77, 138)
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            self.result()

    def test_clocks_and_mismatched_sessions(self):
        for field, value in (("frequency", 10), ("requestId", 2), ("session", "1"), ("start", 205)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                analyze(self.fabric, {**self.clock, field: value}, self.summary, [])
        for field in ("timingDropped", "invalidClocks", "status"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                analyze(self.fabric, self.clock, {**self.summary, field: 1}, [])
        self.mc("hudCpuContent", 1, 140, 22)
        self.ue("hudCpuComposite", 1, 133, 22)
        with self.assertRaisesRegex(ValueError, "negative"):
            self.result()

    def test_hud_dynamic_and_look(self):
        self.fabric["otherFrames"] = 1
        self.mc("hudGpuContent", 17, 103, 8)
        self.mc("hudGpuContent", 18, 107, 9)
        self.ue("hudGpuComposite", 18, 111, 10)
        self.ue("hudGpuComposite", 18, 113, 9)
        self.ue("lookInputLocal", 3, 125, 6)
        self.ue("lookLocalAdopt", 3, 127, 6)
        self.ue("lookAck", 3, 128, 5)
        self.ue("lookAck", 3, 145, 6)
        self.mc("worldBatchQueued", 110, 112)
        self.ue("worldApplied", 110, 114)
        data = self.result()
        self.assertFalse(data["managedForegroundOnly"])
        self.assertEqual(data["outcomes"]["mc.outsideOverlap"], 1)
        for name, want in (("look.localToCamera", 2), ("look.localToAck", 20),
                           ("world.sampleToApply", 4), ("hudGpu.contentToComposite", 6)):
            self.assertEqual(data["metricsMs"][name]["p95"], want)
        self.mc("hudGpuContent", 18, 111, 9)
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            self.result()

    def test_cancel_and_partial_batch_are_not_successes(self):
        self.mc("hudHandlerBegin", 1, 108, 8)
        self.mc("hudHandlerEnd", 1, 112, 8)
        self.ue("lookInputLocal", 5, 126, 10)
        self.ue("lookLocalCancelled", 5, 137, 10)
        self.rows.append(Event(4, "editBatchCommit", 42, 3, 141, 2))
        result = self.result()
        self.assertEqual(result["metricsMs"]["hud.mcDispatch"]["p95"], 4)
        self.assertEqual(result["outcomes"]["group.partial"], 1)
        self.assertEqual(result["outcomes"]["look.localCancelled"], 1)
        self.assertNotIn("look.localToCamera", result["metricsMs"])
        self.ue("lookLocalAdopt", 5, 138, 10)
        with self.assertRaisesRegex(ValueError, "adopted and cancelled"):
            self.result()

    def test_full_archive(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            with ZipFile(root / "test.zip", "w") as out:
                out.writestr("ue-summary.json", json.dumps(dict(state="complete", requestId=3)))
                out.writestr("bridge-latency.json", json.dumps(self.fabric))
            (root / "summary.json").write_text(json.dumps(self.summary))
            (root / "bridge-clock.json").write_text(json.dumps(self.clock))
            (root / "bridge-timing.csv").write_text(
                "GameFrame,Scene,Stage,Sequence,Milliseconds,Counter,Detail\n1,2,bridgeTick,1,0.0001,111,0\n")
            self.assertEqual(read_pair(root / "test.zip", root)["metricsMs"], {})
        self.assertEqual(distribution([9, 1, 2, 3])["p95"], 9)
        self.assertEqual(distribution([]), {"samples": 0})


if __name__ == "__main__":
    unittest.main()
