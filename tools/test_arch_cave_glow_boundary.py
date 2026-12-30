from pathlib import Path
import unittest
SRC=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
class CaveGlowBoundary(unittest.TestCase):
 def test_scoped_snapshot_and_render_lifetime(self):
  h=(SRC/"McTerrainRegionComponent.h").read_text();c=(SRC/"McTerrainRegionComponent.cpp").read_text()
  self.assertNotIn("friend class FBridgeCaveGlow",h)
  self.assertIn("TSharedPtr<FMcTerrainRegionRenderData, ESPMode::ThreadSafe> Data;",h)
  p=c[c.index("bool UMcTerrainRegionComponent::ReadCaveGlowSnapshot"):]
  self.assertIn("if (!IsVisible() || !RenderData) return false;",p)
  self.assertIn("Snapshot = {RenderData, GetComponentLocation(), Bounds};",p)
  u=p[p.index("void FBridgeCaveGlow::Update"):]
  self.assertNotIn("Component.RenderData",u)
  self.assertLess(u.index("if (Strength <= 0 && !Snapshot.Data->bHasEmitterPlanes.Load()) return;"),u.index("Visible.Add("))
  self.assertIn("Self->bReflectEmitters = bReflect;",c)
  self.assertNotIn("Component.Bounds",u)
  self.assertLess(u.index("if (Strength > 0.0f || bReflect)"),u.index("Regions.VisitCaveGlowSnapshots"))
  self.assertLess(u.index("Visible.Add({MoveTemp(Snapshot.Data)"),u.index("View->SetFrame(Strength, Tint, MoveTemp(Visible), bReflect)"))
  self.assertIn("Regions = MoveTemp(Regions)](FRHICommandListImmediate&)",c)
 def test_no_region_map_borrow(self):
  h=(SRC/"BridgeTerrainRegions.h").read_text();c=(SRC/"BridgeTerrainRegions.cpp").read_text()
  u=(SRC/"McTerrainRegionComponent.cpp").read_text();u=u[u.index("void FBridgeCaveGlow::Update"):]
  e=(SRC/"BridgeEnvironment.cpp").read_text()
  self.assertNotIn("ReadRegions()",h+e)
  self.assertNotIn("FRegionMap",h)
  self.assertNotIn("TMap<",u)
  self.assertLess(u.index("if (Strength > 0.0f || bReflect)"),u.index("Visible.Reserve(Regions.RegionCount())"))
  self.assertLess(u.index("Visible.Reserve"),u.index("Regions.VisitCaveGlowSnapshots"))
  v=c[c.index("void FBridgeTerrainRegions::VisitCaveGlowSnapshots"):c.index("const UMcTerrainRegionComponent* FBridgeTerrainRegions::FindRegion")]
  self.assertLess(v.index("for (const auto& Pair : Regions)"),v.index("Component.ReadCaveGlowSnapshot(Snapshot)"))
  self.assertLess(v.index("Component.ReadCaveGlowSnapshot(Snapshot)"),v.index("Visit(MoveTemp(Snapshot))"))
  self.assertEqual(e.count("CaveGlow->Update("),4)
  self.assertEqual(e.count(", RegionOwner, FLinearColor::White)"),3)
  self.assertIn("CaveGlow->Update(NetherAtmosphere->GetCaveGlowStrength(bNetherHardware), RegionOwner,",e)
if __name__=="__main__":unittest.main()
