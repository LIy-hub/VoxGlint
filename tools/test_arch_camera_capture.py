"""Source-bound checks for actual camera slot producer and host frame timing."""
from pathlib import Path
import unittest

ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"
CORE=ROOT/"src/core/java/dev/minecraftue/bridge"

def ordered(text,*labels):
    pos=0
    for label in labels: pos=text.index(label,pos)+len(label)


class CameraCaptureSourceTests(unittest.TestCase):
    def setUp(self):
        self.world=(MAIN/"WorldBridge.java").read_text()
        self.camera=(MAIN/"CameraCapture.java").read_text()
        self.pose=(CORE/"CameraPoseBuffer.java").read_text()

    def test_real_owner_and_motion_sampling(self):
        self.assertIn("private final CameraCapture cameraCapture = new CameraCapture(",self.world)
        self.assertNotIn("ByteBuffer cameraPose",self.world)
        self.assertIn("new CameraPoseBuffer(ControlSharedMemory.CAMERA_SAMPLE_BYTES,",self.camera)
        self.assertIn("ControlSharedMemory.CAMERA_VIEWPORT_GENERATION_OFFSET",self.camera)
        ordered(self.world,"public void captureCamera(","extractionStarted != 0 && renderStarted == 0 && state.initialized && !state.isPanoramicMode",
                "motionEpoch++;","cameraSampled = System.nanoTime();","motionHasCamera = true;",
                "cameraCapture.capture(camera, state, partialTick, level, scenePublication);")

    def test_actual_admission_and_viewport_before_control(self):
        ordered(self.camera,"void capture(Camera camera", "session.controlShm() == null || session.peer() == null || !session.mayStream(session.peer())",
                "level == null || scene.terrainFailed() || !state.initialized || state.isPanoramicMode", "return;",
                "float verticalScale = Math.abs(state.projectionMatrix.m11());",
                "float aspect = verticalScale / Math.abs(state.projectionMatrix.m00());",
                "float verticalFov = (float) Math.toDegrees(2 * Math.atan(1.0 / verticalScale));",
                "if (!CameraPoseBuffer.validProjection(verticalFov, aspect))","return;",
                "controlHistory.captureEyePose(state.pos.x, state.pos.y, state.pos.z, verticalFov, aspect);",
                "BridgePresentation.viewportGeneration(session.peer(), width, height)",
                "CameraPoseBuffer.checkViewportAspect(generation, width, height, aspect)",
                "visualEffects.setViewportGeneration(generation);",
                "controlCapture.publishControlState(client, false, false, session.controlShm(), level, scene.terrainFailed(),",
                "scene.allocated(), session.selectionOutlineSupported());")

    def test_voxy_and_exact_camera_slot_order(self):
        ordered(self.camera,"DynamicSceneStream.playerView(camera, player)","playerView != BridgeWire.PLAYER_VIEW_NONE ? player.getPosition(partialTick) : Vec3.ZERO;",
                "Vector3fc forward = McView.forward(camera);","Vector3fc up = McView.up(camera);","session.peer().externalLod()",
                "if (lodStream != null && camera == McView.main(client.gameRenderer))","lodStream.captureVoxyCamera(scene.allocated(), controlHistory.teleportEpoch(), generation, width, height,",
                "pose.begin(scene.allocated());","pose.position(state.pos.x, state.pos.y, state.pos.z);","pose.forward(forward.x(), forward.y(), forward.z());",
                "pose.up(up.x(), up.y(), up.z());","pose.projection(verticalFov, aspect);","pose.appliedLookSerial(session.peer().appliedLookSerial());",
                "pose.playerView(playerView, playerPosition.x, playerPosition.y, playerPosition.z);","pose.appliedLookCapture(session.peer().appliedLookCapture());",
                "CAMERA_MOVEMENT_KNOWN","player.onGround() && !player.getAbilities().flying && !player.isFallFlying()",
                "!player.isSpectator() && !player.isPassenger() && !player.isInWater()","CAMERA_GROUNDED_ON_FOOT",
                "var encoded = pose.finish(movementFlags, generation);","session.controlShm().publishCamera(encoded);")
        self.assertIn("pose.clear().putInt(scene)",self.pose)
        self.assertIn("pose.put((byte) view).putDouble(x).putDouble(y).putDouble(z);",self.pose)
        ordered(self.pose,"ByteBuffer finish(","pose.put((byte) movementFlags);","pose.putInt(viewportOffset, generation);","return pose;")
        self.assertNotIn(".flip()",self.pose)
        self.assertNotIn("net.minecraft",self.pose)

    def test_gradle_contract(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifyCameraPoseBuffer'",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.CameraPoseBufferContract'",gradle)


if __name__=="__main__": unittest.main()
