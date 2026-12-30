from pathlib import Path
import unittest
SRC=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
class ProbeBoundary(unittest.TestCase):
 def test_actual_host_read_order_and_no_reverse_dependency(self):
  p=(SRC/"BridgeWeatherProbe.cpp").read_text();h=(SRC/"BridgeWeatherProbe.h").read_text();v=(SRC/"BridgeViewer.h").read_text()
  self.assertNotIn('ABridgeViewer',p+h)
  self.assertNotIn('friend void PollBridgeWeatherProbe',v)
  self.assertIn("const FBridgeTerrainWetnessOwner& Wetness;",h)
  self.assertIn("const BridgeScene::FTerrainWeatherBinding& Binding;",h)
  anchors=["if (Directory.IsEmpty())","LoadFileToString(Request","LexTryParseString(Id","Weather.GetWeatherSnapshot","ReadWeatherGrid(Grid, LastPrecipGrid)","Source.Wetness.ReadHistoryTexture","ReadWeatherGrid(WetGrid, LastWetGrid)","Source.IsGrounded()","Source.ReadTeleportEpoch()","Source.Binding","Source.ReadFeet()","Source.Wetness.VisitImpacts","Source.ReadCamera()","Weather.SampleWeatherAt","Source.SampleMoisture"]
  at=0
  for token in anchors:at=p.index(token,at)+len(token)
  self.assertIn("FlushRenderingCommands();",p) # existing debug-only readback synchronization
  self.assertIn("#if !UE_BUILD_SHIPPING",h)
  host=(SRC/"BridgeViewer.cpp").read_text()
  self.assertIn("PollBridgeWeatherProbe(*Weather, {Wetness, TerrainWeatherBinding,",host)
  self.assertNotIn("const FWeatherProbeRead Source{",host) # temporary function references stay live through call
if __name__=="__main__":unittest.main()
