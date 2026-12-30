"""Static reflected GPU precipitation projection checks. Native/GPU acceptance separate."""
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
class PrecipGridTests(unittest.TestCase):
    def test_reflected_retention(self):
        h=read("BridgePrecipitationGrid.h")
        self.assertRegex(h,r"UPROPERTY\(\)\s+TObjectPtr<UTexture2D> PrecipGridTexture;")
        self.assertRegex(read("BridgeViewer.h"),r"UPROPERTY\(\)\s+FBridgePrecipitationGrid PrecipGrid;")
        self.assertNotRegex(h+read("BridgePrecipitationGrid.cpp"),r"\bABridgeViewer\b|BridgeViewer\.h")
        for n in ("BridgeViewer.h","BridgeEnvironment.cpp","BridgeWeatherRead.cpp"):
            self.assertNotRegex(read(n),r"\b(?:bPrecipGridReady|bPrecipGridDirty|PrecipGridOriginChunk|PrecipGridTexture)\b")
    def test_update_guards_and_publication_order(self):
        s=read("BridgePrecipitationGrid.cpp")
        order(body(s,"void FBridgePrecipitationGrid::Initialize("),"UTexture2D::CreateTransient","SRGB = false","Filter = TF_Nearest",
              "AddressX = TA_Clamp","AddressY = TA_Clamp","NeverStream = true","UpdateResource()")
        order(body(s,"void FBridgePrecipitationGrid::Update("),"!PrecipGridTexture || CameraFrames == 0","PrecipitationColumns.IsEmpty()",
              "Invalidate(Wetness)","FMath::FloorToInt(Position.X / 16.0)","FMath::FloorToInt(Position.Z / 16.0)",
              "!bPrecipGridDirty && DesiredOrigin == PrecipGridOriginChunk","Wetness.MarkProjectionChanged",
              "PrecipGridOriginChunk = DesiredOrigin","bPrecipGridDirty = false","bPrecipGridReady = true",
              "Pixels.SetNumZeroed","PrecipitationColumns.FindChunk","FMath::Abs(TopZCm) <= 65504.0f",
              "UploadPrecipitationTexture(*PrecipGridTexture")
    def test_invalidation_upload_and_weather_read_order(self):
        s=read("BridgePrecipitationGrid.cpp")
        order(body(s,"void UploadPrecipitationTexture("),"if (!Texture.GetResource())","return;","new FGridUpload",
              "MoveTemp(Pixels)","Texture.UpdateTextureRegions","[Upload]","delete Upload")
        order(body(s,"void FBridgePrecipitationGrid::Invalidate("),"bPrecipGridReady && PrecipGridTexture",
              "Pixels.SetNumZeroed","UploadPrecipitationTexture","Wetness.InvalidateTerrainWetHistory()",
              "PrecipGridOriginChunk = FIntPoint(INT32_MIN, INT32_MIN)","bPrecipGridDirty = false","bPrecipGridReady = false")
        order(body(s,"FMinecraftPrecipitationGrid FBridgePrecipitationGrid::ReadWeatherGrid("),"bPrecipGridReady && PrecipGridTexture",
              "Grid.Texture = PrecipGridTexture","Grid.OriginXZ = PrecipGridOriginChunk * 16","Grid.SizeInBlocks = Grid.Texture->GetSizeX()","Grid.bValid = true")
    def test_host_stages(self):
        e=read("BridgeEnvironment.cpp")
        order(body(e,"void ABridgeViewer::ConfigureEnvironment("),"PrecipGrid.Initialize();","Wetness.InitializeTerrainWetnessTextures(FBridgePrecipitationGrid::PrecipGridSize)")
        order(body(e,"void ABridgeViewer::TickEnvironmentEffects("),"PrecipGrid.Update(","Wetness.UpdateTerrainWetHistory(","Wetness.UpdateTerrainPuddleFootsteps(")
        order(body(e,"void ABridgeViewer::ResetEnvironment("),"PrecipitationColumns.Reset();","Wetness.Reset();","Wetness.SetSurfaceRain(0.0f)","Wetness.ResetTerrainPuddleFootsteps()","PrecipGrid.Invalidate(Wetness)")
        self.assertIn("return PrecipGrid.ReadWeatherGrid();",read("BridgeWeatherRead.cpp"))
if __name__=="__main__":unittest.main()
