"""Sky and aurora final writer static contracts; no native/GPU equivalence."""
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
class SkyMaterialTests(unittest.TestCase):
    def test_final_mid_writes(self):
        s=body(read("BridgeEnvironmentMaterials.cpp"),"void BridgeEnvironmentMaterials::WriteSky(")
        self.assertEqual(keys(s),[("Scalar","EnvClock"),("Scalar","CloudWeather"),("Scalar","SunDiskLuminanceScale"),("Scalar","MoonPhase"),
            ("Scalar","MoonLuminance"),("Scalar","SkyFlash"),("Scalar","CloudQualityTier"),("Scalar","CloudFallbackLum"),("Scalar","SkyFlashLum"),
            ("Vector","SunDirection"),("Vector","MoonDirection"),("Scalar","NightMoonShaftSeed"),("Vector","WindVector"),
            ("Scalar","NightCirrusSHStrength"),("Vector","CloudSHAnchor")])
        order(s,"if (In.ActiveSky && In.Environment && In.Environment->Dimension == BridgeWire::EDimension::Overworld)",
            "In.ExposureSim.GetCaveSkyRadiance()","Controls.WeatherSunDiskVisibility(","Controls.ReadSunDisk()",
            'TEXT("MoonLuminance")','TEXT("CloudQualityTier")',"Controls.UpdateNightSkyParameters(",
            'TEXT("CloudFallbackLum")','In.TerrainMoon->bEnableLightShaftBloom',"if (In.Aurora)")
    def test_live_cross_target_order(self):
        s=body(read("BridgeEnvironmentMaterials.cpp"),"void BridgeEnvironmentMaterials::WriteSky(")
        order(s,"In.Aurora->Update(","In.Water);","In.Aurora->UpdateCloudLight(","Controls.ReadNightCloudSH()",
              "In.AtmosphereBus.AuroraLight = Light;","SetCloudLight(*In.ActiveSky",
              "if (In.ActiveSky == In.CirrusSkyMaterial || In.ActiveSky == In.SpaceCirrusSkyMaterial)",
              "Light.bValid ?","Controls.ReadNightCirrusSH()","In.TerrainClouds->GetMaterial()","In.TerrainClouds->IsVisible()",
              "In.TerrainAtmosphere->GetComponentLocation()", 'TEXT("CloudSHAnchor")',
              "Volume == In.StockCloudMaterial || Volume == In.SpaceStockCloudMaterial",
              "Controls.MoonIlluminatedFraction(","SetCloudLight(*Volume","else if (In.Aurora)","In.Aurora->Reset()")
        env=body(read("BridgeEnvironment.cpp"),"void ABridgeViewer::PushEnvironmentMaterialParameters(")
        order(env,"BridgeEnvironmentMaterials::WriteCloud(","auto* ActiveSky","auto* Water =","BridgeEnvironmentMaterials::WriteSky(",
              "BridgeEnvironmentMaterials::WriteTerrainCommon(","BridgeEnvironmentMaterials::WriteWater(")
    def test_sh_binding_and_laziness(self):
        s=body(read("BridgeEnvironmentMaterials.cpp"),"void SetCloudLight(")
        order(s,'TEXT("CloudSHStrength"), Light.bValid ? Strength : 0.0f',"if (!Light.bValid)","return;",
              'TEXT("CloudSH0"), TEXT("CloudSHX"), TEXT("CloudSHY"), TEXT("CloudSHZ")',"Light.Bands[Index]",
              "SetVectorParameterValue(Names[Index]",'TEXT("CloudSHCeiling"), FMath::Clamp(ReadCloudCeiling()')
        self.assertNotIn("CVarNightCloudSHCeiling",s)
if __name__=="__main__":unittest.main()
