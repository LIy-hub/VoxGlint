"""Source integration tripwires for scene publication, not a replacement for runtime evidence."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1] / "fabric-bridge"
WORLD = ROOT / "src/main/java/dev/minecraftue/bridge/WorldBridge.java"
OWNER = ROOT / "src/core/java/dev/minecraftue/bridge/ScenePublication.java"
CACHE = ROOT / "src/main/java/dev/minecraftue/bridge/FarCacheLifecycle.java"

def ordered(text, *parts):
    pos = 0
    for part in parts:
        pos = text.index(part, pos) + len(part)

class ScenePublicationSourceTests(unittest.TestCase):
    def setUp(self):
        self.world = WORLD.read_text()
        self.owner = OWNER.read_text()
        self.cache = CACHE.read_text()

    def test_world_queue_denial_order(self):
        tick = self.world.split("public void tick(Minecraft minecraft)",1)[1].split("private FarTerrainSettings.ContractRequest lodRequest",1)[0]
        ordered(tick, "pauseWrites();", "level = currentLevel;", "scenePublication.clearTerrainFailure();",
                "session.peer().changeInputScene(scenePublication.nextInputScene());",
                "BridgeWire.frame(BridgeWire.WORLD, 21 + metadataBytes).putInt(scenePublication.allocate())",
                "if (!farCache.enqueueWorld(session.peer(), scenePublication, world, dirtyChunks, remoteSave))",
                "return;",
                "scenePublication.acceptedWorld(remoteSave, dirtyChunks && serverLevel != null);",
                "farCache.selectDirty(dirtyChunks ? serverLevel : null, scenePublication.allocated());",
                "publishControlState(minecraft, false);")
        self.assertEqual(self.world.count("scenePublication.acceptedWorld("), 1)
        self.assertEqual(self.cache.count("facts::rejectedWorld"), 1)
        ordered(self.cache, "return enqueueWorldLocked(remote, () -> {", "ByteBuffer worldFrame = world.flip();",
                "connection.sendTerrain(List.of(worldFrame, BridgeWire.apiLights(facts.allocated(), List.of())))",
                "facts::rejectedWorld, () -> DirtyChunkSaves.select(null, 0), remote::unbind",
                "() -> remote.bind(dirtyChunks && remoteSave != null)")
        ordered(self.cache, "synchronized (monitor)", "if (!enqueue.getAsBoolean())",
                "markRejected.run();", "clearDirty.run();", "unbind.run();", "return false;", "bind.run();")

    def test_fallback_revokes_save_and_keeps_publication_facts(self):
        body = self.world.split("private void fallBackToMinecraft(",1)[1].split("public void onServerForcedLook",1)[0]
        ordered(body,"farCache.cacheFallback();","scenePublication.revokeAdvertisedSave();",
                "farCache.suspendPreload();","scenePublication.failTerrain();",
                "session.peer().changeInputScene(scenePublication.nextInputScene());",
                "session.peer().sendTerrain(BridgeWire.frame(BridgeWire.WORLD, 12).putInt(scenePublication.allocate()).putLong(0).flip());",
                "farCache.clearDirty();","clearVisualEffectsIfConnected();","publishControlState(minecraft, false);")
        self.assertNotIn("acceptedWorld(",body)
        self.assertNotIn("rejectedWorld(",body)

    def test_readiness_and_write_authorization_order(self):
        body = self.world.split("private boolean rendererSceneReady(",1)[1].split("public void tick(",1)[0]
        ordered(body,"return peer != null && peer == session.peer() && scenePublication.mayCompareRendererReceipt(level != null)",
                "scenePublication.matchesRendererReceipt(peer.readyScene);","mode.managesWindow(), mode.allowsNewWrites(session.peer())",
                "currentLevel != null && level == currentLevel, rendererSceneReady(session.peer())")
        self.assertIn("return !pending && !terrainFailed && hasLevel && published != 0 && published == allocated;",self.owner)
        self.assertIn("return streaming && (!managed || (foreground && currentScene && ready));",self.owner)

    def test_independent_owner_and_public_api_boundary(self):
        self.assertIn("private final ScenePublication scenePublication",self.world)
        self.assertIn("static final class TerrainPolicy {",self.world)
        self.assertNotIn("import net.minecraft.",self.owner)
        self.assertNotIn("LocalTransport",self.owner)
        self.assertNotIn("volatile",self.owner)
        self.assertEqual(self.owner.count("published = allocated;"),1)
        self.assertEqual(self.owner.count("pending = false;"),1)
        self.assertIn("void connectionChanged() { published = 0; }",self.owner)
        self.assertIn("void pausedWithWorld(boolean hasWorld) { pending |= hasWorld; }",self.owner)

    def test_gradle_task(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifyConnectionAdvertisements', 'verifyScenePublication']",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.ScenePublicationContract'",gradle)

if __name__ == "__main__":
    unittest.main()
