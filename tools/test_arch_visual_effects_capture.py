"""Source-bound tests for actual VFX capture/clear/republish and render admission."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"
CORE=ROOT/"src/core/java/dev/minecraftue/bridge"


def ordered(text,*labels):
    pos=0
    for label in labels: pos=text.index(label,pos)+len(label)


class VisualEffectsCaptureTests(unittest.TestCase):
    def setUp(self):
        self.world=(MAIN/"WorldBridge.java").read_text()
        self.owner=(MAIN/"VisualEffectsCapture.java").read_text()
        self.history=(CORE/"VisualEffectsHistory.java").read_text()

    def test_owner_and_reset(self):
        self.assertIn("private final VisualEffectsCapture visualEffects = new VisualEffectsCapture(session, controlHistory);", self.world)
        self.assertNotIn("new VisualEffectsSharedMemory.StateSnapshot()",self.world)
        self.assertEqual(self.owner.count("new VisualEffectsSharedMemory.StateSnapshot()"),1)
        self.assertEqual(self.world.count("visualEffects.resetScene();"),3)
        self.assertNotIn("net.minecraft",self.history)
        reset=self.history.split("void resetScene()",1)[1].split("void beginFrame()",1)[0]
        ordered(reset,"viewportGeneration = 0;", "menuBlurRadius = 0.0f;", "hasSnapshot = false;", "lastCameraEntity = null;")
        self.assertNotIn("frameTag = ",reset)
        self.assertNotIn("cameraEntityEpoch = ",reset)

    def test_actual_frame_authority(self):
        body=self.world.split("public boolean publishVisualEffects(",1)[1]
        ordered(body,"dynamicStarted = System.nanoTime();",
                "!sceneBridged || scenePublication.terrainFailed() || session.peer() == null || level == null || client.level != level",
                "client.player == null || session.peer().readyScene != scenePublication.allocated()",
                "clearVisualEffectsIfConnected();","return false;",
                "return visualEffects.publish(client, renderer, renderState, delta, bobValid, bobTrans, bobRot, bobScaleX, level, scenePublication, capture.fluids());")
        ordered(self.owner,"boolean publish(Minecraft","history.updateCameraEntity(camEntity);",
                "boolean forceAuth = detached","|| camEntity != player","|| sleeping","|| client.options.smoothCamera",
                "|| VisualEffectsHistory.invalidLookDelta(yawDeltaDeg, pitchDeltaDeg);",
                "controlHistory.forceAuthoritativeLook(forceAuth);","if (!supportsVisualEffectsShm())","return forceAuth;",
                "session.peer().ensureVisualEffectsShm();","if (shm == null)","return forceAuth;",
                "s.reset();","s.worldSerial = scene.allocated();","s.frameTag = history.nextFrameTag();")

    def test_clear_and_blur_republish(self):
        ordered(self.world,"public void clearVisualEffectsIfConnected()","!sceneBridged && extractionStarted != 0 && renderStarted == 0",
                "dynamicStarted = renderStarted = System.nanoTime();","native-frame","visualEffects.clearIfConnected(sceneBridged, scenePublication);")
        ordered(self.owner,"void clearIfConnected(", "controlHistory.forceAuthoritativeLook(false);","history.clearSnapshot();",
                "session.peer() == null","return;", "session.peer().visualEffectsShm()","if (shm == null)","return;",
                "vfxState.reset();","vfxState.worldSerial = sceneBridged ? scene.allocated() : 0;",
                "vfxState.frameTag = history.nextFrameTag();","vfxState.cameraEntityEpoch = history.cameraEntityEpoch();",
                "vfxState.viewportGeneration = history.viewportGeneration();","shm.publishState(vfxState);")
        ordered(self.owner,"void updateMenuBlurAndRepublish(", "history.updateMenuBlur(blurRadius)",
                "!supportsVisualEffectsShm() || session.peer() == null || !history.hasSnapshot()", "return;",
                "session.peer().visualEffectsShm()", "shm == null || vfxState.menuBlurRadius == clamped","return;",
                "vfxState.frameTag = history.nextFrameTag();","vfxState.menuBlurRadius = clamped;","shm.publishState(vfxState);")

    def test_major_payload_effects_and_publish_order(self):
        ordered(self.owner,"boolean handsVisible = firstPerson", "FLAG_HANDS_VISIBLE","FLAG_SCOPING","FLAG_IS_PAUSED",
                "FLAG_HUD_VIGNETTE_SUPPRESSED","FLAG_RENDER_3D_CROSSHAIR","FLAG_ITEM_ACTIVATION_ACTIVE",
                "s.effectiveMouseFactor =", "FramePublisher.cameraRotationDelta", "FLAG_CAM_DELTA_VALID", "FLAG_SHOW_LOCAL_PLAYER_FP",
                "FLAG_BOB_VALID","s.handVerticalFov =", "s.vignetteDarkness =", "s.worldBorderWarning =", "s.portalIntensity =",
                "s.nauseaIntensity =", "s.screenEffectScale =", "s.spinningPhaseRad =", "s.menuBlurRadius = history.captureMenuBlur(blur);",
                "s.hurtFlash =","FLAG_ON_FIRE","FLAG_SUFFOCATING","s.nightVisionFrame =","s.bossFogFrame =",
                "FLAG_CUSTOM_FLUID_FOG","s.postFilterId =","s.flags = flags;","history.acceptSnapshot();","shm.publishState(s);")

    def test_gradle_task(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifyVisualEffectsHistory'",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.VisualEffectsHistoryContract'",gradle)

if __name__=="__main__": unittest.main()
