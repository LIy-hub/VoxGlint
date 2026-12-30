"""Source-bound checks for real settings screen/session and rollback ordering."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[1]/"fabric-bridge"
MAIN=ROOT/"src/main/java/dev/minecraftue/bridge"
CORE=ROOT/"src/core/java/dev/minecraftue/bridge"

def ordered(text,*labels):
    pos=0
    for label in labels: pos=text.index(label,pos)+len(label)


class SettingsSessionTests(unittest.TestCase):
    def setUp(self):
        self.screen=(MAIN/"UnrealSettingsScreen.java").read_text()
        self.session=(MAIN/"SettingsSession.java").read_text()
        self.profiles=(MAIN/"VoxGlintProfiles.java").read_text()
        self.tx=(CORE/"SettingsRestoreTransaction.java").read_text()

    def test_session_initialization_and_ui_read_binding(self):
        self.assertIn("private final SettingsSession settings;",self.screen)
        self.assertNotIn("private BridgeSettings bridgeSettings;",self.screen)
        self.assertIn("this.settings = new SettingsSession(minecraft);",self.screen)
        ordered(self.session,"SettingsSession(Minecraft minecraft)", "bridgeSettings = BridgeSettings.read();","initialRelief = bridgeSettings.effectiveRelief();",
                "initialMipmap = minecraft.options.mipmapLevels().get();","quality = BridgeQuality.read();","graphics = BridgeGraphicsSettings.read();",
                "effective = BridgeGraphicsSettings.effective();")
        self.assertIn("if (++tickCounter % 10 == 0)",self.screen)
        self.assertIn("settings.refreshEffective();",self.screen)
        self.assertIn("return settings.effective();",self.screen)
        self.assertNotIn("net.minecraft",self.tx)

    def test_reset_all_restores_previous_settings_if_far_write_fails(self):
        body = self.session.split("void resetAll()", 1)[1].split("\n    }", 1)[0]
        ordered(body, "var previousGraphics = graphics.snapshot();",
                "VoxGlintProfiles.resetAll(graphics, bridgeSettings);",
                "FarTerrainSettings.DEFAULT.save();",
                "throw SettingsRestoreTransaction.compensate(failure, quality::save,",
                "graphics.replaceOverrides(previousGraphics)",
                "quality = BridgeQuality.Startup;", "bridgeSettings = BridgeSettings.DEFAULT;")

    def test_distant_terrain_reset_restores_previous_far_state_if_profile_write_fails(self):
        body = self.session.split("void resetCategory(", 1)[1].split("\n    }", 1)[0]
        ordered(body, "category == Category.DISTANT_TERRAIN",
                "previousFar = FarTerrainSettings.current();", "FarTerrainSettings.DEFAULT.save();",
                "VoxGlintProfiles.reset(",
                "throw SettingsRestoreTransaction.compensate(failure, previousFar::save);",
                "bridgeSettings = nextBridge;")

    def test_per_category_reset_and_partial_failure_order(self):
        ordered(self.session,"void resetCategory(", "BridgeQuality nextQuality = null;","BridgeSettings nextBridge = bridgeSettings;",
                "category == Category.GENERAL","nextQuality = BridgeQuality.Startup;","bridgeSettings.withDisableRayTracing(false)",
                "category == Category.DISTANT_TERRAIN","FarTerrainSettings.DEFAULT.save();","category == Category.MATERIALS",
                "bridgeSettings.debugPanel()", "BridgeSettings.Toggle.STARTUP, TerrainReliefSettings.DEFAULT, true, false,",
                "bridgeSettings.disableRayTracing(), BridgeSettings.DEFAULT_TERRAIN_FILTERING,","BridgeSettings.DEFAULT_TERRAIN_ANISOTROPY",
                "category == Category.PHOTO_ADVANCED","bridgeSettings.withDebugPanel(BridgeSettings.Toggle.STARTUP)",
                "VoxGlintProfiles.reset(nextQuality, graphics, settings, bridgeSettings, nextBridge);",
                "bridgeSettings = nextBridge;","if (nextQuality != null) quality = nextQuality;")
        ordered(self.session,"void resetAll()", "VoxGlintProfiles.resetAll(graphics, bridgeSettings);","FarTerrainSettings.DEFAULT.save();",
                "quality = BridgeQuality.Startup;","bridgeSettings = BridgeSettings.DEFAULT;")
        body=self.screen.split("private void resetCurrentCategory()",1)[1].split("@Override",1)[0]
        ordered(body,"VoxGlintOptionCatalog.settingsForCategory(allOptions, activeCategory)", "settings.resetCategory(activeCategory, categorySettings);",
                "notifyInfo(", "rebuildRows();","catch (IOException e)","notifyError(",
                "private void resetAllSettings()", "settings.resetAll();","notifyInfo(", "rebuildRows();","catch (IOException e)","notifyError(")

    def test_config_write_actual_paths_and_profile_compensation(self):
        ordered(self.session,"void saveQuality(", "VoxGlintProfiles.applyPreset(next, graphics);", "quality = next;",
                "void saveGraphics(","graphics.changeAll(updates);","void saveBridge(", "next.save();","bridgeSettings = next;")
        ordered(self.profiles,"var previous = graphics.snapshot();","SettingsRestoreTransaction.save(saveGraphics::run,",
                "() -> nextBridge != null && !nextBridge.equals(currentBridge)",
                "() -> nextBridge.save(), () -> currentBridge.save(), quality != null,",
                "() -> quality.save(), () -> graphics.replaceOverrides(previous));")
        ordered(self.tx,"saveGraphics.run();","boolean bridgeSaved = false;", "try {","if (bridgeChanged.getAsBoolean())",
                "saveBridge.run();","bridgeSaved = true;", "if (hasQuality) saveQuality.run();",
                "catch (IOException e)","if (bridgeSaved)","restoreBridge.run();","e.addSuppressed(restoreError);",
                "restoreGraphics.run();","e.addSuppressed(restoreError);","throw e;")
        self.assertNotIn("Files.",self.tx)

    def test_close_reload_keeps_original_screen_semantics(self):
        self.assertIn("return !bridgeSettings.effectiveRelief().equals(initialRelief)",self.session)
        self.assertIn("minecraft.options.mipmapLevels().get() != initialMipmap",self.session)
        ordered(self.screen,"public void onClose()","minecraft.options.save();","McClient.setScreen(minecraft, parent);",
                "if (needsResourceReload())","minecraft.reloadResourcePacks();")
        ordered(self.screen,"public void closeForPhoto()","minecraft.options.save();","McClient.setScreen(minecraft, null);")
        body=self.screen.split("public void saveQuality(BridgeQuality next)",1)[1]
        ordered(body,"settings.saveQuality(next);","rebuildRows();","catch (IOException e)","notifyError(")

    def test_gradle_contract(self):
        gradle=(ROOT/"gradle/target.gradle").read_text()
        self.assertIn("'verifySettingsRestoreTransaction'",gradle)
        self.assertIn("mainClass = 'dev.minecraftue.bridge.SettingsRestoreTransactionContract'",gradle)

if __name__=="__main__": unittest.main()
