"""Source-bound portable checks for the P2 precipitation-column migration.

These do not compile Unreal or claim native behavior; the UE Automation tests
exercise the actual C++ owner when the source engine is available.
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
PRIVATE = ROOT / "ue-renderer/Source/MinecraftUEViewer/Private"


def read(name):
    return (PRIVATE / name).read_text(encoding="utf-8")


def function(text, signature):
    tail = text.split(signature, 1)[1]
    start = tail.index("{")
    depth = 1
    for i in range(start+1, len(tail)):
        depth += (tail[i] == "{") - (tail[i] == "}")
        if depth == 0:
            return tail[start+1:i]
    raise AssertionError("missing function end")


class PrecipitationColumnsContract(unittest.TestCase):
    def setUp(self):
        self.env = read("BridgeEnvironment.cpp")
        self.viewer = read("BridgeViewer.h")
        self.owner = read("BridgePrecipitationColumns.h")
        self.impl = read("BridgePrecipitationColumns.cpp")
        self.weather = read("MinecraftWeatherSubsystem.cpp")

    def test_single_private_container(self):
        self.assertNotIn("ChunkPrecipData", self.env + self.viewer + self.weather)
        self.assertEqual(self.viewer.count("FBridgePrecipitationColumns PrecipitationColumns;"), 1)
        self.assertNotIn("TMap<FIntPoint, TArray<uint16>>", self.viewer)
        self.assertRegex(self.owner, r"private:\s*TMap<FIntPoint, TArray<uint16>> Chunks;")
        self.assertNotIn('#include "BridgeViewer.h"', self.owner + self.impl)
        self.assertNotIn("ABridgeViewer", self.owner + self.impl)
        self.assertNotIn("UObject", self.owner.replace("No Viewer, UObject,", ""))

    def test_ingestion_guard_and_side_effect_order(self):
        body = function(self.env, "bool ABridgeViewer::ApplyChunkPrecipitation(")
        events = ["if (Size != ChunkPrecipitationBytes)", "Reader.U32()", "Reader.I32()", "Reader.I32()",
                  "if (Scene != SceneState.Serial() || Height == 0)", "return true;", "if (ChunkX < -MaxChunkCoordinate",
                  "PrecipitationColumns.ReplaceChunk(Chunk, Height", "return Reader.U16();",
                  "Wetness.ReplaceChunk(Chunk, Cells);",
                  "PrecipGrid.MarkDirty();", "if (LightingLod) LightingLod->RoofChanged();"]
        pos = 0
        for event in events:
            pos = body.index(event, pos) + len(event)
        self.assertEqual(body.count("Reader.U16()"), 1)
        self.assertRegex(self.owner, r"Cells.SetNumUninitialized\(256\);\s*for \(int32 I = 0; I < 256; \+\+I\)")
        self.assertIn("BridgeWire::IsKnownPrecipColumn(Cell, WorldHeight) ? Cell : 0", self.owner)

    def test_drop_and_reset_keep_order(self):
        drop = function(self.env, "void ABridgeViewer::DropPrecipitationChunk(")
        positions = [drop.index(s) for s in ("Wetness.DropChunk(Chunk)", "PrecipitationColumns.DropChunk(Chunk)",
                    "LightingLod->RoofChanged()", "PrecipitationColumns.IsEmpty()", "PrecipGrid.Invalidate(Wetness)", "PrecipGrid.MarkDirty()")]
        self.assertEqual(positions, sorted(positions))
        reset = function(self.env, "void ABridgeViewer::ResetEnvironment(")
        positions = [reset.index(s) for s in ("PrecipitationColumns.Reset()", "Wetness.Reset()",
                    "Wetness.SetSurfaceRain(0.0f)", "Wetness.ResetTerrainPuddleFootsteps()", "PrecipGrid.Invalidate(Wetness)",
                    "FBridgeWeatherWriter::Reset(*Weather, *this, Height != 0)")]
        self.assertEqual(positions, sorted(positions))

    def test_grid_borrow_no_copy(self):
        body = function(read("BridgePrecipitationGrid.cpp"), "void FBridgePrecipitationGrid::Update(")
        self.assertIn("const TConstArrayView<uint16> Cells = PrecipitationColumns.FindChunk(",body)
        self.assertIn("if (Cells.Num() != 256)", body)
        self.assertIn("const uint16* Src = Cells.GetData();",body)
        self.assertIn("if (Cell == 0)",body)
        self.assertIn("float(MinY + RelY) * float(BridgeWire::BlockSize)",body)
        self.assertIn("Row[Lx] = FFloat16Color(FLinearColor(TopZCm, 0.5f * float(Type), 1.0f, 1.0f))",body)
        self.assertIn("UploadPrecipitationTexture(*PrecipGridTexture, MoveTemp(Pixels))", body)

    def test_queries_use_original_cell_math(self):
        code = function(self.impl, "uint16 FBridgePrecipitationColumns::GetColumnCode(")
        self.assertIn("FIntPoint Chunk(BlockX >> 4, BlockZ >> 4)", code)
        self.assertIn("(*Cells)[(BlockZ & 15) * 16 + (BlockX & 15)] : 0", code)
        sample = function(self.impl, "bool FBridgePrecipitationColumns::SampleColumn(")
        self.assertLess(sample.index("return false;"), sample.index("OutTopY = "))
        self.assertIn("MinY + int32(Cell & BridgeWire::PrecipHeightMask)",sample)
        self.assertIn("OutType = BridgeWire::PrecipType(Cell)",sample)
        nearby = function(self.impl, "uint8 FBridgePrecipitationColumns::GetNearbyMask(")
        self.assertIn("FMath::Clamp(RadiusInBlocks, 0, 128)",nearby)
        self.assertIn("Z <= Max.Y >> 4",nearby)
        self.assertIn("X <= Max.X >> 4",nearby)
        self.assertIn("Mask |= BridgeWire::PrecipType((*Cells)[Lz * 16 + Lx])",nearby)
        self.assertIn("if (Mask == 3u)",nearby)

    def test_subsystem_uses_narrow_read(self):
        body = function(self.weather, "uint8 UMinecraftWeatherSubsystem::GetNearbyPrecipitationMask(")
        self.assertIn("if (!Source)", body)
        self.assertIn("return 0;", body)
        self.assertIn("return ReadSource.NearbyMask(*Source, Center, RadiusInBlocks);", body)
        self.assertNotIn("TMap", body)
        self.assertNotIn("PrecipitationColumns.", body)
        adapter = function(read("BridgeWeatherRead.cpp"), "uint8 ABridgeViewer::ReadWeatherNearbyMask(")
        self.assertIn("return GetNearbyPrecipitationMask(Center, RadiusInBlocks);", adapter)
        self.assertNotIn("friend class UMinecraftWeatherSubsystem;", self.viewer)
        self.assertNotIn('#include "BridgeViewer.h"', self.weather)
        self.assertNotIn('ABridgeViewer', self.weather)
        read_source = read("BridgeWeatherRead.cpp")
        self.assertIn("if (Weather.Bridge.Get() == &Viewer)", read_source)
        self.assertIn("Weather.Bridge.Reset();\n        Weather.ReadSource = {};", read_source)
        self.assertIn("Weather.Bridge.Get() == &Viewer", function(read_source, "void FBridgeWeatherWriter::Reset("))
        self.assertIn("Weather.Bridge.Get() == &Viewer &&", function(read_source, "bool FBridgeWeatherWriter::RecordLightning("))
        self.assertIn("static_cast<const ABridgeViewer&>(Object).ReadWeatherNearbyMask(Center, Radius)", read_source)


if __name__ == "__main__":
    unittest.main()
