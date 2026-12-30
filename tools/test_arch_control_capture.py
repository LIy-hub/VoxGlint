"""Source integration checks for extracted actual SHM capture and world history."""
from pathlib import Path
import unittest

ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"
CORE=ROOT/"src/core/java/dev/minecraftue/bridge"


def ordered(text,*labels):
    pos=0
    for label in labels:
        pos=text.index(label,pos)+len(label)


class ControlCaptureSourceTests(unittest.TestCase):
    def setUp(self):
        self.world=(MAIN/"WorldBridge.java").read_text()
        self.capture=(MAIN/"ControlCapture.java").read_text()
        self.history=(CORE/"ControlHistory.java").read_text()

    def test_owner_and_authority_inputs(self):
        self.assertIn("private final ControlHistory controlHistory = new ControlHistory();", self.world)
        self.assertIn("private final ControlCapture controlCapture = new ControlCapture(controlHistory);", self.world)
        self.assertNotIn("new ControlSharedMemory.StateSnapshot()",self.world)
        self.assertNotIn("new ControlSharedMemory.LookSample()",self.world)
        self.assertEqual(self.capture.count("new ControlSharedMemory.StateSnapshot()"),1)
        self.assertEqual(self.capture.count("new ControlSharedMemory.LookSample()"),1)
        self.assertNotIn("net.minecraft",self.history)
        self.assertNotIn("WorldBridge",self.capture)
        self.assertIn("boolean canUseZeroLatencyLook(Minecraft minecraft)", self.world)
        self.assertIn("boolean applyZeroLatencyLook(Minecraft minecraft, int activeCapture, LocalTransport.Connection peer)", self.world)

    def test_look_guards_and_receipt_order(self):
        body=self.capture.split("boolean canUseZeroLatencyLook",1)[1]
        ordered(body,"controlShm == null || level == null || terrainFailed || history.isAuthoritativeLookForced()",
                "LocalPlayer player = minecraft.player;", "isDetached()", "RemoteControls.acceptsGameplayInput(minecraft)",
                "player != null", "!cameraDetached","isFirstPerson()", "!minecraft.options.smoothCamera",
                "player.getVehicle() == null","!player.isSleeping()", "minecraft.getCameraEntity() == player",
                "if (activeCapture == 0 || !canUseZeroLatencyLook", "!controlShm.readUeLook(ueLook)",
                "!history.acceptsLook(ueLook.active(), ueLook.worldSerial, scene, ueLook.captureId,",
                "activeCapture, ueLook.ackOverrideEpoch, ueLook.yaw, ueLook.pitch))",
                "BridgeMath.clamp(ueLook.pitch, -90.0f, 90.0f)", "player.setYRot(ueLook.yaw)",
                "player.setXRot(clampedPitch)", "player.yRotO = ueLook.yaw;", "player.xRotO = clampedPitch;",
                "if (changed)", "limit.input(minecraft)", "if (ueLook.lookSerial != 0)", "peer.recordAppliedLook(activeCapture, ueLook.lookSerial);")
        self.assertIn("active && sampleScene == expectedScene && captureId == expectedCapture", self.history)
        self.assertIn("acknowledgedOverride == overrideEpoch && Float.isFinite(yaw) && Float.isFinite(pitch)", self.history)

    def test_publish_snapshot_temporal_order(self):
        body=self.capture.split("void publishControlState",1)[1]
        ordered(body,"if (controlShm == null)", "return;", "LocalPlayer player = minecraft.player;",
                "boolean inWorld = level != null && player != null && !terrainFailed;",
                "boolean paused = minecraft.isPaused();","history.advanceTick(advanceTick, inWorld, paused, System::nanoTime);",
                "canUseZeroLatencyLook(minecraft, controlShm, level, terrainFailed)",
                "history.updateGameplayLook(gameplayLook, bumpOverride);", "ControlSharedMemory.StateSnapshot s = shmState;",
                "s.worldSerial = scene;", "s.tickId = history.tickCounter();","s.tickTimeNs = history.lastTickTimeNs();",
                "s.overrideEpoch = history.overrideEpoch();","s.teleportEpoch = history.teleportEpoch();",
                "s.hitBlockX = 0;","if (player != null && inWorld)", "history.updateEyeHeight(eyeH, advanceTick, paused);",
                "s.prevEyeHeight = history.prevEyeHeight();","s.currEyeHeight = history.currEyeHeight();",
                "s.mainHandModelHash = computeItemModelHash", "if (selectionOutlineSupported",
                "history.clearEyeHeight();", "s.prevX = s.prevY = s.prevZ = 0.0;",
                "s.mainHandModelHash = s.offHandModelHash = 0L;", "s.flags = flags;", "controlShm.publishState(s, selectionOutline);")

    def test_reset_and_camera_capture_order(self):
        self.assertEqual(self.world.count("controlHistory.resetView();"),3)
        transition=self.world.split("if (scenePublication.pending() || restartForRespawn",1)[1]
        ordered(transition,"scenePublication.clearTerrainFailure();","controlHistory.resetView();",
                "visualEffects.resetScene();","controlHistory.bumpOverride();",
                "controlHistory.noteTeleport();","session.peer().changeInputScene(scenePublication.nextInputScene());")
        fallback=self.world.split("private void fallBackToMinecraft",1)[1]
        ordered(fallback,"scenePublication.failTerrain();","controlHistory.resetView();","controlHistory.bumpOverride();",
                "session.peer().changeInputScene(scenePublication.nextInputScene())")
        teleport=self.world.split("public void onTeleport",1)[1]
        ordered(teleport,"controlHistory.clearEyeHeight();","controlHistory.noteTeleport();","publishControlState(minecraft, false, true);")
        camera=(ROOT/"src/main/java/dev/minecraftue/bridge/CameraCapture.java").read_text()
        ordered(camera,"CameraPoseBuffer.validProjection(verticalFov, aspect)", "controlHistory.captureEyePose(",
                "BridgePresentation.viewportGeneration(","visualEffects.setViewportGeneration(generation);",
                "controlCapture.publishControlState(client, false, false,","lodStream.captureVoxyCamera","session.controlShm().publishCamera(encoded);")

    def test_gradle_checks(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifyControlHistory'",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.ControlHistoryContract'",gradle)


if __name__=="__main__": unittest.main()
