"""Static weather ownership/stage contract; not native UE acceptance."""
from pathlib import Path
import unittest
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
class WeatherPresentationTests(unittest.TestCase):
    def test_owner_no_reverse_deps_or_array_export(self):
        h=read("BridgeWeatherPresentation.h")
        self.assertNotRegex(h+read("BridgeWeatherPresentation.cpp"),r"\bABridgeViewer\b|BridgeViewer\.h")
        self.assertIn("FBridgeWeatherPresentation WeatherPresentation;",read("BridgeViewer.h"))
        for name in ("BridgeViewer.h","BridgeEnvironment.cpp","BridgeUdwWeather.cpp"):
            self.assertNotRegex(read(name),r"\b(?:RainParticles|SnowParticles|ActiveLightningStrikes|PendingUdwLightning|LastWeatherApplyTime)\b")
        self.assertNotRegex(h[:h.index("private:")],r"TArray<")
    def test_host_gc_ownership_and_original_seed_stage(self):
        h=read("BridgeViewer.h")
        for name in ("RainMesh","SnowMesh","LightningMesh","RainMaterial","SnowMaterial","LightningMaterial","LightningLight"):
            self.assertRegex(h,r"UPROPERTY\(\)\s+TObjectPtr<\w+> "+name+r";")
        env=read("BridgeEnvironment.cpp")
        order(body(env,"void ABridgeViewer::ConfigureEnvironment("),"WaterGrid.Initialize();",
              "WeatherPresentation.SeedParticles();","CreateExposureAssets();")
        order(body(env,"void ABridgeViewer::ResetEnvironment("),"UdwWeather.Reset();","WeatherPresentation.ClearPending();",
              "Environment.Reset();","WaterGrid.Reset(TerrainMaterials.IsValidIndex(McTerrain::Water) ? TerrainMaterials[McTerrain::Water].Get() : nullptr,",
              "SceneState.Serial(), CameraPose.Position());","FluidHabitat.Reset();","WaterInteractions.Reset();",
              "WeatherPresentation.ResetLightning();","WeatherSim = {};")
    def test_packet_dedup_queue_then_refresh_and_climate(self):
        env=body(read("BridgeEnvironment.cpp"),"bool ABridgeViewer::ApplyLightningStrike(")
        order(env,"Size != LightningStrikeBytes","Scene != SceneState.Serial()","PositionMC.ContainsNaN()","FBridgeWeatherWriter::RecordLightning(*Weather, *this,",
              "GetLastLightningEvent(Event)","WeatherPresentation.QueueUdwLightning(Event)",
              "WeatherPresentation.AddOrRefreshStrike(","WeatherSim.Climate.ApplyLightningFlash()")
        add=body(read("BridgeWeatherPresentation.cpp"),"bool FBridgeWeatherPresentation::AddOrRefreshStrike(")
        order(add,"Existing.EntityId == EntityId","Existing.RemainingSeconds = Remaining","Existing.bUdwVisual = false;",
              "return false;","ActiveLightningStrikes.Num() >= 8","ActiveLightningStrikes.RemoveAt(0)",
              "ActiveLightningStrikes.Add","return true;")
    def test_weather_handoff_and_production_render_stage(self):
        env=read("BridgeEnvironment.cpp")
        order(env,"WeatherPresentation.LatestPendingLocation()","Bus.Advance(","WeatherPresentation.PresentedStrikeAge(",
              "const float ReturnStroke","Bus.LightningIntensity =")
        udw=body(read("BridgeUdwWeather.cpp"),"bool ABridgeViewer::TickUdwWeather(")
        order(udw,"UdwWeather.Reset();","WeatherPresentation.ClearUdwMarks();","WeatherPresentation.ClearPending();",
              "const bool bOwnsPrecipitation = UdwWeather->Apply(Frame);","WeatherPresentation.DispatchPending(*UdwWeather);")
        disp=body(read("BridgeWeatherPresentation.cpp"),"void FBridgeWeatherPresentation::DispatchPending(")
        order(disp,"for (const FMinecraftLightningEvent& Event : PendingUdwLightning)","Weather.RenderLightning(Event)",
              "Strike.bUdwVisual = true;","PendingUdwLightning.Reset();")
        light=body(read("BridgeWeatherPresentation.cpp"),"void FBridgeWeatherPresentation::TickLightning(")
        order(light,"ActiveLightningStrikes.IsEmpty() || !Camera","RemainingSeconds -= DeltaSeconds",
              "ActiveLightningStrikes.RemoveAtSwap(I)","bAllowLightningVisual","const FVector CamUE",
              "CreateMeshSection_LinearColor","LightningLight->SetWorldLocation","LightningMesh->SetVisibility(!Verts.IsEmpty())","Flash = FVector4f(float(")
    def test_native_tests_present_and_deterministic_pool(self):
        s=read("BridgeWeatherPresentation.cpp")
        self.assertIn("MinecraftUEViewer.Environment.WeatherPresentationState",s)
        seed=body(s,"void FBridgeWeatherPresentation::SeedParticles(")
        order(seed,"MaxRainPool = 2000","MaxSnowPool = 1400","RainParticles.Reset(MaxRainPool)",
              "RainParticles.Add(","SnowParticles.Reset(MaxSnowPool)","SnowParticles.Add(")
if __name__=="__main__":unittest.main()
