package dev.minecraftue.bridge;

import com.google.gson.GsonBuilder;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.JsonParser;
import com.mojang.logging.LogUtils;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;

record FarTerrainSettings(boolean enabled, boolean autoLoad, int radius,
                          LoadBudget loadBudget, Quality quality, int customDensityPercent, int customMaxVoxelSize) {
    static final int MIN_RADIUS = 32;
    static final int MAX_RADIUS = 512;
    static final int RADIUS_STEP = 16;
    static final int MIN_DENSITY = 50;
    static final int MAX_DENSITY = 200;
    static final FarTerrainSettings DEFAULT = new FarTerrainSettings(
            true, true, 128, LoadBudget.BALANCED, Quality.BALANCED, 100, 16);
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final String FILE_NAME = "minecraftue-clipmap.json";

    private static class Instance {
        static FarTerrainSettings current = read(BridgeSettings.instanceFile(FILE_NAME));
    }

    enum LoadBudget {
        LOW, BALANCED, FAST
    }

    enum Quality {
        PERFORMANCE(75, 16), BALANCED(100, 16), HIGH(150, 8), ULTRA(200, 4), CUSTOM(0, 0);

        final int densityPercent;
        final int maxVoxelSize;

        Quality(int densityPercent, int maxVoxelSize) {
            this.densityPercent = densityPercent;
            this.maxVoxelSize = maxVoxelSize;
        }
    }

    FarTerrainSettings {
        radius = Math.round((float) Math.clamp(radius, MIN_RADIUS, MAX_RADIUS) / RADIUS_STEP) * RADIUS_STEP;
        customDensityPercent = Math.clamp(customDensityPercent, MIN_DENSITY, MAX_DENSITY);
        customMaxVoxelSize = customMaxVoxelSize == 4 || customMaxVoxelSize == 8 ? customMaxVoxelSize : 16;
    }

    static FarTerrainSettings current() {
        return Instance.current;
    }

    void save() throws IOException {
        if (!this.equals(current())) {
            save(BridgeSettings.instanceFile(FILE_NAME));
            Instance.current = this;
        }
    }

    void save(Path path) throws IOException {
        JsonObject json = new JsonObject();
        json.addProperty("enabled", enabled);
        json.addProperty("autoLoad", autoLoad);
        json.addProperty("radius", radius);
        json.addProperty("loadBudget", loadBudget.name().toLowerCase(Locale.ROOT));
        json.addProperty("quality", quality.name().toLowerCase(Locale.ROOT));
        json.addProperty("customDensityPercent", customDensityPercent);
        json.addProperty("customMaxVoxelSize", customMaxVoxelSize);
        BridgeSettings.write(path, new GsonBuilder().setPrettyPrinting().create().toJson(json) + "\n");
    }

    static FarTerrainSettings read(Path path) {
        if (!Files.isRegularFile(path)) {
            return DEFAULT;
        }
        try (var reader = Files.newBufferedReader(path)) {
            var json = JsonParser.parseReader(reader).getAsJsonObject();
            return new FarTerrainSettings(readBoolean(json, "enabled", DEFAULT.enabled),
                    readBoolean(json, "autoLoad", DEFAULT.autoLoad), readInt(json, "radius", DEFAULT.radius),
                    readEnum(json, "loadBudget", DEFAULT.loadBudget),
                    readEnum(json, "quality", DEFAULT.quality),
                    readInt(json, "customDensityPercent", DEFAULT.customDensityPercent),
                    readInt(json, "customMaxVoxelSize", DEFAULT.customMaxVoxelSize));
        } catch (IOException | JsonParseException | IllegalStateException e) {
            LOGGER.warn("Could not read VoxGlint distant terrain settings", e);
            return DEFAULT;
        }
    }

    private static boolean readBoolean(JsonObject json, String name, boolean fallback) {
        var value = json.get(name);
        return value != null && value.isJsonPrimitive() && value.getAsJsonPrimitive().isBoolean()
                ? value.getAsBoolean() : fallback;
    }

    private static int readInt(JsonObject json, String name, int fallback) {
        var value = json.get(name);
        if (value != null && value.isJsonPrimitive() && value.getAsJsonPrimitive().isNumber()) {
            try {
                return value.getAsBigDecimal().intValueExact();
            } catch (ArithmeticException | NumberFormatException ignored) {}
        }
        return fallback;
    }

    private static <E extends Enum<E>> E readEnum(JsonObject json, String name, E fallback) {
        var value = json.get(name);
        if (value != null && value.isJsonPrimitive() && value.getAsJsonPrimitive().isString()) {
            try {
                return Enum.valueOf(fallback.getDeclaringClass(), value.getAsString().strip().toUpperCase(Locale.ROOT));
            } catch (IllegalArgumentException ignored) {}
        }
        return fallback;
    }

    ByteBuffer encode() {
        return BridgeWire.frame(BridgeWire.CLIPMAP_SETTINGS, BridgeWire.CLIPMAP_SETTINGS_BYTES)
                .put((byte) ((enabled ? 1 : 0) | (autoLoad ? 2 : 0)))
                .putShort((short) radius)
                .put((byte) loadBudget.ordinal())
                .put((byte) quality.ordinal())
                .putShort((short) customDensityPercent)
                .put((byte) customMaxVoxelSize)
                .flip();
    }

    int densityPercent() {
        return quality == Quality.CUSTOM ? customDensityPercent : quality.densityPercent;
    }

    int maxVoxelSize() {
        return quality == Quality.CUSTOM ? customMaxVoxelSize : quality.maxVoxelSize;
    }

    boolean hasLargeHighDetailLayout() {
        return radius >= 224 && (densityPercent() > 100 || maxVoxelSize() < 16);
    }

    FarTerrainSettings withEnabled(boolean value) {
        return new FarTerrainSettings(value, autoLoad, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize);
    }

    FarTerrainSettings withAutoLoad(boolean value) {
        return new FarTerrainSettings(enabled, value, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize);
    }

    FarTerrainSettings withRadius(int value) {
        return new FarTerrainSettings(enabled, autoLoad, value, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize);
    }

    FarTerrainSettings withLoadBudget(LoadBudget value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, value, quality,
                customDensityPercent, customMaxVoxelSize);
    }

    FarTerrainSettings withQuality(Quality value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, value,
                customDensityPercent, customMaxVoxelSize);
    }

    FarTerrainSettings withCustomDensityPercent(int value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                value, customMaxVoxelSize);
    }

    FarTerrainSettings withCustomMaxVoxelSize(int value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                customDensityPercent, value);
    }
}
