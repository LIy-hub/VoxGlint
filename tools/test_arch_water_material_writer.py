"""Source final-write contracts only; no native or rendered equivalence claim."""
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
def keys(s):return re.findall(r'Set(Scalar|Vector|Texture)ParameterValue\(TEXT\("([^"]+)"\)',s)
class WaterMaterialWriterTests(unittest.TestCase):
    def test_common_order(self):
        s=body(read("BridgeEnvironmentMaterials.cpp"),"void BridgeEnvironmentMaterials::WriteTerrainCommon(")
        self.assertEqual(keys(s),[("Scalar","EnvClock"),("Scalar","WaterP1"),("Scalar","WaterDebug"),
            ("Scalar","LocalRain"),("Scalar","LocalSnow"),("Scalar","PrecipGridValid"),("Vector","PrecipGridOrigin"),
            ("Texture","PrecipGrid")])
        self.assertIn("WaterGrid.MaterialClock(WeatherSim.Climate.Clock())",read("BridgeEnvironment.cpp"))
        order(s,"MaterialClock","ReadWaterP1()","ReadWaterDebug()","Climate.LocalRain()","Climate.LocalSnow()","if (PrecipGridTexture)")
    def test_water_mid_order(self):
        s=body(read("BridgeEnvironmentMaterials.cpp"),"void BridgeEnvironmentMaterials::WriteWater(")
        self.assertEqual(keys(s),[
            ("Scalar","WindStrength"),("Scalar","WaterFoamEnabled"),("Scalar","WaterEyeInWater"),
            ("Scalar","WaterP2FlatInterface"),("Scalar","WaterP2"),("Scalar","UseSceneCaustics"),
            ("Vector","WaterReturnLight"),("Vector","WaterGridInfo"),("Scalar","GlobalWaterRain"),("Scalar","StormWaterTurbidity"),
            ("Scalar","WaterP3Enabled"),("Scalar","WaterWpoEnabled"),("Scalar","WaterReflectionHaze"),
            ("Scalar","WaterSkyFallback"),("Scalar","WaterNightReflectionEnabled"),("Vector","WaterNightMoon"),
            ("Scalar","MoonAngularDiameterDegrees"),("Scalar","WaterNightMoonGlintScale"),("Vector","WaterSkyFlash"),
            ("Vector","WaterStrike")])
        order(s,'TEXT("UseSceneCaustics")',
              "const FVector3f Ambient = In.WaterOptics ? In.WaterOptics->GetAmbientRadiance(In.bWaterEye) : FVector3f::ZeroVector;",
              'TEXT("WaterReturnLight"), FLinearColor(Ambient.X, Ambient.Y, Ambient.Z,',
              "In.bWaterEye && !BridgeQuality::HardwareReflectionsEnabled() ? 1.0f : 0.0f));",
              'TEXT("WaterGridInfo")',"In.WaterGrid.BindFlow(Material)",'TEXT("GlobalWaterRain")')
        self.assertEqual(keys(body(read("BridgeWaterFlow.cpp"),"void FBridgeWaterGridOwner::BindFlow(")),
                         [("Texture","WaterFlowField"), ("Scalar","WaterFlowMode")])
        order(s,"Controls.ReadFoam()","Controls.ReadFlatInterface()","BridgeQuality::WaterP3Enabled","Controls.ReadP3()",
            "bP3 && BridgeQuality::WaterWavesEnabled() && Controls.ReadWpo()",
            "In.TerrainFog->IsVisible()","In.ActiveSky && !In.bWaterEye","Controls.ReadMoonReflection()",
            'In.ActiveSky->K2_GetScalarParameterValue(TEXT("MoonLuminance"))',
            'In.ActiveSky->K2_GetScalarParameterValue(TEXT("MoonAngularDiameterDegrees"))',
            'TEXT("WaterNightMoonGlintScale")',"In.EndSky->GetSupernova().bActive","In.UdwWeather->IsFab()",
            "In.Camera->GetActorLocation()","In.WaterGrid.BindMaterial(Material)","if (In.bHasWaterSim)","UpdateInteractions(bP3)")
        self.assertNotIn("WaterSim->Update(",s)
    def test_host_sky_before_water_and_no_snapshot_of_moon_reads(self):
        s=body(read("BridgeEnvironment.cpp"),"void ABridgeViewer::PushEnvironmentMaterialParameters(")
        self.assertEqual(s.count("WaterSim->Update("),1)
        order(s,"BridgeEnvironmentMaterials::WriteSky(","Demand.bNearFFT = NearMaterial && WaterOptics && WaterOptics->HasWaterGeometry()",
            "Demand.bFarFFT = OfflineTerrain.HasActor() || ExternalClipmap.IsValid()", "Demand.bCaustics = Demand.bNearFFT && SunPower > 0.0f",
            "WaterSim->Update(NearMaterial", "CVarWaterP1.GetValueOnGameThread()", "SunPower, Demand);", "for (int32 Layer",
            "BridgeEnvironmentMaterials::WriteTerrainCommon(","if (Layer == McTerrain::Water)",
            "BridgeEnvironmentMaterials::WriteWater(","WaterInteractions.Update(*Mat",
            "BridgeEnvironmentMaterials::WriteSurface(")
        self.assertNotIn('K2_GetScalarParameterValue(TEXT("MoonLuminance"))',s)
        self.assertNotIn('TEXT("WaterNightMoonGlintScale")',s)
        self.assertNotIn('TEXT("PrecipGridValid")',s)
if __name__=="__main__":unittest.main()
