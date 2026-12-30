"""Source-bound lighting boundary checks. Not a UE compile or native lifecycle test."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1] / "ue-renderer/Source/MinecraftUEViewer/Private"

def load(name):
    return (ROOT / name).read_text(encoding="utf-8")

def body(text, signature):
    start=text.index(signature)
    opener=text.index("{",start)
    depth=1
    i=opener+1
    while i<len(text):
        if text[i]=="{": depth+=1
        if text[i]=="}": depth-=1
        if depth==0: return text[opener+1:i]
        i+=1
    raise ValueError(signature)

def order(text, *tokens):
    offset=-1
    for token in tokens:
        offset=text.index(token,offset+1)

class LightingBoundaryTests(unittest.TestCase):
    def test_no_reverse_viewer_dependency(self):
        for name in ("BridgeLightingLod.h","BridgeLightingLod.cpp"):
            self.assertNotRegex(load(name),r"\bABridgeViewer\b|BridgeViewer\.h")
        self.assertNotIn("friend class FBridgeLightingLod;",load("BridgeViewer.h"))

    def test_near_reselection_request_consumed_before_near_update(self):
        tick=body(load("BridgeViewer.cpp"),"void ABridgeViewer::Tick(")
        order(tick,"LightingLod->BeginFrame(","NearLighting.RequestReselection();",
              "UpdatePointLights();","TickPointLightFades(","FinishLightingLodFrame(",
              "UpdateGlassLighting();","UpdateRasterPipeline();")
        begin=body(load("BridgeLightingLod.cpp"),"bool FBridgeLightingLod::BeginFrame(")
        order(begin,"const bool bRequestNearReselection","if (bRequestNearReselection)",
              "NextSelection = 0.0;","Mode = NextMode;","return bRequestNearReselection;")

    def test_borrowed_near_samples_only_at_original_coverage_phase(self):
        frame=body(load("BridgeLightingLod.cpp"),"void FBridgeLightingLod::FinishFrame(")
        order(frame,"UpdateClusters(Frame","BindTerrainMaterials(Frame.BindVolume)",
              "RefreshWindow(","UpdateTint(","CoverageSeconds +=",
              "CoverageSeconds >= 1.0f / 30.0f","UpdateCoverage(Frame.VisitNear",
              "CoverageSeconds = 0.0f;","UploadVolume();","PublishParameters(")
        coverage=body(load("BridgeLightingLod.cpp"),"void FBridgeLightingLod::UpdateCoverage(")
        order(coverage,"const float FullPower","if (FullPower > 0.0f)","VisitNear(",
              "AccumulateNearPower(","for (const auto& Pair : NearPower)")
        host=body(load("BridgeEnvironment.cpp"),"void ABridgeViewer::FinishLightingLodFrame(")
        order(host,"const auto VisitNear","NearLighting.VisitCoverage(Visit);","LightingLod->FinishFrame(Frame")
        near=body(load("BridgeNearLighting.cpp"),"void FBridgeNearLighting::VisitCoverage(")
        order(near,"for (const auto& Pair : ActivePointLights)",
              "PointLightPool[Near.Slot]->Intensity","Near.AlternateSlot != INDEX_NONE",
              "Intensity += PointLightPool[Near.AlternateSlot]->Intensity",
              "Visit({Near.Block, Near.MergedWidthX, Near.MergedWidthZ, Intensity});")

    def test_volume_bind_reset_order_and_no_mutable_pool_export(self):
        host=body(load("BridgeEnvironment.cpp"),"void ABridgeViewer::BindLightingLodVolume(")
        self.assertIn("BridgeEnvironmentMaterials::BindLightingLodVolume(TerrainMaterials, Volume)",host)
        writer=body(load("BridgeEnvironmentMaterials.cpp"),"void BridgeEnvironmentMaterials::BindLightingLodVolume(")
        order(writer,'TEXT("LightingLodVolume")',"Layer < TerrainMaterials.Num()",
              "Layer != McTerrain::Water","SetTextureParameterValue")
        mesher=body(load("BridgeMesher.cpp"),"bool ABridgeViewer::BuildTerrainMaterials(")
        order(mesher,"TerrainMaterials = MoveTemp(Instances);","WaterSim->Bind(",
              "LightingLod->BindTerrainMaterials(","UpdateTerrainFiltering();")
        reset=body(load("BridgeLightingLod.cpp"),"void FBridgeLightingLod::Reset(")
        order(reset,"Volume.Reset();","bEnabled = false;","PublishParameters(World, FVector::ZeroVector);")
        publish=body(load("BridgeLightingLod.cpp"),"void FBridgeLightingLod::PublishParameters(")
        order(publish,"Parameters->SetVectorParameterValue(Settings", "Parameters->SetVectorParameterValue(Peaks",
              "if (!bEnabled) return;","BridgeWire::ToUnreal(Eye.")
        hdr=load("BridgeLightingLod.h")
        self.assertNotRegex(hdr,r"FActiveBlockLight|PointLightPool|ActivePointLights|TerrainMaterials\s*;")
        self.assertNotRegex(hdr,r"TFunction<")

if __name__=="__main__": unittest.main()
