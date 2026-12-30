"""Source-bound integration guards; no native cache/region disk I/O is performed."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"


def ordered(text,*labels):
    pos=0
    for label in labels:
        pos=text.index(label,pos)+len(label)


class FarCacheLifecycleTests(unittest.TestCase):
    def setUp(self):
        self.world=(MAIN/"WorldBridge.java").read_text()
        self.owner=(MAIN/"FarCacheLifecycle.java").read_text()

    def test_real_remote_owner_and_narrow_stats(self):
        self.assertIn("private final RemoteChunkCache remote = new RemoteChunkCache();",self.owner)
        self.assertNotIn("new RemoteChunkCache()",self.world)
        self.assertNotIn("RemoteChunkCache remoteCache()",self.world)
        self.assertIn("RemoteChunkCache.Stats remoteCacheStats()",self.world)
        self.assertIn("WorldBridge.INSTANCE.remoteCacheStats()", (MAIN/"VoxGlintOptionCatalog.java").read_text())

    def test_pause_reconnect_close_end_not_streaming_and_fallback(self):
        ordered(self.owner,"void pauseWrites()", "IntegratedChunkPreloader.suspend();", "remote.pause();")
        ordered(self.owner,"void connectionChanging()", "remote.unbind();", "pauseWrites();")
        ordered(self.owner,"void endSession()", "remote.unbind();", "IntegratedChunkPreloader.suspend();", "remote.suspend();")
        ordered(self.owner,"void close()", "IntegratedChunkPreloader.suspend();", "remote.close();")
        ordered(self.owner,"void notStreaming()", "DirtyChunkSaves.select(null, 0);", "remote.unbind();", "IntegratedChunkPreloader.suspend();")
        ordered(self.owner,"void cacheFallback()", "remote.unbind();", "remote.suspend();")
        ordered(self.world,"void endSession()", "lodCapture.suspendExternalLod(session.peer());","farCache.endSession();", "session.endTransport();",
                "level = null;", "session.adoptPeer(null);", "capture.endSessionStreams();", "farCache.clearDirty();")
        ordered(self.world,"if (session.peer() != ready)", "lodCapture.suspendExternalLod(session.peer());","farCache.connectionChanging();","session.adoptPeer(ready);")

    def test_permission_calculation_before_cache_and_preload(self):
        ordered(self.world,"boolean mayWrite = mayStartWrites(streaming, currentLevel);",
                "if (!mayWrite) farCache.suspendPreload();", "boolean useCache =", "farCache.tick(minecraft, useCache, mayWrite);")
        self.assertIn("remote.tick(minecraft, RemoteChunkCache.Access.forSession(useCache, mayWrite));",self.owner)
        ordered(self.world,"if (mayWrite && mayStartWrites(streaming, currentLevel)", "scenePublication.preload()",
                "!externalLod.pausesBuiltinPrefetch(scenePublication.allocated())", "farCache.requestPreload", "farCache.suspendPreload();",
                "farCache.publish(session.peer(), scenePublication.allocated());")
        ordered(self.owner,"void publish(", "DirtyChunkSaves.publish(connection, scene);", "remote.publish(connection, scene);")

    def test_cache_change_hooks_keep_order(self):
        ordered(self.world,"public void blockChanged(", "farCache.changed(changedLevel, SectionPos.of(pos).chunk());", "capture.blockChanged")
        ordered(self.world,"public void lightChanged(", "farCache.changed(changedLevel, section.chunk());", "capture.lightChanged")
        ordered(self.world,"public void chunkReplaced(", "farCache.changed(chunk);", "capture.chunkReplaced(chunk);")
        ordered(self.world,"public void chunkBiomesChanged(", "capture.chunkReplaced(chunk);","farCache.changed(chunk);")
        ordered(self.world,"public void chunkDropped(", "farCache.dropped(changedLevel, pos);", "lodCapture.chunkDropped(changedLevel, pos);", "if (level != changedLevel) return;")

    def test_transaction_uses_worker_monitor_no_extra_lock(self):
        self.assertNotIn("synchronized (this)",self.owner)
        ordered(self.owner,"enqueueWorldLocked(remote,","ByteBuffer worldFrame = world.flip();",
                "connection.sendTerrain(List.of(worldFrame, BridgeWire.apiLights(facts.allocated(), List.of())))",
                "facts::rejectedWorld, () -> DirtyChunkSaves.select(null, 0), remote::unbind",
                "() -> remote.bind(dirtyChunks && remoteSave != null)")
        ordered(self.owner,"synchronized (monitor)", "if (!enqueue.getAsBoolean())",
                "markRejected.run();", "clearDirty.run();", "unbind.run();", "return false;", "bind.run();")

if __name__=="__main__": unittest.main()
