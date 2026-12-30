"""Source-bound near-light owner migration; no native/GPU acceptance claim."""
from pathlib import Path
import re
import unittest

ROOT=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
def read(name): return (ROOT/name).read_text(encoding="utf8")
def body(s,signature):
    start=s.index("{",s.index(signature)); depth=1
    for i in range(start+1,len(s)):
        if s[i]=="{": depth+=1
        if s[i]=="}": depth-=1
        if depth==0:return s[start+1:i]
    raise ValueError(signature)
def order(s,*tokens):
    at=-1
    for token in tokens:at=s.index(token,at+1)
class NearLightBoundaryTests(unittest.TestCase):
    def test_component_profile_gc_tracking_and_no_raw_owner_storage(self):
        h=read("BridgeNearLighting.h")
        order(h,"USTRUCT()","struct FBridgeNearLighting","GENERATED_BODY()","private:",
              "UPROPERTY()","TArray<TObjectPtr<ULocalLightComponent>> PointLightPool;",
              "UPROPERTY(Transient)","TObjectPtr<UTextureLightProfile> SmallEmitterIesProfile;")
        self.assertRegex(read("BridgeViewer.h"),r"UPROPERTY\(\)\s+FBridgeNearLighting NearLighting;")
        for n in ("BridgeViewer.h","BridgeViewer.cpp","BridgeEnvironment.cpp","BridgeMesher.cpp"):
            self.assertNotRegex(read(n),r"\b(?:ActivePointLights|PointLightPool|FreePointLights|FreeFaceLights|FreeProfiledLights|PointLightRevision|SmallEmitterIesProfile|NextPointLightUpdate|LastPointLightUpdate)\b")
        self.assertNotRegex(h+r"\n"+read("BridgeNearLighting.cpp"),r"\bABridgeViewer\b|BridgeViewer\.h")
    def test_original_owner_frame_and_lazy_read_order(self):
        host=body(read("BridgeEnvironment.cpp"),"void ABridgeViewer::UpdatePointLights(")
        order(host,"UpdateTravelLighting(","RefreshEnvironmentQuality();","LavaLighting->Update(","LumenTerrain->Update(",
              "VoxelLighting->Update(","BridgeQuality::TraceFrame(","const auto ReadCamera","NearLighting.Select(Input)")
        select=body(read("BridgeNearLighting.cpp"),"void FBridgeNearLighting::Select(")
        order(select,"FPlatformTime::Seconds()","Now < NextPointLightUpdate","LastPointLightUpdate < MinBlockLightSelectionInterval",
              "SectionLightRectMode = MergeMode","Input.ReadCameraComponent()","LastPointLightUpdate = Now;",
              "NextPointLightUpdate = Now + 0.14;","++PointLightRevision","FEmissionAtlasSampler Sampler(Input.ReadAlbedo(), Input.ReadPbr())",
              "Candidates.Sort(Better)","LightingLod->SetNearDemand(","NearBudget","Active.bSelected = false;",
              "Free.Pop(EAllowShrinking::No)","NewObject<URectLightComponent>","PointLightPool.Add(Light)",
              "ActivePointLights.Num() + ActiveShadowBlends >= NearBudget","Configure(*Main, bRegister)")
    def test_lifecycle_and_fade_order(self):
        own=read("BridgeNearLighting.cpp")
        host=body(read("BridgeEnvironment.cpp"),"void ABridgeViewer::ResetEnvironment(")
        order(host,"SectionLights.Reset();","NearLighting.ResetSectionRects()","LightingLod->Reset(","NearLighting.ResetActive(GlassLighting)")
        recycle=body(own,"void FBridgeNearLighting::RecyclePointLight(")
        order(recycle,"PointLightPool[Slot]","GlassLighting.Forget(","SetVisibility(false)","FreeFaceLights.Add(","FreeProfiledLights.Add(","FreePointLights.Add(")
        reset=body(own,"void FBridgeNearLighting::ResetActive(")
        order(reset,"RecyclePointLight(Pair.Value.Slot","RecyclePointLight(Pair.Value.AlternateSlot","ActivePointLights.Reset();",
              "ActiveShadowBlends = 0;","PointLightFadeStart = 0;","LastPointLightForwardMC =","LastPointLightUpdate = 0.0;","NextPointLightUpdate = 0.0;")
        self.assertNotIn("PointLightPool.Reset()",reset)
        self.assertNotIn("FreePointLights.Reset()",reset)
        self.assertNotIn("PointLightRevision = 0",reset)
        fades=body(own,"void FBridgeNearLighting::TickFades(")
        order(fades,"FadeStarts","IntensityWrites","const float Admission","const float Base",
              "Active.Admission = Admission","ApplyIntensity(Main, MainGoal)","RecyclePointLight(Active.Slot","--ActiveShadowBlends",
              "PointLightFadeStart % Count","ActivePointLights.Remove(Key)","PointLightFadeStart = 0")
    def test_no_duplicate_cvar_registration_and_consumers_narrow(self):
        host=read("BridgeEnvironment.cpp")
        near=read("BridgeNearLighting.cpp")
        for label in ("mcue.PointLights.Max","mcue.PointLights.FallbackMax","mcue.PointLights.FaceSpecularScale",
                      "mcue.BlockLights.MergeRects","mcue.PointLights.ScreenImportance","mcue.PointLights.Hysteresis"):
            self.assertEqual((host+near).count(f'TEXT("{label}")'),1)
        self.assertIn("NearLighting.HasAdmittedLightNear(CameraPose.Position(), RadiusSq)",host)
        self.assertIn("NearLighting.GatherWaterLights(Sun)",host)
        self.assertIn("NearLighting.UpdateGlassLighting(GlassLighting",host)
        self.assertIn("NearLighting.VisitCoverage(Visit)",host)
        self.assertIn("NearLighting.RebuildSectionLightRects(Pair.Key, Pair.Value)",read("BridgeMesher.cpp"))
        self.assertIn("NearLighting.RequestReselection()",read("BridgeViewer.cpp"))
    def test_native_automation_present(self):
        self.assertIn("MinecraftUEViewer.Lighting.NearState",read("BridgeNearLighting.cpp"))
if __name__=="__main__":unittest.main()
