package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;

import java.io.IOException;
import java.util.Map;
import java.util.Set;

import static dev.minecraftue.bridge.BridgeGraphicsSettings.Setting;
import static dev.minecraftue.bridge.VoxGlintOptionCatalog.Category;

/** Screen-lifetime settings state and actual persistence operations; no UI callbacks. */
final class SettingsSession {
    private final TerrainReliefSettings initialRelief;
    private final int initialMipmap;
    private BridgeSettings bridgeSettings;
    private BridgeQuality quality;
    private final BridgeGraphicsSettings graphics;
    private Map<String, String> effective;

    SettingsSession(Minecraft minecraft) {
        bridgeSettings = BridgeSettings.read();
        initialRelief = bridgeSettings.effectiveRelief();
        initialMipmap = minecraft.options.mipmapLevels().get();
        quality = BridgeQuality.read();
        graphics = BridgeGraphicsSettings.read();
        effective = BridgeGraphicsSettings.effective();
    }

    BridgeSettings bridge() { return bridgeSettings; }
    BridgeQuality quality() { return quality; }
    BridgeGraphicsSettings graphics() { return graphics; }
    Map<String, String> effective() { return effective; }
    void setQuality(BridgeQuality next) { quality = next; }
    void setBridge(BridgeSettings next) { bridgeSettings = next; }
    void refreshEffective() { effective = BridgeGraphicsSettings.effective(); }

    boolean needsResourceReload(Minecraft minecraft) {
        return !bridgeSettings.effectiveRelief().equals(initialRelief)
                || minecraft.options.mipmapLevels().get() != initialMipmap;
    }

    void resetCategory(Category category, Set<Setting> settings) throws IOException {
        BridgeQuality nextQuality = null;
        BridgeSettings nextBridge = bridgeSettings;
        FarTerrainSettings previousFar = null;
        if (category == Category.GENERAL) {
            nextQuality = BridgeQuality.Startup;
            nextBridge = bridgeSettings.withDisableRayTracing(false);
        } else if (category == Category.DISTANT_TERRAIN) {
            previousFar = FarTerrainSettings.current();
            FarTerrainSettings.DEFAULT.save();
        } else if (category == Category.MATERIALS) {
            nextBridge = new BridgeSettings(bridgeSettings.debugPanel(),
                    BridgeSettings.Toggle.STARTUP, TerrainReliefSettings.DEFAULT, true, false,
                    bridgeSettings.disableRayTracing(), BridgeSettings.DEFAULT_TERRAIN_FILTERING,
                    BridgeSettings.DEFAULT_TERRAIN_ANISOTROPY);
        } else if (category == Category.PHOTO_ADVANCED) {
            nextBridge = bridgeSettings.withDebugPanel(BridgeSettings.Toggle.STARTUP);
        }
        try {
            VoxGlintProfiles.reset(nextQuality, graphics, settings, bridgeSettings, nextBridge);
        } catch (IOException failure) {
            if (previousFar == null) throw failure;
            throw SettingsRestoreTransaction.compensate(failure, previousFar::save);
        }
        bridgeSettings = nextBridge;
        if (nextQuality != null) quality = nextQuality;
    }

    void resetAll() throws IOException {
        var previousGraphics = graphics.snapshot();
        VoxGlintProfiles.resetAll(graphics, bridgeSettings);
        try {
            FarTerrainSettings.DEFAULT.save();
        } catch (IOException failure) {
            // The profile writes have committed, but the screen still owns the old values.
            throw SettingsRestoreTransaction.compensate(failure, quality::save,
                    () -> { if (!bridgeSettings.equals(BridgeSettings.DEFAULT)) bridgeSettings.save(); },
                    () -> graphics.replaceOverrides(previousGraphics));
        }
        quality = BridgeQuality.Startup;
        bridgeSettings = BridgeSettings.DEFAULT;
    }

    void saveQuality(BridgeQuality next) throws IOException {
        VoxGlintProfiles.applyPreset(next, graphics);
        quality = next;
    }

    void saveGraphics(Map<Setting, Integer> updates) throws IOException { graphics.changeAll(updates); }

    void saveBridge(BridgeSettings next) throws IOException {
        next.save();
        bridgeSettings = next;
    }

    void saveFarTerrain(FarTerrainSettings next) throws IOException { next.save(); }
}
