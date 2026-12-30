"""Static camera post effects state and sequencing, not native or rendered acceptance."""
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
class CameraPostTests(unittest.TestCase):
    def test_state_gc_and_boundary(self):
        h=read("BridgeCameraPostEffects.h")
        self.assertRegex(h,r"UPROPERTY\(Transient\)\s+TObjectPtr<UBridgeDisplayEffect> NightPostInstance;")
        self.assertRegex(read("BridgeDisplayEffect.h"),r"UPROPERTY\(Transient\)\s+TObjectPtr<UMaterialInstanceDynamic> Material;")
        self.assertRegex(read("BridgeViewer.h"),r"UPROPERTY\(Transient\)\s+FBridgeCameraPostEffects CameraPostEffects;")
        self.assertNotRegex(h+read("BridgeCameraPostEffects.cpp"),r"\bABridgeViewer\b|BridgeViewer\.h")
        for n in ("BridgeViewer.h","BridgeViewer.cpp","BridgeEnvironment.cpp"):
            self.assertNotRegex(read(n),r"\b(?:VisualEffectClock|NightPostInstance|bNightPostBound)\b")
    def test_frame_order_and_reset_boundaries(self):
        e=read("BridgeEnvironment.cpp")
        s=body(e,"void ABridgeViewer::TickEnvironmentEffects(")
        order(s,"CameraPostEffects.WriteGrade(","UpdateExposureSettings(","if (CaveGlow)","CameraPostEffects.WriteScreenEffects(",
              "CameraPostEffects.WriteNightPost(","AtmosphereBus.EnvBaseEV = EnvBaseEV","TickUdwWeather(","WeatherEffects.Update(",
              "TickLightning(","TickPrecipitation(","UpdateTerrainLightingParameters(","PushEnvironmentMaterialParameters(")
        reset=body(e,"void ABridgeViewer::ResetEnvironment(")
        order(reset,"if (Camera)","CameraPostEffects.ResetEnvironment(Post)","SceneTransitionLedger.ObserveReset")
        visual=body(read("BridgeViewer.cpp"),"void ABridgeViewer::ResetVisualEffectsState(")
        order(visual,"VisualEffects = {}","bHasVisualEffects = false","CameraPostEffects.ResetVisualClock()","bHasCameraBasePose = false")
    def test_grade_and_vignette_order(self):
        s=body(read("BridgeCameraPostEffects.cpp"),"void FBridgeCameraPostEffects::WriteGrade(")
        order(s,"BridgeQuality::ColorContrast()","Post.ColorContrast =","Post.bOverride_SceneColorTint =","Post.SceneColorTint =","SupernovaBloomBoost",
              "Post.bOverride_BloomIntensity =","Post.BloomIntensity =","Post.bOverride_BloomThreshold =","Post.BloomThreshold =",
              "In.bHasVisualEffects && In.VisualEffects.WorldSerial == In.ReadScene()","In.VisualEffects.WorldBorderWarning <= 1e-4f",
              "Post.bOverride_VignetteIntensity =","Post.VignetteIntensity =")
    def test_screen_and_night_state_order(self):
        s=read("BridgeCameraPostEffects.cpp")
        order(body(s,"void FBridgeCameraPostEffects::WriteScreenEffects("),"if (WaterOptics)","In.ReadBlockAtlas()",
              "In.VisualEffects.WorldSerial == In.ReadScene()","if (!bVfxPaused)","VisualEffectClock += In.AnimationDt",
              "ScreenEffects.Strengths.X","ScreenEffects.VignetteDarkness = 0.0f","ScreenEffects.FireOpacity","ScreenEffects.SuffocateUV",
              "ScreenEffects.PostFilterId","ScreenEffects.EffectClock = VisualEffectClock","ScreenEffects.bCustomFluidFog","WaterOptics->SetScreenEffects")
        order(body(s,"void FBridgeCameraPostEffects::WriteNightPost("),"ReadShadowTint()","ReadHighlightRolloff()","ReadSoftBloom()",
              "ExposureSim.GetUnderRoofBlend() < 0.22f","if (bNightPost && !NightPostInstance)","LoadObject<UMaterialInterface>",
              "NightPostInstance = UBridgeDisplayEffect::Create(&Outer, Material)","if (bNightPost && NightPostInstance)",
              "NightPostInstance->SetNight(FLinearColor(","if (!bNightPostBound)",
              "Post.WeightedBlendables.Array.Emplace","bNightPostBound = true","else if (bNightPostBound)",
              "Post.WeightedBlendables.Array.RemoveAll","bNightPostBound = false")
        display=read("BridgeDisplayEffect.cpp")
        order(body(display,"UBridgeDisplayEffect* UBridgeDisplayEffect::Create("),
              "NewObject<UBridgeDisplayEffect>(Outer)","Effect->Material = UMaterialInstanceDynamic::Create(Source, Effect)","return Effect;")
        order(body(display,"void UBridgeDisplayEffect::SetNight("),
              "Values = FVector4f(Weights.R, Weights.G, Weights.B, 0.f)",
              'Material->SetVectorParameterValue(TEXT("NightPostWeights"), Weights)')
        r=body(s,"void FBridgeCameraPostEffects::ResetEnvironment(")
        order(r,"Post.bOverride_SceneColorTint = false","if (bNightPostBound)","Post.WeightedBlendables.Array.RemoveAll","bNightPostBound = false")
        self.assertNotIn("VisualEffectClock",r)
if __name__=="__main__":unittest.main()
