"""Source integration checks for actual transport and presentation binding owner."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"
CORE=ROOT/"src/core/java/dev/minecraftue/bridge"

def ordered(text,*labels):
    pos=0
    for label in labels: pos=text.index(label,pos)+len(label)

class ConnectionSessionSourceTests(unittest.TestCase):
    def setUp(self):
        self.world=(MAIN/"WorldBridge.java").read_text()
        self.owner=(MAIN/"BridgeConnectionSession.java").read_text()
        self.binding=(CORE/"ConnectionBinding.java").read_text()

    def test_owner_and_lifecycle(self):
        self.assertIn("private final BridgeConnectionSession session",self.world)
        self.assertNotIn("new LocalTransport(",self.world)
        self.assertNotIn("private LocalTransport transport;",self.world)
        self.assertNotIn("private LocalTransport.Connection connection;",self.world)
        self.assertEqual(self.owner.count("new LocalTransport("),2)
        ordered(self.owner,"void start()", "!RendererProcess.autostartEnabled() && binding.transport() == null",
                "binding.setTransport(new LocalTransport(null));", "LocalTransport openSession(", "binding.setTransport(new LocalTransport(renderer));",
                "void endTransport()", "binding.transport().close();", "binding.setTransport(null);")
        ordered(self.world,"void endSession()", "lodCapture.suspendExternalLod(session.peer());", "farCache.endSession();",
                "session.endTransport();", "level = null;", "session.clearControl();", "session.adoptPeer(null);",
                "sceneBridged = false;", "capture.endSessionStreams();")
        ordered(self.world,"public void close()", "lodCapture.suspendExternalLod(session.peer());","farCache.close();",
                "capture.closeStreams();","session.closeTransport();")

    def test_reconnect_phase_order(self):
        ordered(self.owner,"LocalTransport.Connection current(Minecraft minecraft)", "binding.transport() != null && BridgePresentation.legacySingleWindow()",
                "BridgePresentation.updateStartupScreen(minecraft, binding.transport());","binding.transport() == null ? null : binding.transport().current();")
        ordered(self.world,"LocalTransport.Connection ready = session.current(minecraft);","if (session.peer() != ready)",
                "lodCapture.suspendExternalLod(session.peer());","farCache.connectionChanging();","session.adoptPeer(ready);",
                "scenePublication.connectionChanged();","RenderModeController.INSTANCE.connect(ready);","level = null;",
                "session.resetAdvertisements();","lodCapture.resetAdvertised();","session.bindControl(ready);","capture.resetWorldStreams();",
                "session.publishAdvertisements(minecraft, ready);")
        self.assertIn("binding.bindControl(ready, peer -> peer.controlShm,",self.owner)
        self.assertIn("shm -> shm.supports(ControlSharedMemory.CAP_SELECTION_OUTLINE)",self.owner)

    def test_presentation_and_input_permissions(self):
        ordered(self.owner,"LocalTransport.Connection inputConnection()", "mode.managesWindow() && !mode.acceptsRemoteInput(binding.peer())",
                "BridgePresentation.wantsSingleWindow() && !BridgePresentation.isHidden()", "return null;", "return presentationConnection();")
        self.assertIn("mode.managesWindow() ? mode.active() && presentationConnection() != null : inputConnection() != null",self.owner)
        self.assertIn("!RenderModeController.INSTANCE.managesWindow() || RenderModeController.INSTANCE.streams(peer)",self.owner)
        self.assertIn("binding.presentationPeer(peer -> peer.viewport.packedSize() != 0, LocalTransport::current)",self.owner)
        self.assertIn("peer != null && transport != null && hasViewport.test(peer)",self.binding)
        self.assertIn("current.apply(transport) == peer",self.binding)
        self.assertIn("binding.transport().takeCloseRequest() != null && BridgePresentation.isHidden()",self.owner)
        self.assertIn("mode.managesWindow() ? mode.consumeGameClose()",self.world)
        self.assertIn("session.unmanagedCloseRequested()",self.world)

    def test_core_contract_task(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifyConnectionBinding'",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.ConnectionBindingContract'",gradle)

if __name__=="__main__": unittest.main()
