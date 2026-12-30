"""Static wet-history owner/texture and stage constraints; not native UE acceptance."""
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
    for token in tokens:at=s.index(token,at+1)
class WetnessOwnerTests(unittest.TestCase):
    def test_reflected_retention_and_boundary(self):
        h=read("BridgeTerrainWetnessOwner.h")
        self.assertNotRegex(h+read("BridgeTerrainWetnessOwner.cpp"),r"\bABridgeViewer\b|BridgeViewer\.h")
        self.assertRegex(read("BridgeViewer.h"),r"UPROPERTY\(Transient\)\s+FBridgeTerrainWetnessOwner Wetness;")
        for n in ("TerrainWetHistoryTexture","TerrainPuddleFootstepTexture"):
            self.assertRegex(h,r"UPROPERTY\(Transient\)\s+TObjectPtr<UTexture2D> "+n+r";")
        for n in ("BridgeViewer.h","BridgeTerrainPuddles.cpp","BridgeWeatherProbe.cpp","BridgeEnvironment.cpp"):
            self.assertNotRegex(read(n),r"\b(?:TerrainWetHistoryTexture|TerrainPuddleFootstepTexture|bTerrainWetHistoryReady|bTerrainWetHistoryDirty|TerrainWetHistoryUploads|TerrainPuddleImpacts|TerrainFootstepMotion|TerrainPuddleSeconds|TerrainPuddleStepCount)\b")
    def test_frame_and_material_order(self):
        e=read("BridgeEnvironment.cpp")
        order(e,"Wetness.UpdateTerrainWetHistory(","Wetness.UpdateTerrainPuddleFootsteps(","WaterGrid.Update(")
        order(read("BridgeEnvironmentMaterials.cpp"),'TEXT("TerrainWetHistoryValid")','TEXT("TerrainWetPuddlesEnabled")','TEXT("TerrainPuddleDepression")','TEXT("TerrainPuddleWind")',
              'TEXT("TerrainPuddleClock")',"Wetness.EligibleFootsteps(",'TEXT("TerrainPuddleFootstepCount")','TEXT("TerrainPuddleFootstepsEnabled")',"Wetness.BindTextures(Material)")
        s=read("BridgeTerrainWetnessOwner.cpp")
        order(body(s,"void FBridgeTerrainWetnessOwner::BindTextures("),'TEXT("TerrainWetHistory")','TEXT("TerrainPuddleFootsteps")')
        order(body(s,"void FBridgeTerrainWetnessOwner::UpdateTerrainWetHistory("),"TerrainWetness.Advance(","const bool bWantsHistory","if (!bPrecipGridReady","Pixels.SetNumZeroed",
              "TerrainWetness.ReadChunk(","FFloat16Color(","UploadLinearTexture(TerrainWetHistoryTexture.Get()","TerrainWetHistoryUploads += bTerrainWetHistoryReady","bTerrainWetHistoryDirty = !bTerrainWetHistoryReady")
    def test_lifecycle_and_upload_payload(self):
        e=read("BridgeEnvironment.cpp")
        order(body(e,"void ABridgeViewer::PresentEnvironment("),"Wetness.ResetMoisture();","Wetness.InvalidateTerrainWetHistory();","Wetness.ResetTerrainPuddleFootsteps();","bPlayerGroundedForFootsteps = false;","Environment = State")
        order(body(e,"void ABridgeViewer::ResetEnvironment("),"PrecipitationColumns.Reset()","Wetness.Reset()","Wetness.SetSurfaceRain(0.0f)","Wetness.ResetTerrainPuddleFootsteps()","bPlayerGroundedForFootsteps = false","PrecipGrid.Invalidate(Wetness)")
        s=read("BridgeTerrainWetnessOwner.cpp")
        order(body(s,"bool UploadLinearTexture("),"!Texture || !Texture->GetResource()","new FUpload","MoveTemp(Pixels)","Texture->UpdateTextureRegions","[Upload]","delete Upload")
        order(body(s,"void FBridgeTerrainWetnessOwner::InvalidateTerrainWetHistory("),"bTerrainWetHistoryReady && TerrainWetHistoryTexture","Clear.SetNumZeroed","UploadLinearTexture","bTerrainWetHistoryDirty = false","bTerrainWetHistoryReady = false")
    def test_footstep_order(self):
        s=read("BridgeTerrainWetnessOwner.cpp")
        order(body(s,"bool FBridgeTerrainWetnessOwner::TrackTerrainPuddleFootsteps("),"const bool bNewPose","const bool bPoseCut","Motion.LastFeet = Pose.PlayerFeetMC","Motion.bTracked = bNewPose","Motion.SinceStep = 0.0","FootstepSpacing","IsTerrainPuddleContact(Step, Grid)","TerrainPuddleImpacts.Add","++TerrainPuddleStepCount")
        order(body(s,"void FBridgeTerrainWetnessOwner::UpdateTerrainPuddleFootsteps("),"TerrainPuddleSeconds += DeltaSeconds","if (!bEnabled || !Grid.bPrecipGridReady)","TerrainFootstepMotion = {}","TerrainPuddleImpacts.Reset","TerrainPuddleImpacts.RemoveAll","TrackTerrainPuddleFootsteps(Grid, Pose)","UploadLinearTexture(TerrainPuddleFootstepTexture.Get()")
    def test_native_case_authored(self):
        s=read("BridgeTerrainWetnessOwnerTests.cpp")
        self.assertIn("MinecraftUEViewer.SceneLifecycle.TerrainWetness.Owner",s)
        self.assertIn("Teleport without new pose invalidates stride",s)
if __name__=="__main__":unittest.main()
