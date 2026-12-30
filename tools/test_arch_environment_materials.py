"""Source contracts for final material writer order; native MID/render acceptance separate."""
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
class FinalMaterialTests(unittest.TestCase):
    def test_no_host_or_retention(self):
        h=read("BridgeEnvironmentMaterials.h")
        s=read("BridgeEnvironmentMaterials.cpp")
        self.assertNotRegex(h+s,r"\bABridgeViewer\b|BridgeViewer\.h")
        # A single borrowed const array is the narrow LightingLod target set;
        # it is not retained by this stateless writer. Assert its exact body,
        # then continue forbidding any other UObject owning storage.
        borrowed="const TArray<TObjectPtr<UMaterialInstanceDynamic>>& TerrainMaterials"
        self.assertEqual(h.count(borrowed),1)
        self.assertEqual(s.count(borrowed),1)
        self.assertNotRegex((h+s).replace(borrowed,""),r"TObjectPtr<|TStrongObjectPtr<|TUniquePtr<|UPROPERTY")
        self.assertEqual(body(s,"void BridgeEnvironmentMaterials::BindLightingLodVolume(").split(),
            ['static','const','FName','VolumeParameter(TEXT("LightingLodVolume"));',
             'for','(int32','Layer','=','0;','Layer','<','TerrainMaterials.Num();','++Layer)',
             '{','if','(Layer','!=','McTerrain::Water)','TerrainMaterials[Layer]->SetTextureParameterValue(VolumeParameter,','&Volume);','}'])
        self.assertNotIn("CVar",s)
    def test_cloud_order_variants_and_laziness(self):
        s=body(read("BridgeEnvironmentMaterials.cpp"),"void BridgeEnvironmentMaterials::WriteCloud(")
        self.assertEqual(keys(s),[
            ("Scalar","EnvClock"),("Scalar","CloudWeather"),("Scalar","StormClouds"),("Scalar","CloudQualityTier"),
            ("Vector","Storm_LightningColor"),("Scalar","CloudCoverage"),("Scalar","MidCloudAmount"),
            ("Scalar","CirrusAmount"),("Vector","WindVector"),("Scalar","EnvClock")])
        order(s,"ActiveCloud && (ActiveCloud == CloudMaterial || ActiveCloud == SpaceWeatherCloudMaterial)",
              "BridgeQuality::CloudLayers()", "WeatherPresentation.LightningPosIntensity().W",
              "ReadCoverage()","ReadMidCloud()","ReadCirrus()",
              "else if (ActiveCloud && (ActiveCloud == StockCloudMaterial || ActiveCloud == SpaceStockCloudMaterial))")
    def test_surface_order_variants_and_precision(self):
        s=body(read("BridgeEnvironmentMaterials.cpp"),"void BridgeEnvironmentMaterials::WriteSurface(")
        self.assertEqual(keys(s),[
            ("Scalar","SurfaceWetness"),("Scalar","PuddleLevel"),("Vector","TerrainWeatherWind"),("Scalar","TerrainWeatherClock"),
            ("Vector","TerrainWindPhase"),("Vector","TerrainPreviousWindPhase"),("Vector","TerrainPreviousWind"),
            ("Scalar","TerrainFoliageWindEnabled"),("Scalar","TerrainFoliageShadowWind"),("Scalar","SurfaceRainRate"),
            ("Scalar","TerrainWetRainEnabled"),("Scalar","TerrainDynamicSnowEnabled"),("Scalar","TerrainWetHistoryValid"),
            ("Scalar","TerrainWetPuddlesEnabled"),("Scalar","TerrainPuddleDepression"),("Vector","TerrainPuddleWind"),
            ("Scalar","TerrainPuddleClock"),("Scalar","TerrainPuddleFootstepCount"),("Scalar","TerrainPuddleFootstepsEnabled")])
        order(s,"const bool bFoliage = Layer == McTerrain::Foliage || Layer == McTerrain::FoliageInner || Layer == McTerrain::Vegetation",
              "if (bFoliage || Layer == McTerrain::Solid || Layer == McTerrain::Translucent)",
              "if (bFoliage)","constexpr double Period = 32768.;","float(FMath::Fmod(Travel.X, Period))",
              "AtmosphereBus.PreviousWindTravelCm", "else","Wetness.RainRate()", "if (Layer == McTerrain::Solid)",
              "Wetness.EligibleFootsteps(","Wetness.BindTextures(Material)")
    def test_host_stages_and_last_water_writer(self):
        s=body(read("BridgeEnvironment.cpp"),"void ABridgeViewer::PushEnvironmentMaterialParameters(")
        order(s,"auto* ActiveCloud","BridgeEnvironmentMaterials::WriteCloud(","auto* ActiveSky",
              "BridgeEnvironmentMaterials::WriteSky(","WaterSim->Update(NearMaterial","for (int32 Layer","BridgeEnvironmentMaterials::WriteTerrainCommon(",
              "if (Layer == McTerrain::Water)","BridgeEnvironmentMaterials::WriteWater(","WaterInteractions.Update(",
              "else","BridgeEnvironmentMaterials::WriteSurface(")
        writer=read("BridgeEnvironmentMaterials.cpp")
        order(body(writer,"void BridgeEnvironmentMaterials::WriteWater("),'TEXT("WaterNightMoonGlintScale")',
              'TEXT("WaterStrike")',"In.WaterGrid.BindMaterial","if (In.bHasWaterSim)","UpdateInteractions(bP3)")
        self.assertNotIn('TEXT("SurfaceWetness")',s)
        self.assertNotIn('TEXT("CloudCoverage")',s)
if __name__=="__main__":unittest.main()
