import json
import tempfile
import unittest
from argparse import Namespace
from copy import deepcopy
from pathlib import Path

from lod_capture_contract import postflight, ready_reason, required_near_columns


REQUEST = {"NearRd": 4, "Radius": 512, "Density": 100, "MaxVoxel": 16}


def full_band(columns):
    volume = columns * 384
    return {
        "RequiredColumns": columns,
        "FullHeightColumns": columns,
        "FullHeightColumnsAtDetail": columns,
        "RequiredVolume": volume,
        "KnownVolume": volume,
        "KnownVolumeAtDetail": volume,
    }


def native_record():
    record = {prefix + key: value for prefix in ("Requested", "Effective", "Committed")
              for key, value in REQUEST.items()}
    record.update(SchemaVersion=1, FallbackFlags=0, FallbackNames=[], Policy="StrictCaptureMode", bContractSatisfied=True,
                  BlockReason="", WorldEpoch=1, LayoutEpoch=1, VisibleTileCount=16, RunId="test", BuildHash="test",
                  FrameIndex=100, Sequence=1, ContractRevision=1, SettingsRevision=1, RequestedFarSource="DistantHorizons",
                  RequiredNearColumns=required_near_columns(4), RenderedNearColumns=required_near_columns(4),
                  CommittedDensity=0, CommittedMaxVoxel=0, bLayoutLocked=True)
    record["ExternalLod"] = dict(Source="DistantHorizons", CommittedSource="DistantHorizons", StreamError=False,
                                 WorldSerial=1, Epoch=1, CommittedEpoch=1, AppliedRevision=12)
    record["ExternalLod"]["NativeCoverage"] = dict(State="Measured", WorldSerial=1, Epoch=1, AppliedPublication=3,
                                                   Publication=3, PageRevision=12, NearMaskRevision=2, RenderFrame=90,
                                                   RadiusChunks=512, MaxVoxel=16, CircleTo256=full_band(52_706_921),
                                                   CircleBeyond256=full_band(158_121_496))
    return record


class LodCaptureContractTest(unittest.TestCase):
    def test_native_receipt_and_builtin_quality(self):
        record = native_record()
        self.assertIsNone(ready_reason(record, REQUEST, locked=True))
        record.pop("ExternalLod")
        self.assertIn("Missing native", ready_reason(record, REQUEST))
        record["RequestedFarSource"] = "Builtin"
        self.assertIn("CommittedDensity", ready_reason(record, REQUEST))
        record.update(CommittedDensity=100, CommittedMaxVoxel=16)
        self.assertIsNone(ready_reason(record, REQUEST))

    def test_native_holes_coarse_columns_and_stale_receipt_are_rejected(self):
        for column_stat, reason in (("FullHeightColumns", "full-height"),
                                    ("FullHeightColumnsAtDetail", "voxel size"),
                                    ("RequiredColumns", "column domain")):
            with self.subTest(column_stat=column_stat):
                record = native_record()
                record["ExternalLod"]["NativeCoverage"]["CircleBeyond256"][column_stat] -= 1
                self.assertIn(reason, ready_reason(record, REQUEST))
        record = native_record()
        record["ExternalLod"]["NativeCoverage"]["PageRevision"] -= 1
        self.assertIn("render-thread receipt", ready_reason(record, REQUEST))

    def test_capture_rejects_new_valid_publication_mid_take(self):
        begin = native_record()
        begin.update(Event="CaptureBegin", CaptureId="test")
        frame = deepcopy(begin)
        frame.update(Event="CaptureFrame", Sequence=2, FrameIndex=101, ShotFrame=0)
        end = deepcopy(begin)
        end.update(Event="CaptureEnd", CaptureResult="VALID", Sequence=3, FrameIndex=102)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "lod_telemetry.jsonl"
            args = Namespace(ticket=None, run_id=None, telemetry=path, end_sequence=None, capture_id="test",
                             expected_frames=1)
            path.write_text("\n".join(map(json.dumps, (begin, frame, end))), encoding="utf-8")
            self.assertEqual(postflight(args)["result"], "VALID")
            frame["ExternalLod"]["NativeCoverage"].update(AppliedPublication=4, Publication=4)
            self.assertIsNone(ready_reason(frame, REQUEST))
            path.write_text("\n".join(map(json.dumps, (begin, frame, end))), encoding="utf-8")
            self.assertIn("publication or near mask changed", postflight(args)["reason"])


if __name__ == "__main__":
    unittest.main()
