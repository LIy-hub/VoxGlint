package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.Logger;

import java.io.IOException;
import java.io.StringReader;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Locale;
import java.util.Properties;

record BridgeSettings(int hudMaxFps, Toggle debugPanel, Toggle gradientNormals, TerrainReliefSettings relief,
                      boolean connectedGlass, boolean cullInnerLeaves, boolean disableRayTracing,
                      TerrainFiltering terrainFiltering, int terrainAnisotropy) {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final String SETTINGS_FILE = "minecraftue-settings.properties";
    static final String QUALITY_FILE = "minecraftue-quality.txt";
    static final TerrainFiltering DEFAULT_TERRAIN_FILTERING = TerrainFiltering.ANISOTROPIC;
    static final int DEFAULT_TERRAIN_ANISOTROPY = 8;
    static final BridgeSettings DEFAULT = new BridgeSettings(0, Toggle.STARTUP, Toggle.STARTUP,
            TerrainReliefSettings.DEFAULT);
    private static volatile boolean cachedConnectedGlass = true;
    private static volatile boolean cachedCullInnerLeaves = false;
    private static volatile TerrainFiltering cachedTerrainFiltering = DEFAULT_TERRAIN_FILTERING;
    private static volatile int cachedTerrainAnisotropy = DEFAULT_TERRAIN_ANISOTROPY;

    BridgeSettings {
        terrainFiltering = terrainFiltering == null ? DEFAULT_TERRAIN_FILTERING : terrainFiltering;
        terrainAnisotropy = sanitizeAnisotropy(terrainAnisotropy);
    }

    BridgeSettings(int hudMaxFps, Toggle debugPanel, Toggle gradientNormals, TerrainReliefSettings relief) {
        this(hudMaxFps, debugPanel, gradientNormals, relief, true, false, false,
                DEFAULT_TERRAIN_FILTERING, DEFAULT_TERRAIN_ANISOTROPY);
    }

    BridgeSettings(int hudMaxFps, Toggle debugPanel, Toggle gradientNormals, TerrainReliefSettings relief,
                   boolean connectedGlass) {
        this(hudMaxFps, debugPanel, gradientNormals, relief, connectedGlass, false, false,
                DEFAULT_TERRAIN_FILTERING, DEFAULT_TERRAIN_ANISOTROPY);
    }

    BridgeSettings(int hudMaxFps, Toggle debugPanel, Toggle gradientNormals, TerrainReliefSettings relief,
                   boolean connectedGlass, boolean cullInnerLeaves) {
        this(hudMaxFps, debugPanel, gradientNormals, relief, connectedGlass, cullInnerLeaves, false,
                DEFAULT_TERRAIN_FILTERING, DEFAULT_TERRAIN_ANISOTROPY);
    }

    BridgeSettings(int hudMaxFps, Toggle debugPanel, Toggle gradientNormals, TerrainReliefSettings relief,
                   boolean connectedGlass, boolean cullInnerLeaves, boolean disableRayTracing) {
        this(hudMaxFps, debugPanel, gradientNormals, relief, connectedGlass, cullInnerLeaves, disableRayTracing,
                DEFAULT_TERRAIN_FILTERING, DEFAULT_TERRAIN_ANISOTROPY);
    }

    BridgeSettings withHudMaxFps(int value) {
        return new BridgeSettings(value, debugPanel, gradientNormals, relief, connectedGlass, cullInnerLeaves,
                disableRayTracing, terrainFiltering, terrainAnisotropy);
    }

    BridgeSettings withDebugPanel(Toggle value) {
        return new BridgeSettings(hudMaxFps, value, gradientNormals, relief, connectedGlass, cullInnerLeaves,
                disableRayTracing, terrainFiltering, terrainAnisotropy);
    }

    BridgeSettings withGradientNormalsAndRelief(Toggle toggle, TerrainReliefSettings nextRelief) {
        return new BridgeSettings(hudMaxFps, debugPanel, toggle, nextRelief, connectedGlass, cullInnerLeaves,
                disableRayTracing, terrainFiltering, terrainAnisotropy);
    }

    BridgeSettings withRelief(TerrainReliefSettings nextRelief) {
        return new BridgeSettings(hudMaxFps, debugPanel, gradientNormals, nextRelief, connectedGlass, cullInnerLeaves,
                disableRayTracing, terrainFiltering, terrainAnisotropy);
    }

    BridgeSettings withConnectedGlass(boolean value) {
        return new BridgeSettings(hudMaxFps, debugPanel, gradientNormals, relief, value, cullInnerLeaves,
                disableRayTracing, terrainFiltering, terrainAnisotropy);
    }

    BridgeSettings withCullInnerLeaves(boolean value) {
        return new BridgeSettings(hudMaxFps, debugPanel, gradientNormals, relief, connectedGlass, value,
                disableRayTracing, terrainFiltering, terrainAnisotropy);
    }

    BridgeSettings withDisableRayTracing(boolean value) {
        return new BridgeSettings(hudMaxFps, debugPanel, gradientNormals, relief, connectedGlass, cullInnerLeaves,
                value, terrainFiltering, terrainAnisotropy);
    }

    BridgeSettings withTerrainFiltering(TerrainFiltering value) {
        return new BridgeSettings(hudMaxFps, debugPanel, gradientNormals, relief, connectedGlass, cullInnerLeaves,
                disableRayTracing, value, terrainAnisotropy);
    }

    BridgeSettings withTerrainAnisotropy(int value) {
        return new BridgeSettings(hudMaxFps, debugPanel, gradientNormals, relief, connectedGlass, cullInnerLeaves,
                disableRayTracing, terrainFiltering, value);
    }

    enum Toggle {
        STARTUP, ON, OFF;

        static Toggle parse(String value, Toggle fallback) {
            return switch (value.strip().toLowerCase(Locale.ROOT)) {
                case "on" -> ON;
                case "off" -> OFF;
                case "startup" -> STARTUP;
                default -> fallback;
            };
        }
    }

    enum TerrainFiltering {
        NONE(0, "none"),
        RGSS(1, "rgss"),
        ANISOTROPIC(2, "anisotropic");

        final int wireValue;
        final String key;

        TerrainFiltering(int wireValue, String key) {
            this.wireValue = wireValue;
            this.key = key;
        }

        static TerrainFiltering parse(String value, TerrainFiltering fallback) {
            if (value == null) {
                return fallback;
            }
            return switch (value.strip().toLowerCase(Locale.ROOT)) {
                case "none", "off", "0" -> NONE;
                case "rgss", "1" -> RGSS;
                case "anisotropic", "aniso", "2" -> ANISOTROPIC;
                default -> fallback;
            };
        }

        static TerrainFiltering fromWire(int wireValue) {
            return switch (wireValue) {
                case 0 -> NONE;
                case 1 -> RGSS;
                default -> ANISOTROPIC;
            };
        }
    }

    static int sanitizeAnisotropy(int value) {
        return value == 2 || value == 4 || value == 8 ? value : DEFAULT_TERRAIN_ANISOTROPY;
    }

    static int parseAnisotropy(String raw, int fallback) {
        if (raw == null) {
            return sanitizeAnisotropy(fallback);
        }
        try {
            int parsed = Integer.parseInt(raw.strip());
            if (parsed == 2 || parsed == 4 || parsed == 8) {
                return parsed;
            }
        } catch (NumberFormatException ignored) {}
        return sanitizeAnisotropy(fallback);
    }

    static boolean connectedGlassEnabled() {
        return cachedConnectedGlass;
    }

    static boolean cullInnerLeavesEnabled() {
        return cachedCullInnerLeaves;
    }

    static TerrainFiltering currentTerrainFiltering() {
        return cachedTerrainFiltering;
    }

    static int currentTerrainAnisotropy() {
        return cachedTerrainAnisotropy;
    }

    static BridgeSettings read() {
        BridgeSettings loaded = read(instanceFile(SETTINGS_FILE));
        cachedConnectedGlass = loaded.connectedGlass();
        cachedCullInnerLeaves = loaded.cullInnerLeaves();
        cachedTerrainFiltering = loaded.terrainFiltering();
        cachedTerrainAnisotropy = loaded.terrainAnisotropy();
        return loaded;
    }

    static BridgeSettings read(Path path) {
        try {
            if (Files.exists(path)) {
                return decode(readProperties(path), DEFAULT);
            }
        } catch (IOException | IllegalArgumentException e) {
            LOGGER.warn("Could not read Minecraft UE settings", e);
        }
        return DEFAULT;
    }

    static Properties readProperties(Path path) throws IOException {
        var properties = new Properties();
        try {
            properties.load(new StringReader(readText(path)));
        } catch (IllegalArgumentException e) {
            throw new IOException("Invalid settings file: " + path.getFileName(), e);
        }
        return properties;
    }

    static String readText(Path path) throws IOException {
        byte[] bytes = Files.readAllBytes(path);
        var charset = StandardCharsets.UTF_8;
        if (bytes.length >= 2) {
            int marker = ((bytes[0] & 0xff) << 8) | (bytes[1] & 0xff);
            if (marker == 0xfeff || marker == 0xfffe) {
                charset = StandardCharsets.UTF_16;
            }
        }
        String text = charset.newDecoder().decode(ByteBuffer.wrap(bytes)).toString();
        return text.startsWith("\uFEFF") ? text.substring(1) : text;
    }

    static BridgeSettings decode(Properties values, BridgeSettings fallback) {
        int fps = fallback.hudMaxFps;
        try {
            int parsed = Integer.parseInt(values.getProperty("hudMaxFps", "").strip());
            if (parsed == 0 || hudLimit(parsed) > 0) {
                fps = parsed;
            }
        } catch (NumberFormatException ignored) {}
        var defaults = fallback.relief;
        var relief = new TerrainReliefSettings(
                readBounded(values, "reliefStrengthPercent", 0, TerrainReliefSettings.MAX_STRENGTH_PERCENT,
                        defaults.strengthPercent()),
                readBounded(values, "reliefThresholdTenthsPercent", 0, TerrainReliefSettings.MAX_THRESHOLD_TENTHS_PERCENT,
                        defaults.thresholdTenthsPercent()),
                readBounded(values, "reliefMaxTiltDegrees", TerrainReliefSettings.MIN_TILT_DEGREES,
                        TerrainReliefSettings.MAX_TILT_DEGREES, defaults.maxTiltDegrees()));
        boolean glass = readBoolean(values, "connectedGlass", fallback.connectedGlass);
        boolean cullLeaves = readBoolean(values, "cullInnerLeaves", fallback.cullInnerLeaves);
        boolean disableRt = readBoolean(values, "disableRayTracing", fallback.disableRayTracing);
        TerrainFiltering filtering = TerrainFiltering.parse(values.getProperty("terrainFiltering"),
                fallback.terrainFiltering);
        int anisotropy = parseAnisotropy(values.getProperty("terrainAnisotropy"), fallback.terrainAnisotropy);
        return new BridgeSettings(fps, Toggle.parse(values.getProperty("debugPanel", ""), fallback.debugPanel),
                Toggle.parse(values.getProperty("gradientNormals", ""), fallback.gradientNormals), relief,
                glass, cullLeaves, disableRt,
                filtering, anisotropy);
    }

    private static boolean readBoolean(Properties values, String key, boolean fallback) {
        return switch (values.getProperty(key, "").strip().toLowerCase(Locale.ROOT)) {
            case "true" -> true;
            case "false" -> false;
            default -> fallback;
        };
    }

    private static int readBounded(Properties values, String key, int min, int max, int fallback) {
        try {
            int value = Integer.parseInt(values.getProperty(key, "").strip());
            if (value >= min && value <= max) {
                return value;
            }
        } catch (NumberFormatException ignored) {}
        return fallback;
    }

    TerrainReliefSettings effectiveRelief() {
        boolean enabled = switch (gradientNormals) {
            case STARTUP -> Boolean.getBoolean("minecraftue.gradientNormals");
            case ON -> true;
            case OFF -> false;
        };
        return enabled && relief.strengthPercent() > 0 ? relief : TerrainReliefSettings.DISABLED;
    }

    static int hudLimit(int value) {
        return value >= 10 && value <= 250 ? value : 0;
    }

    void save() throws IOException {
        save(instanceFile(SETTINGS_FILE));
        cachedConnectedGlass = connectedGlass;
        cachedCullInnerLeaves = cullInnerLeaves;
        cachedTerrainFiltering = terrainFiltering;
        cachedTerrainAnisotropy = terrainAnisotropy;
    }

    void save(Path path) throws IOException {
        write(path, encode());
    }

    String encode() {
        return "hudMaxFps=" + hudMaxFps + "\n"
                + "debugPanel=" + debugPanel.name().toLowerCase(Locale.ROOT) + "\n"
                + "gradientNormals=" + gradientNormals.name().toLowerCase(Locale.ROOT) + "\n"
                + "reliefStrengthPercent=" + relief.strengthPercent() + "\n"
                + "reliefThresholdTenthsPercent=" + relief.thresholdTenthsPercent() + "\n"
                + "reliefMaxTiltDegrees=" + relief.maxTiltDegrees() + "\n"
                + "connectedGlass=" + connectedGlass + "\n"
                + "cullInnerLeaves=" + cullInnerLeaves + "\n"
                + "disableRayTracing=" + disableRayTracing + "\n"
                + "terrainFiltering=" + terrainFiltering.key + "\n"
                + "terrainAnisotropy=" + terrainAnisotropy + "\n";
    }

    static Path instanceFile(String name) {
        return FabricLoader.getInstance().getGameDir().resolve(name);
    }

    static void write(Path path, String content) throws IOException {
        path = path.toAbsolutePath();
        Path pending = Files.createTempFile(path.getParent(), "minecraftue-settings-", ".tmp");
        try {
            Files.writeString(pending, content);
            try {
                Files.move(pending, path, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (AtomicMoveNotSupportedException e) {
                Files.move(pending, path, StandardCopyOption.REPLACE_EXISTING);
            }
        } finally {
            Files.deleteIfExists(pending);
        }
    }
}
