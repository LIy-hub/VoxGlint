"""Static integration tripwires; the separate Java contract executes the owner."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]/"fabric-bridge"
WORLD = ROOT/"src/main/java/dev/minecraftue/bridge/WorldBridge.java"
SESSION = ROOT/"src/main/java/dev/minecraftue/bridge/BridgeConnectionSession.java"
CACHE = ROOT/"src/core/java/dev/minecraftue/bridge/ConnectionAdvertisements.java"


def preserves_order(text, *parts):
    pos = 0
    for part in parts:
        pos = text.index(part, pos) + len(part)


class AdvertisementIntegration(unittest.TestCase):
    def setUp(self):
        self.world = WORLD.read_text()
        self.cache = CACHE.read_text()
        self.session = SESSION.read_text()

    def test_cache_owned_once_and_connection_reset(self):
        self.assertIn("private final ConnectionAdvertisements<FarTerrainSettings> advertisements", self.session)
        for old in ("advertisedVideo", "advertisedFarTerrain", "advertisedInput", "advertisedFullscreen", "advertisedWindow"):
            self.assertNotIn(old, self.world)
        self.assertEqual(self.session.count("advertisements.resetForConnection()"), 1)
        preserves_order(self.world, "if (session.peer() != ready)", "session.adoptPeer(ready);", "scenePublication.connectionChanged();",
                        "RenderModeController.INSTANCE.connect(ready)", "level = null;", "session.resetAdvertisements();",
                        "lodCapture.resetAdvertised();", "session.bindControl(ready)")

    def test_control_order_and_window_rejection(self):
        refresh = self.session.split("void publishAdvertisements(",1)[1].split("LocalTransport.Connection inputConnection()",1)[0]
        preserves_order(refresh, "if (ready != null && BridgePresentation.canCapture(minecraft) && mayStream(ready))",
                        "if (!advertisements.hasWindow())", "if (!advertisements.publishWindow(",
                        "return;", "readVideoSettings(minecraft)", "advertisements.publishVideo", "if (BridgePresentation.wantsSingleWindow())",
                        "advertisements.publishFullscreen", "inputConnection() == null", "advertisements.publishInput")
        self.assertNotIn("return;", refresh.split("readVideoSettings(minecraft)",1)[1])

    def test_far_rejection_precedes_scene_publish(self):
        tick = self.world.split("public void tick(Minecraft minecraft)",1)[1].split("private void fallBackToMinecraft(",1)[0]
        preserves_order(tick, "if (session.peer().controlShm.supports(ControlSharedMemory.CAP_CLIPMAP_SETTINGS))",
                        "if (!settings.allowsGeneration()) farCache.suspendPreload();",
                        "if (session.advertisements().farChanged(settings)", "!session.advertisements().publishFar(settings, settings::encode, session.peer()::sendTerrain)",
                        "return;", "if (scenePublication.pending() || restartForRespawn", "session.peer().changeInputScene(scenePublication.nextInputScene())",
                        "putInt(scenePublication.allocate())", "if (!farCache.enqueueWorld(session.peer(), scenePublication, world, dirtyChunks, remoteSave))",
                        "return;", "scenePublication.acceptedWorld(remoteSave, dirtyChunks && serverLevel != null);")

    def test_cache_core_does_not_grant_authority(self):
        for forbidden in ("net.minecraft.", "WorldBridge", "LocalTransport", "RenderModeController", "sceneSerial", "sendEnvironment"):
            self.assertNotIn(forbidden, self.cache)
        preserves_order(self.cache, "boolean publishFar(", "if (!farChanged(value)) return true;",
                        "if (!send.test(encode.get())) return false;", "far = value;")
        self.assertIn("if (videoChanged(value) && send.test(", self.cache)
        self.assertIn("if (fullscreenChanged(value) && send.test(", self.cache)
        self.assertIn("if (inputChanged(value) && send.test(", self.cache)

    def test_portable_task_wired(self):
        gradle = (ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifyRigidPose', 'verifyConnectionAdvertisements', 'verifyScenePublication']", gradle)
        self.assertIn("tasks.register('verifyConnectionAdvertisements', JavaExec)", gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.ConnectionAdvertisementsContract'", gradle)


if __name__ == "__main__":
    unittest.main()
