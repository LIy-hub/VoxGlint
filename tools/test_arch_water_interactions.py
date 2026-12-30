"""Static water interaction lifecycle and ordering checks, not native GPU acceptance."""
from pathlib import Path
import unittest
import re

ROOT=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
def read(n):return (ROOT/n).read_text(encoding="utf8")
def body(s,sig):
    start=s.index("{",s.index(sig));depth=1
    for i in range(start+1,len(s)):
        if s[i]=="{":depth+=1
        if s[i]=="}":depth-=1
        if depth==0:return s[start+1:i]
    raise ValueError(sig)
def order(s,*tokens):
    at=-1
    for token in tokens: at=s.index(token,at+1)
class WaterInteractionsTests(unittest.TestCase):
    def test_private_scene_history(self):
        h=read("BridgeWaterInteractions.h");src=read("BridgeWaterInteractions.cpp")
        self.assertNotRegex(h+src,r"\bABridgeViewer\b|BridgeViewer\.h")
        self.assertIn("FBridgeWaterInteractions WaterInteractions;",read("BridgeViewer.h"))
        for name in ("BridgeViewer.h","BridgeViewer.cpp","BridgeEnvironment.cpp","BridgeMesher.cpp"):
            self.assertNotRegex(read(name),r"\b(?:WaterfallSections|NearbyWaterfalls|WaterfallScanIn|LastWaterfallGridRevision|LastRippleGridRevision|LastRippleCameraBlock|LastRippleTier|bRippleHasWater|PlayerWaterMover|EntityWaterMovers|RippleRainRandom|RainCrownRandom|RainRippleCarry|RainCrownCarry|RippleActivity)\b")
        self.assertNotRegex(h[:h.index("private:")],r"TMap<|TOptional<TArray")
    def test_wire_atomic_and_stale(self):
        src=read("BridgeWaterInteractions.cpp")
        order(body(src,"bool FBridgeWaterInteractions::ReceiveBodies("),"DynamicCapabilities & BridgeShm::CapWaterBodies","Size < HeaderBytes",
              "Reader.U32() != SceneSerial","Count > 128","Size != HeaderBytes + Count * BodyBytes","Next.Reserve(Count)",
              "Body.Contact.X = Reader.Double()","!FMath::IsFinite(Body.Contact.X)","Ids.Contains(Body.Id)","Ids.Add(Body.Id)",
              "if (!WaterBodies.IsSet()) EntityWaterMovers.Reset();","WaterBodies.Emplace(MoveTemp(Next))")
        self.assertIn("WaterInteractions.ReceiveBodies(Reader, Size, DynamicCapabilities, SceneState.Serial())",read("BridgeViewer.cpp"))
    def test_terrain_and_reset_order(self):
        m=read("BridgeMesher.cpp")
        order(m,"if (!bHadColumn) continue;","WaterInteractions.DropWaterfalls(Section);","CancelPendingSection(Section, true)")
        order(m,"NearTerrainQueue.RemoveRemoval(Section);","WaterInteractions.ReplaceWaterfalls(Section, MoveTemp(Data.Waterfalls));","WaterOptics->CommitSection")
        s=read("BridgeWaterInteractions.cpp")
        order(body(s,"void FBridgeWaterInteractions::Reset("),"WaterfallSections.Reset()","NearbyWaterfalls.Reset()","LastWaterfallGridRevision = LastRippleGridRevision = 0",
              "PlayerWaterMover = {}","WaterBodies.Reset()","EntityWaterMovers.Reset()","RippleRainRandom.Reset()","RainCrownRandom.Reset()","RainRippleCarry = RainCrownCarry = RippleActivity = 0.0f")
        order(body(read("BridgeEnvironment.cpp"),"void ABridgeViewer::ResetEnvironment("),
              "WaterGrid.Reset(TerrainMaterials.IsValidIndex(McTerrain::Water) ? TerrainMaterials[McTerrain::Water].Get() : nullptr,",
              "SceneState.Serial(), CameraPose.Position());","FluidHabitat.Reset();",
              "bSceneFluidHabitat = bFallsRequested = bHabitatRequested = false;","WaterInteractions.Reset();",
              "FluidFalls.Reset();","++FluidInputs;","WeatherPresentation.ResetLightning();")
    def test_frame_side_effect_order(self):
        s=body(read("BridgeWaterInteractions.cpp"),"void FBridgeWaterInteractions::Update(")
        order(s,"if (!bEnabled)","WaterParticles->TickSurfaceEffects(DeltaSeconds, false, {})","WaterSim.UpdateRipples(Material, MoveTemp(Frame))","return;",
              "Frame.Domain =","WaterGrid.BindRippleGrid(Frame)","if (LastRippleGridRevision","MoveThroughWater(PlayerWaterMover","const auto& World = ReadWorld()","FPlatformTime::Seconds()",
              "if (WaterBodies.IsSet())","else if (Now - World.LastBatchAt < 0.6)","EntityWaterMovers.CreateIterator()",
              "FindWaterfallImpacts(Eye","Climate.Clock() * 22.0f","WaterParticles->TickSurfaceEffects(Dt, true, ImpactFX)",
              "SamplePrecipColumn(Block.X, Block.Y","RainRippleCarry +=","RippleRainRandom.FRand()","RainCrownCarry +=",
              "RainCrownRandom.FRand()","Material.SetScalarParameterValue(TEXT(\"WaterRippleRain\"), Rain)","Frame.bActive =",
              "WaterSim.UpdateRipples(Material, MoveTemp(Frame));")
        env=read("BridgeEnvironment.cpp")
        order(env,"BridgeEnvironmentMaterials::WriteWater(*Mat","WaterInteractions.Update(*Mat","DynamicAssets.ReadSpace(BridgeWire::DynamicWorld)")
        order(env,"WaterSim->Update(NearMaterial","BridgeEnvironmentMaterials::WriteWater(*Mat","WaterInteractions.Update(*Mat")
        order(read("BridgeEnvironmentMaterials.cpp"),"In.WaterGrid.BindMaterial(Material)","if (In.bHasWaterSim)","UpdateInteractions(bP3)")
        order(s,"Frame.bResetHistory = bCut", "WaterGrid.BindRippleGrid(Frame)", "LastRippleEyeY != EyeY", "WaterGrid.HasTopology() && RippleLayers == 1", "WaterGrid.LowerSurface(P)", "SurfaceY(Lower.Cell, MinY) - Eye.Y) <= 25.0",
              "bRippleHasWater = true", "WaterGrid.TopWaterColumn(P)", "WaterSim.GetRippleTexture()", "Frame.Topology && !bCut && RippleActivity > 0.0f", "Frame.Layers = bKeepLower ? 2 : RippleLayers", "Frame.Transport && WaterGrid.HasFlow(", "RippleProbe.Tick(Frame, WaterSim, WaterGrid.ProbeTopology(), MinY)")
        self.assertIn("WaterInteractions.HasNearbyWaterfalls()",env)
    def test_native_boundary_authored(self):
        s=read("BridgeWaterInteractionsTests.cpp")
        for t in ("MinecraftUEViewer.SceneLifecycle.WaterInteractions.Owner","Duplicate body IDs rejected","Explicit empty stream accepted","Scene reset restores ripple seed"):
            self.assertIn(t,s)

if __name__=="__main__":unittest.main()
