from pathlib import Path
import unittest

ROOT=Path(__file__).resolve().parents[1]/"ue-renderer/Source/MinecraftUEViewer/Private"
def load(name): return (ROOT/name).read_text()
def body(s,signature):
    start=s.index("{",s.index(signature)); depth=1
    for i in range(start+1,len(s)):
        if s[i]=="{": depth+=1
        if s[i]=="}": depth-=1
        if depth==0:return s[start+1:i]
    raise ValueError(signature)
def order(s,*tokens):
    offset=-1
    for token in tokens: offset=s.index(token,offset+1)
class ShotBoundaryTests(unittest.TestCase):
    def test_no_reverse_dependency_or_raw_host_state(self):
        for f in ("BridgeShotCapture.h","BridgeShotCapture.cpp"):
            self.assertNotIn("ABridgeViewer",load(f))
            self.assertNotIn("BridgeViewer.h",load(f))
        self.assertNotIn("friend class FBridgeShotCapture;", load("BridgeViewer.h"))
        header=load("BridgeShotCapture.h")
        self.assertNotRegex(header,r"UCameraComponent|TMap<|ABridgeViewer|FBridgeLodContract\*")
    def test_camera_and_environment_order(self):
        host=load("BridgeViewer.cpp")
        reset=body(host,"void ResetEnvironmentForPass(float Clock) override")
        order(reset,"BridgePresentation::ResetShotEnvironment(Clock","Owner.WeatherSim.Climate","Owner.ExposureSim","WaterSim->Reset()","Aurora->Reset()")
        pose=load("BridgeCameraPose.h")
        order(body(pose,"void ResetShotEnvironment("),"Weather.OverrideClock(Clock)","Light.RequestSeed()","ResetWater()","ResetAurora()")
        camera=body(host,"bool ApplyCamera(const FCameraCommand& Row) override")
        order(camera,"ComputeCameraVectors(","CameraPose.ApplyShot(","ExposureSim.IsTeleport(","RequestCameraCut()","CheckExposureTeleport(",
              "SetActorLocationAndRotation(","GetBridgeViewportSize()","SetAspectRatio(","SetFieldOfView(","LocalPlayerRoot->SetRelativeLocation(")
        order(body(pose,"void ApplyShot("),"Before()","SetPose(Position, Forward)","PresentCamera()","EnsureFirstFrame()")
        self.assertNotRegex(camera,r"Owner\.(CameraPositionMC|CameraForwardMC|CameraFrames)\b")
        tick=body(host,"void ABridgeViewer::Tick(")
        order(tick,"ShotCapture->PreFrameTick(Host)","PresentCamera(","TickEnvironmentEffects(")
    def test_capture_receipt_and_error_order(self):
        shot=load("BridgeShotCapture.cpp")
        start=body(shot,"bool FBridgeShotCapture::StartPass(")
        order(start,"#if PLATFORM_WINDOWS","Host.BeginLodCapture(","#endif","PassIndex =","RawFile.Reset(","Host.ResetEnvironmentForPass(","State = EState::Warmup")
        finish=body(shot,"bool FBridgeShotCapture::FinishPass(")
        order(finish,"SavedFrameCount != ExpectedFrameCount","RawFile->Flush(true)","Host.LodDirectory()","SaveStringToFile(Meta","Host.EndLodCapture(true)")
        abort=body(shot,"void FBridgeShotCapture::Abort(")
        order(abort,"State = EState::Finished","RawFile.Reset()","SetUseFixedTimeStep(false)","Host.EndLodCapture(false","Host.FlushLodCapture()","INVALID","RequestExitWithStatus(")
        draw=body(shot,"void FBridgeShotCapture::CaptureViewportFrame(")
        order(draw,"Host.LodCaptureFailure()","PixelBuffer.Reset()",
              "if (!BridgeDisplayCapture::ReadSdrFrame(*InViewport, PixelBuffer))","return;",
              "if (PixelBuffer.Num() != Size.X * Size.Y)","return;","RawFile->Write(",
              "SaveImageByExtension(","Host.RecordLodFrameFailure(","++SavedFrameCount")
        readback=body(load("BridgeDisplayCapture.cpp"),"bool BridgeDisplayCapture::ReadSdrFrame(")
        order(readback,"if (!Viewport.GetSceneHDREnabled())","return Viewport.ReadPixels(Output);",
              "Viewport.GetDisplayOutputFormat()","!GetViewportScreenShotHDR(&Viewport, Pixels)","return false;",
              "ConvertPixelDataToSCRGB(Pixels, Format)","ScRGBToSdr(Pixels, Viewport.GetHDRPaperWhiteInNits(), Output)",
              "return true;")
    def test_telemetry_remains_lazy_per_csv_macro(self):
        shot=load("BridgeShotCapture.cpp")
        for metric,read in (("Sections","Host.LoadedSectionCount()"),("Pending","Host.PendingSectionCount()"),
                            ("VisualEffects","Host.HasVisualEffects()"),("VisualSequence","Host.VisualSequence()"),
                            ("WorldTimed","Host.IsWorldTimed()"),("Indoor","Host.IndoorMetering()"),
                            ("MinEV","Host.AutoExposureBounds().X"),("MaxEV","Host.AutoExposureBounds().Y")):
            line=next(line for line in shot.splitlines() if f"CSV_CUSTOM_STAT(McShot, {metric}," in line)
            self.assertIn(read,line)
        self.assertNotIn("ReadStats(",shot)
    def test_lod_preflight_shared_by_production_and_native_test(self):
        helper=load("BridgeShotLodPreflight.h")
        order(helper,"#if PLATFORM_WINDOWS","Snapshot.FallbackFlags","!Snapshot.External.bStreamError","!Snapshot.bNearViewStable")
        self.assertIn("BridgeShotLod::GetConclusivePreflightFlags(Snapshot)",load("BridgeViewer.cpp"))
        self.assertIn("BridgeShotLod::GetConclusivePreflightFlags(Snapshot)",load("BridgeShotCapture.cpp"))
        frame=body(load("BridgeShotCapture.cpp"),"void FBridgeShotCapture::PreFrameTick(")
        order(frame,"Host.IsTerrainReady()","Host.IsHudReady()","Host.HasHand()","Host.ReadLodPreflight(","bConclusiveFailure","LodPreflightDeadline",
              "Host.ReadClipmapStats()","SetUseFixedTimeStep(true)","StartPass(Host, 0)")
if __name__=="__main__": unittest.main()
