package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

enum BridgeQuality {
    Startup, Performance, Balanced, High, Ultra, Cinematic, RasterHigh;

    String id() {
        return name();
    }

    private static final Logger LOGGER = LogUtils.getLogger();

    static BridgeQuality read() {
        return read(BridgeSettings.instanceFile(BridgeSettings.QUALITY_FILE));
    }

    static BridgeQuality read(Path path) {
        try {
            if (Files.isRegularFile(path) && Files.size(path) <= 128) {
                return parse(BridgeSettings.readText(path), Startup);
            }
        } catch (IOException e) {
            LOGGER.warn("Could not read Minecraft UE quality setting", e);
        }
        return Startup;
    }

    static BridgeQuality parse(String raw, BridgeQuality fallback) {
        return switch (raw.strip().toLowerCase(java.util.Locale.ROOT)) {
            case "auto", "startup" -> Startup;
            case "0", "performance" -> Performance;
            case "1", "balanced" -> Balanced;
            // A numeric 4 selected 2K_HighVisual_40Plus through 0.29.x.
            case "2", "4", "high", "baseline", "2k_highvisual_40plus" -> High;
            case "3", "ultra" -> Ultra;
            case "cinematic" -> Cinematic;
            case "5", "rasterhigh", "raster-high", "raster_high" -> RasterHigh;
            default -> fallback;
        };
    }

    void save() throws IOException {
        save(BridgeSettings.instanceFile(BridgeSettings.QUALITY_FILE));
    }

    void save(Path path) throws IOException {
        if (this == Startup) {
            Files.deleteIfExists(path);
        } else {
            BridgeSettings.write(path, id() + "\n");
        }
    }
}
