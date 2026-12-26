package dev.minecraftue.bridge;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.LocalDateTime;
import java.time.format.DateTimeFormatter;
import java.util.EnumMap;
import java.util.List;
import java.util.Properties;
import java.util.Set;

import static dev.minecraftue.bridge.BridgeGraphicsSettings.Setting;

/** Built-in hardware tuning presets and user profile export/import helpers. */
final class VoxGlintProfiles {
    static final String PROFILES_DIR = "voxglint-profiles";
    private static final DateTimeFormatter STAMP = DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss-SSS");

    record BuiltinProfile(String zhName, String enName, BridgeQuality quality) {}

    static final List<BuiltinProfile> BUILTINS = List.of(
            new BuiltinProfile("兼容", "Compatibility", BridgeQuality.Performance),
            new BuiltinProfile("主流显卡", "Mainstream GPU", BridgeQuality.Balanced),
            new BuiltinProfile("RTX 3060（基准）", "RTX 3060 (Baseline)", BridgeQuality.High),
            new BuiltinProfile("中高端显卡", "Enthusiast GPU", BridgeQuality.Ultra),
            new BuiltinProfile("电影级", "Cinematic", BridgeQuality.Cinematic),
            new BuiltinProfile("纯光栅高画质", "Pure Raster High", BridgeQuality.RasterHigh)
    );

    private VoxGlintProfiles() {}

    static Path directory() {
        return BridgeSettings.instanceFile(PROFILES_DIR);
    }

    static BridgeQuality applyBuiltin(BuiltinProfile profile, BridgeGraphicsSettings graphics) throws IOException {
        applyPreset(profile.quality(), graphics);
        return profile.quality();
    }

    static void applyPreset(BridgeQuality quality, BridgeGraphicsSettings graphics) throws IOException {
        save(quality, graphics, graphics::clearQualityOverrides, null, null);
    }

    static void reset(BridgeQuality quality, BridgeGraphicsSettings graphics, Set<Setting> cleared,
                      BridgeSettings currentBridge, BridgeSettings nextBridge) throws IOException {
        save(quality, graphics, () -> graphics.clearSettings(cleared), currentBridge, nextBridge);
    }

    static void resetAll(BridgeGraphicsSettings graphics, BridgeSettings currentBridge) throws IOException {
        save(BridgeQuality.Startup, graphics, graphics::resetAllUserSettings, currentBridge, BridgeSettings.DEFAULT);
    }

    static Path exportProfile(BridgeQuality quality, BridgeGraphicsSettings graphics, BridgeSettings bridge)
            throws IOException {
        Path dir = directory();
        Files.createDirectories(dir);
        String name = "voxglint-" + LocalDateTime.now().format(STAMP) + ".properties";
        Path out = dir.resolve(name);
        var content = new StringBuilder();
        content.append("# VoxGlint Profile\n");
        content.append("quality=").append(quality.id()).append('\n');
        content.append(bridge.encode());
        for (Setting setting : Setting.values()) {
            if (setting.isUserSetting() && graphics.isOverridden(setting)) {
                content.append("gfx.").append(setting.key).append('=').append(graphics.get(setting)).append('\n');
            }
        }
        BridgeSettings.write(out, content.toString());
        return out;
    }

    record ImportResult(BridgeQuality quality, BridgeSettings bridgeSettings) {}

    static ImportResult importLatestProfile(BridgeGraphicsSettings graphics) throws IOException {
        Path dir = directory();
        if (!Files.isDirectory(dir)) {
            return null;
        }
        Path latest;
        try (var stream = Files.list(dir)) {
            latest = stream
                    .filter(p -> Files.isRegularFile(p) && p.getFileName().toString().endsWith(".properties"))
                    .max((a, b) -> {
                        try {
                            return Files.getLastModifiedTime(a).compareTo(Files.getLastModifiedTime(b));
                        } catch (IOException e) {
                            return a.getFileName().compareTo(b.getFileName());
                        }
                    })
                    .orElse(null);
        }
        if (latest == null) {
            return null;
        }
        return importProfile(latest, graphics);
    }

    static ImportResult importProfile(Path file, BridgeGraphicsSettings graphics) throws IOException {
        Properties props = BridgeSettings.readProperties(file);
        BridgeQuality quality = BridgeQuality.parse(props.getProperty("quality", ""), null);
        if (quality == null) {
            throw new IOException("Missing or unknown profile quality: " + file.getFileName());
        }

        BridgeSettings current = BridgeSettings.read();
        BridgeSettings nextBridge = BridgeSettings.decode(props, current);
        var nextOverrides = new EnumMap<Setting, Integer>(Setting.class);
        nextOverrides.putAll(graphics.snapshot());
        nextOverrides.keySet().removeIf(Setting::isUserSetting);
        for (Setting setting : Setting.values()) {
            if (!setting.isUserSetting()) {
                continue;
            }
            String raw = props.getProperty("gfx." + setting.key);
            if (raw == null) {
                continue;
            }
            try {
                int parsed = Integer.parseInt(raw.strip());
                if (setting.accepts(parsed)) {
                    nextOverrides.put(setting, parsed);
                }
            } catch (NumberFormatException ignored) {}
        }
        save(quality, graphics, () -> graphics.replaceOverrides(nextOverrides), current, nextBridge);
        return new ImportResult(quality, nextBridge);
    }

    @FunctionalInterface
    private interface SaveGraphics {
        void run() throws IOException;
    }

    private static void save(BridgeQuality quality, BridgeGraphicsSettings graphics,
                             SaveGraphics saveGraphics, BridgeSettings currentBridge,
                             BridgeSettings nextBridge) throws IOException {
        var previous = graphics.snapshot();
        saveGraphics.run();
        boolean bridgeSaved = false;
        try {
            if (nextBridge != null && !nextBridge.equals(currentBridge)) {
                nextBridge.save();
                bridgeSaved = true;
            }
            if (quality != null) {
                quality.save();
            }
        } catch (IOException e) {
            if (bridgeSaved) {
                try {
                    currentBridge.save();
                } catch (IOException restoreError) {
                    e.addSuppressed(restoreError);
                }
            }
            try {
                graphics.replaceOverrides(previous);
            } catch (IOException restoreError) {
                e.addSuppressed(restoreError);
            }
            throw e;
        }
    }
}
