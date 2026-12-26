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
                          LoadBudget loadBudget, Quality quality, int customDensityPercent, int customMaxVoxelSize,
                          int requestedNearRd, ExecutionPolicy executionPolicy, boolean allLodTextures, Source source,
                          boolean generateUnexplored, boolean cacheMultiplayer) {
    static final int MIN_RADIUS = 32;
    static final int MAX_RADIUS = 512;
    static final int RADIUS_STEP = 16;
    static final int MIN_DENSITY = 50;
    static final int MAX_DENSITY = 200;
    static final FarTerrainSettings DEFAULT = new FarTerrainSettings(
            true, true, 128, LoadBudget.BALANCED, Quality.BALANCED, 100, 16);
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final String FILE_NAME = "minecraftue-clipmap.json";
    private static final String NEAR_RD_PROPERTY = "minecraftue.clipmap.requestedNearRd";
    private static final String POLICY_PROPERTY = "minecraftue.clipmap.executionPolicy";

    enum ExecutionPolicy { GAME_MODE, STRICT_CAPTURE_MODE }

    enum ConfigSource { MINECRAFT_OPTIONS_OR_DEFAULT, JSON, CLIENT_CLI }

    enum Source { AUTO, BUILTIN, VOXY, DH }

    record ContractRequest(ExecutionPolicy policy, int nearRd, int radius, int density, int maxVoxel,
                           ConfigSource nearSource, ConfigSource policySource) {
        int strictMaxVoxel() {
            return policy == ExecutionPolicy.STRICT_CAPTURE_MODE ? maxVoxel : 0;
        }

        ByteBuffer encode(int epoch) {
            return BridgeWire.frame(BridgeWire.LOD_CONTRACT_REQUEST, BridgeWire.LOD_CONTRACT_REQUEST_BYTES)
                    .putInt(epoch).put((byte) policy.ordinal()).put((byte) nearRd).putShort((short) radius)
                    .putShort((short) density).put((byte) maxVoxel)
                    .put((byte) (nearSource.ordinal() | (policySource.ordinal() << 2))).flip();
        }
    }

    private static class Instance {
        static FarTerrainSettings current = read(BridgeSettings.instanceFile(FILE_NAME));
        static final int cliNearRd = readCliNearRd(System.getProperty(NEAR_RD_PROPERTY));
        static final ExecutionPolicy cliPolicy = readCliPolicy(System.getProperty(POLICY_PROPERTY));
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
        radius = Math.round((float) BridgeMath.clamp(radius, MIN_RADIUS, MAX_RADIUS) / RADIUS_STEP) * RADIUS_STEP;
        customDensityPercent = BridgeMath.clamp(customDensityPercent, MIN_DENSITY, MAX_DENSITY);
        customMaxVoxelSize = customMaxVoxelSize == 4 || customMaxVoxelSize == 8 ? customMaxVoxelSize : 16;
        requestedNearRd = validNearRd(requestedNearRd) ? requestedNearRd : 0;
    }

    FarTerrainSettings(boolean enabled, boolean autoLoad, int radius, LoadBudget loadBudget, Quality quality,
                       int customDensityPercent, int customMaxVoxelSize) {
        this(enabled, autoLoad, radius, loadBudget, quality, customDensityPercent, customMaxVoxelSize, 0, null, false, Source.AUTO, false, false);
    }

    FarTerrainSettings(boolean enabled, boolean autoLoad, int radius, LoadBudget loadBudget, Quality quality,
                       int customDensityPercent, int customMaxVoxelSize, int requestedNearRd,
                       ExecutionPolicy executionPolicy, boolean allLodTextures) {
        this(enabled, autoLoad, radius, loadBudget, quality, customDensityPercent, customMaxVoxelSize,
                requestedNearRd, executionPolicy, allLodTextures, Source.AUTO, false, false);
    }

    static FarTerrainSettings current() {
        return Instance.current;
    }

    void save() throws IOException {
        if (!this.equals(current())) {
            save(BridgeSettings.instanceFile(FILE_NAME));
            Instance.current = this;
            if (!allowsGeneration()) IntegratedChunkPreloader.suspend();
            if (!allowsCache(true)) WorldBridge.INSTANCE.remoteCache().suspend();
        }
    }

    void save(Path path) throws IOException {
        JsonObject json = new JsonObject();
        json.addProperty("enabled", enabled);
        json.addProperty("autoLoad", autoLoad);
        json.addProperty("generateUnexplored", generateUnexplored);
        json.addProperty("cacheMultiplayer", cacheMultiplayer);
        json.addProperty("radius", radius);
        json.addProperty("loadBudget", loadBudget.name().toLowerCase(Locale.ROOT));
        json.addProperty("quality", quality.name().toLowerCase(Locale.ROOT));
        json.addProperty("customDensityPercent", customDensityPercent);
        json.addProperty("customMaxVoxelSize", customMaxVoxelSize);
        json.addProperty("allLodTextures", allLodTextures);
        json.addProperty("source", source.name().toLowerCase(Locale.ROOT));
        if (requestedNearRd != 0) json.addProperty("requestedNearRd", requestedNearRd);
        if (executionPolicy != null) json.addProperty("executionPolicy",
                executionPolicy == ExecutionPolicy.STRICT_CAPTURE_MODE ? "StrictCaptureMode" : "GameMode");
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
                    readInt(json, "customMaxVoxelSize", DEFAULT.customMaxVoxelSize), readInt(json, "requestedNearRd", 0),
                    json.has("executionPolicy") && json.get("executionPolicy").isJsonPrimitive()
                            ? parsePolicy(json.get("executionPolicy").getAsString()) : null,
                    readBoolean(json, "allLodTextures", DEFAULT.allLodTextures),
                    readEnum(json, "source", DEFAULT.source),
                    readBoolean(json, "generateUnexplored", false),
                    readBoolean(json, "cacheMultiplayer", false));
        } catch (IOException | JsonParseException | IllegalStateException e) {
            LOGGER.warn("Could not read VoxGlint distant terrain settings", e);
            return DEFAULT;
        }
    }

    private static boolean validNearRd(int value) {
        return value >= 2 && value <= BridgeWire.MAX_VIEW_DISTANCE;
    }

    private static int readCliNearRd(String value) {
        if (value == null) return 0;
        try {
            int rd = Integer.parseInt(value);
            if (validNearRd(rd)) return rd;
        } catch (NumberFormatException ignored) {}
        LOGGER.warn("Ignoring invalid -D{}={}", NEAR_RD_PROPERTY, value);
        return 0;
    }

    private static ExecutionPolicy parsePolicy(String value) {
        return switch (value.strip().toLowerCase(Locale.ROOT)) {
            case "gamemode", "game" -> ExecutionPolicy.GAME_MODE;
            case "strictcapturemode", "strictcapture" -> ExecutionPolicy.STRICT_CAPTURE_MODE;
            default -> null;
        };
    }

    private static ExecutionPolicy readCliPolicy(String value) {
        if (value == null) return null;
        ExecutionPolicy policy = parsePolicy(value);
        if (policy == null) LOGGER.warn("Ignoring invalid -D{}={}", POLICY_PROPERTY, value);
        return policy;
    }

    ContractRequest contractRequest(int minecraftNearRd) {
        return contractRequest(minecraftNearRd, Instance.cliNearRd, Instance.cliPolicy);
    }

    ContractRequest contractRequest(int minecraftNearRd, int cliNearRd, ExecutionPolicy cliPolicy) {
        ConfigSource nearSource = validNearRd(cliNearRd) ? ConfigSource.CLIENT_CLI
                : requestedNearRd != 0 ? ConfigSource.JSON : ConfigSource.MINECRAFT_OPTIONS_OR_DEFAULT;
        int nearRd = switch (nearSource) {
            case CLIENT_CLI -> cliNearRd;
            case JSON -> requestedNearRd;
            case MINECRAFT_OPTIONS_OR_DEFAULT -> BridgeMath.clamp(minecraftNearRd, 2, BridgeWire.MAX_VIEW_DISTANCE);
        };
        ConfigSource policySource = cliPolicy != null ? ConfigSource.CLIENT_CLI
                : executionPolicy != null ? ConfigSource.JSON : ConfigSource.MINECRAFT_OPTIONS_OR_DEFAULT;
        ExecutionPolicy policy = cliPolicy != null ? cliPolicy
                : executionPolicy != null ? executionPolicy : ExecutionPolicy.GAME_MODE;
        return new ContractRequest(policy, nearRd, radius, densityPercent(), maxVoxelSize(), nearSource, policySource);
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
                .put((byte) ((enabled ? 1 : 0) | (autoLoad ? 2 : 0) | (allLodTextures ? 4 : 0)))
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

    // Local side effects are never inferred from the renderer flags or old quality presets.
    FarTerrainSettings withGeneration(boolean value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source,
                value, cacheMultiplayer);
    }

    FarTerrainSettings withMultiplayerCache(boolean value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source,
                generateUnexplored, value);
    }

    boolean allowsGeneration() {
        return enabled && autoLoad && generateUnexplored;
    }

    boolean allowsCache(boolean sessionStreaming) {
        return enabled && cacheMultiplayer && sessionStreaming;
    }

    FarTerrainSettings withEnabled(boolean value) {
        return new FarTerrainSettings(value, autoLoad, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withAutoLoad(boolean value) {
        return new FarTerrainSettings(enabled, value, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withRadius(int value) {
        return new FarTerrainSettings(enabled, autoLoad, value, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withLoadBudget(LoadBudget value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, value, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withQuality(Quality value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, value,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withCustomDensityPercent(int value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                value, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withCustomMaxVoxelSize(int value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                customDensityPercent, value, requestedNearRd, executionPolicy, allLodTextures, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withAllLodTextures(boolean value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, value, source, generateUnexplored, cacheMultiplayer);
    }

    FarTerrainSettings withSource(Source value) {
        return new FarTerrainSettings(enabled, autoLoad, radius, loadBudget, quality,
                customDensityPercent, customMaxVoxelSize, requestedNearRd, executionPolicy, allLodTextures, value, generateUnexplored, cacheMultiplayer);
    }
}
