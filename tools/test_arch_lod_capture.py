"""Source-bound checks for reliable LOD and real Voxy producer ownership."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"
CORE=ROOT/"src/core/java/dev/minecraftue/bridge"


def ordered(text,*labels):
    pos=0
    for label in labels: pos=text.index(label,pos)+len(label)


class LodCaptureSourceTests(unittest.TestCase):
    def setUp(self):
        self.world=(MAIN/"WorldBridge.java").read_text()
        self.owner=(MAIN/"LodCapture.java").read_text()
        self.history=(CORE/"LodPublicationHistory.java").read_text()

    def test_owner_and_reset(self):
        self.assertIn("private final LodCapture lodCapture = new LodCapture();",self.world)
        self.assertNotIn("VoxyClientIngest",self.world)
        self.assertIn("private VoxyClientIngest voxyIngest;",self.owner)
        self.assertEqual(self.world.count("lodCapture.resetAdvertised();"),2)
        self.assertNotIn("net.minecraft",self.history)
        for old in ("advertisedLodRequest","lodRequestSettings","lodRequestNearOption","advertisedNearCenter","nextNearHeartbeatNs"):
            self.assertNotIn(old,self.world)
        self.assertIn("advertisedRequest = null;",self.history)
        self.assertIn("advertisedNearRange = null;",self.history)

    def test_request_then_near_acceptance(self):
        body=self.owner.split("boolean publishContract",1)[1].split("ExternalLodStream updateExternalLod",1)[0]
        ordered(body,"options.renderDistance().get()", "history.request(settings, option, settings::contractRequest)",
                "history.requestChanged(request)", "if (requestChanged)",
                "if (!connection.sendTerrain(request.encode(scene.allocated()))) return false;",
                "history.acceptedRequest(request);", "int vanillaEffective = minecraft.options.getEffectiveRenderDistance();",
                "int effective = advertisements.video().viewDistance();",
                "int server = BridgeMath.clamp(listener.serverChunkRadius, 0, 255);",
                "ChunkPos center = minecraft.player.chunkPosition();", "long now = System.nanoTime();",
                "history.rangeChanged(range)", "history.needsNearState(requestChanged, rangeChanged, center, now)",
                "WorldBridge.DebugStats stats = connection.debugStats;", "stats.scene() == scene.allocated()",
                "if (!connection.sendTerrain(BridgeWire.frame(BridgeWire.LOD_CLIENT_NEAR_STATE, BridgeWire.LOD_CLIENT_NEAR_STATE_BYTES)",
                ".putInt(scene.allocated()).put((byte) effective).put((byte) option).put((byte) server).put((byte) reasons)",
                ".putShort((short) synced).putInt(McWorld.x(center)).putInt(McWorld.z(center)).flip())) return false;",
                "LOGGER.info", "history.acceptedNearState(range, center, now);")
        self.assertIn("now + 1_000_000_000L",self.history)

    def test_host_permissions_and_tick_order(self):
        body=self.world.split("public void tick(",1)[1].split("private void fallBackToMinecraft(",1)[0]
        ordered(body,"publishControlState(minecraft, true);","level == null || scenePublication.terrainFailed() || session.advertisements().video() == null",
                "lodCapture.updateVoxyIngest(minecraft, level, sceneBridged, scenePublication);",
                "session.peer().controlShm.supports(ControlSharedMemory.CAP_LOD_CONTRACT)",
                "!lodCapture.publishContract(minecraft, listener, farTerrain, session.peer(), scenePublication, session.advertisements())",
                "return;", "lodCapture.updateExternalLod(minecraft, currentTexture, farTerrain, session.peer(), level, scenePublication, session.advertisements())",
                "if (mayWrite && mayStartWrites(streaming, currentLevel)", "scenePublication.preload()",
                "externalLod.pausesBuiltinPrefetch(scenePublication.allocated())",
                "farCache.publish(session.peer(), scenePublication.allocated());")
        # Renderer ownership remains gated in host by presentation + same world + ready scene.
        self.assertIn("boolean externallyOwned = sceneBridged && level == minecraft.level && externalLod != null",self.world)
        self.assertIn("peer.readyScene == scenePublication.allocated() && externalLod.ownsScene(scenePublication.allocated())",self.world)

    def test_actual_voxy_lifecycle_order(self):
        ordered(self.owner,"void suspendExternalLod(","if (voxyIngest != null) voxyIngest.clear();",
                "if (connection != null)", "var stream = connection.externalLod();", "if (stream != null) stream.suspend();",
                "if (ExternalLodHooks.renderOwned()) ExternalLodHooks.nativeOwnership(false);")
        ordered(self.owner,"void updateVoxyIngest(","if (!sceneBridged || minecraft.level != level || !ExternalLodHooks.voxyIngestHooked())",
                "if (voxyIngest != null) voxyIngest.clear();","return;","if (voxyIngest == null) voxyIngest = new VoxyClientIngest();",
                "var cameraEntity = minecraft.getCameraEntity();", "voxyIngest.tick(level,")
        self.assertIn("if (voxyIngest != null && chunk.getLevel() instanceof ClientLevel clientLevel)",self.owner)
        self.assertIn("if (voxyIngest != null) voxyIngest.sectionChanged(level, SectionPos.asLong(pos));",self.owner)
        ordered(self.world,"public void blockChanged(", "farCache.changed(changedLevel,", "capture.blockChanged", "lodCapture.blockChanged")
        ordered(self.world,"public void lightChanged(", "farCache.changed(changedLevel,", "capture.lightChanged", "lodCapture.lightChanged")
        ordered(self.world,"public void chunkReplaced(", "farCache.changed(chunk);", "capture.chunkReplaced(chunk);", "lodCapture.chunkChanged(chunk);")
        ordered(self.world,"public void chunkBiomesChanged(", "capture.chunkReplaced(chunk);", "farCache.changed(chunk);", "lodCapture.chunkChanged(chunk);")
        ordered(self.world,"public void chunkDropped(", "farCache.dropped(changedLevel, pos);","lodCapture.chunkDropped(changedLevel, pos);",
                "if (level != changedLevel) return;")

    def test_gradle_task(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifyLodPublicationHistory'",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.LodPublicationHistoryContract'",gradle)

if __name__=="__main__": unittest.main()
