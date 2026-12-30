"""Source integration guards for actual near/dynamic capture and environment producer."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"
CORE=ROOT/"src/core/java/dev/minecraftue/bridge"

def ordered(text,*labels):
    pos=0
    for label in labels: pos=text.index(label,pos)+len(label)


class SceneCaptureTests(unittest.TestCase):
    def setUp(self):
        self.world=(MAIN/"WorldBridge.java").read_text()
        self.capture=(MAIN/"SceneCapture.java").read_text()
        self.history=(CORE/"SceneCaptureHistory.java").read_text()

    def test_actual_producer_ownership_and_comparison(self):
        self.assertIn("private final SceneCapture capture = new SceneCapture();",self.world)
        for cls in ("SceneMeshStream","ClipmapMaterialResolver","SceneEffectsStream","DynamicSceneStream",
                    "BeaconSceneStream","PrecipitationGridStream","WaterGridStream","LightningStream"):
            self.assertNotIn("new "+cls+"(",self.world)
            args = "(waterGrid)" if cls == "SceneMeshStream" else "()"
            self.assertEqual(self.capture.count("new "+cls+args),1)
        ordered(self.capture, "new WaterGridStream()", "new SceneMeshStream(waterGrid)")
        ordered(self.world, "capture.beginWaterGrid(", "CAP_FLUID_TOPOLOGY", "CAP_FLUID_REVISIONS")
        self.assertIn("waterGrid.beginScene(topology, revisions)",self.capture)
        self.assertNotIn("net.minecraft",self.history)
        self.assertIn("modelSource != models || atlasSource != atlas || !options.equals(meshOptions)",self.history)
        self.assertIn("currentLevel != null && capture.basisChanged(currentModels, currentTexture, currentOptions)",self.world)

    def test_distinct_lifecycle_and_start_order(self):
        def between(a,b):return self.capture.split(a,1)[1].split(b,1)[0]
        ordered(between("void resetWorldStreams()","void endSessionStreams()"),"terrain.reset();","effects.reset();",
                "dynamic.reset();","beacons.reset();","precipitation.reset();","waterGrid.reset();","lightning.reset();")
        end=between("void endSessionStreams()","void closeStreams()")
        ordered(end,"terrain.reset();","dynamic.reset();","beacons.reset();")
        self.assertNotIn("effects.reset()",end)
        close=between("void closeStreams()","void fallbackStreams()")
        ordered(close,"terrain.close();","dynamic.reset();","beacons.reset();")
        self.assertNotIn("effects.reset()",close)
        fallback=between("void fallbackStreams()","void resetEnvironment()")
        ordered(fallback,"terrain.reset();","effects.reset();","dynamic.reset();","beacons.reset();")
        self.assertNotIn("precipitation.reset()",fallback)
        ordered(self.capture,"void start(","CAP_EXTENDED_ATLAS","terrain.start(minecraft, currentLevel, currentAtlas,",
                "CAP_STAINED_GLASS","CAP_TERRAIN_EDIT_BATCH","dynamic.configure(","terrain.blockAtlasLayout()","dynamic.trackBlockAtlas(")
        ordered(self.world,"scenePublication.acceptedWorld(remoteSave", "farCache.selectDirty(", "publishControlState(minecraft, false);",
                "if (level != null)", "capture.start(minecraft, currentLevel, currentAtlas, session, profiles);")
        ordered(self.world,"level = currentLevel;","capture.selectBasis(", "capture.resetWorldStreams();",
                "compiledSectionNotified = false;", "lodCapture.resetAdvertised();","scenePublication.clearTerrainFailure();",
                "capture.resetEnvironment();")

    def test_tick_order_and_ack_gate(self):
        ordered(self.capture,"void tick(Minecraft minecraft","if (!clipmapMaterials.tick(",") return;",
                "Vec3 eye = minecraft.player.getEyePosition();","if (session.peer().readyScene == scene.allocated())",
                "effects.tick(","waterGrid.tick(","precipitation.tick(","lightning.tick(","beacons.tick(","terrain.tick(")
        ordered(self.world,"farCache.publish(session.peer(), scenePublication.allocated());","capture.requestEnvironmentSample();",
                "if (!compiledSectionNotified","capture.tick(minecraft, level, session, scenePublication);")
        ordered(self.world,"boolean ready = !scenePublication.pending()","rendererSceneReady(peer)",
                "mode.managesWindow() ? mode.streams(peer) : inputConnection() != null","capture.publishReadyEdit(peer, scenePublication.allocated(), minecraft.level);",
                "mode.update(minecraft, peer, scenePublication.published(), ready);")

    def test_environment_pending_and_coalesced_wire(self):
        ordered(self.capture,"void captureEnvironment(","!history.environmentSamplePending() || session.peer() == null || level == null || client.level != level",
                "scene.terrainFailed() || !state.initialized || state.isPanoramicMode","return;","history.consumeEnvironmentSample();",
                "CAP_NETHER_ATMOSPHERE","terrain.fluids().eyeFluid(level, camera, state)", "EnvironmentState.sample(client, level, camera, state, partialTick, eyeProfile)",
                "history.environmentChanged(environment, extended) || eyeProfile != advertisedEyeProfile", "session.peer().sendEnvironment(environment.encode(scene.allocated(), extended, eyeProfile));", "advertisedEyeProfile = eyeProfile;",
                "history.environmentSent(environment, extended);")
        self.assertIn("!environment.equals(advertisedEnvironment) || extended != advertisedExtended",self.history)

    def test_dynamic_permission_and_hooks(self):
        ordered(self.world,"public void captureDynamic(","sceneBridged && !scenePublication.terrainFailed() && session.peer() != null",
                "minecraft.level == level","session.peer().readyScene == scenePublication.allocated()","result = \"capture-error\";",
                "capture.captureDynamic(","result = \"bridge-frame\";")
        ordered(self.world,"public void blockChanged(","farCache.changed(changedLevel,", "capture.blockChanged(changedLevel, pos);",
                "lodCapture.blockChanged(changedLevel, pos);","if (level == changedLevel)", "capture.blockWeatherChanged(pos);")
        ordered(self.world,"public void chunkReplaced(","farCache.changed(chunk);", "capture.chunkReplaced(chunk);",
                "lodCapture.chunkChanged(chunk);","if (level == chunk.getLevel())", "capture.chunkWeatherChanged(chunk.getPos());")
        ordered(self.world,"public void chunkBiomesChanged(","capture.chunkReplaced(chunk);", "farCache.changed(chunk);",
                "lodCapture.chunkChanged(chunk);","if (level == chunk.getLevel())", "capture.chunkWeatherChanged(chunk.getPos());")
        ordered(self.world,"public void chunkDropped(","farCache.dropped(changedLevel, pos);", "lodCapture.chunkDropped(changedLevel, pos);",
                "if (level != changedLevel) return;", "capture.chunkDropped(pos);")
        ordered(self.capture,"void blockWeatherChanged(","precipitation.blockChanged(pos);","waterGrid.blockChanged(pos);")
        ordered(self.capture,"void chunkWeatherChanged(","precipitation.chunkReplaced(pos);","waterGrid.chunkChanged(pos, false);")
        ordered(self.capture,"void chunkDropped(","terrain.chunkDropped(pos);","precipitation.chunkDropped(pos);","waterGrid.chunkChanged(pos, true);")

    def test_gradle_contract(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifySceneCaptureHistory'",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.SceneCaptureHistoryContract'",gradle)

if __name__=="__main__": unittest.main()
