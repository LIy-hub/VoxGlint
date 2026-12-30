package dev.minecraftue.bridge;

import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import static dev.minecraftue.bridge.BridgeGraphicsSettings.FOLLOW;
import static dev.minecraftue.bridge.BridgeGraphicsSettings.Setting;

/** Composite preset policy. No UI Host, world, persistence or render-engine access. */
final class VoxGlintPresetPolicy {
    private VoxGlintPresetPolicy() {}

    // Auto can resolve to the lightweight Performance tier. Only the explicit Mac
    // choice borrows Cinematic visuals, and its preset ID and raster path stay unchanged.
    static int presetIndex(BridgeQuality quality) {
        return switch (quality) {
            case Performance -> 0;
            case Balanced -> 1;
            case High -> 2;
            case Ultra -> 3;
            case Cinematic -> 4;
            case RasterHigh -> 5;
            case Startup -> 6;
        };
    }

    static boolean macPerformance(BridgeQuality requested, boolean mac, Map<String, String> effective) {
        if (!mac || requested != BridgeQuality.Performance) return false;
        // The renderer can still be reporting the previous preset for a few frames.
        String previous = effective.getOrDefault("RequestedQuality", effective.get("QualityPreset"));
        return !requested.id().equals(previous) || "4".equals(effective.get("VisualTier"));
    }

    static BridgeQuality presetFromIndex(int index) {
        return switch (index) {
            case 0 -> BridgeQuality.Performance;
            case 1 -> BridgeQuality.Balanced;
            case 3 -> BridgeQuality.Ultra;
            case 4 -> BridgeQuality.Cinematic;
            case 5 -> BridgeQuality.RasterHigh;
            case 6 -> BridgeQuality.Startup;
            default -> BridgeQuality.High;
        };
    }

    static int inferBlockLightTier(BridgeGraphicsSettings g) {
        int mega = g.get(Setting.MEGA_LIGHT_BUDGET);
        int fb = g.get(Setting.FALLBACK_LIGHT_BUDGET);
        if (mega == FOLLOW && fb == FOLLOW) return FOLLOW;
        int ref = mega != FOLLOW ? mega : (fb * 16);
        if (ref == 0) return 0;
        if (ref <= 256) return 1;
        if (ref <= 512) return 2;
        if (ref <= 1024) return 3;
        return 4;
    }

    static Map<Setting, Integer> blockLightUpdates(int tier) {
        var map = new LinkedHashMap<Setting, Integer>();
        switch (tier) {
            case FOLLOW -> {
                map.put(Setting.MEGA_LIGHT_BUDGET, FOLLOW);
                map.put(Setting.FALLBACK_LIGHT_BUDGET, FOLLOW);
                map.put(Setting.MEGA_LIGHT_SAMPLES, FOLLOW);
            }
            case 0 -> {
                map.put(Setting.MEGA_LIGHT_BUDGET, 0);
                map.put(Setting.FALLBACK_LIGHT_BUDGET, 0);
            }
            case 1 -> {
                map.put(Setting.MEGA_LIGHT_BUDGET, 256);
                map.put(Setting.FALLBACK_LIGHT_BUDGET, 24);
                map.put(Setting.MEGA_LIGHT_SAMPLES, 1);
            }
            case 2 -> {
                map.put(Setting.MEGA_LIGHT_BUDGET, 512);
                map.put(Setting.FALLBACK_LIGHT_BUDGET, 48);
                map.put(Setting.MEGA_LIGHT_SAMPLES, 2);
            }
            case 3 -> {
                map.put(Setting.MEGA_LIGHT_BUDGET, 1024);
                map.put(Setting.FALLBACK_LIGHT_BUDGET, 80);
                map.put(Setting.MEGA_LIGHT_SAMPLES, 2);
            }
            default -> {
                map.put(Setting.MEGA_LIGHT_BUDGET, 2048);
                map.put(Setting.FALLBACK_LIGHT_BUDGET, 128);
                map.put(Setting.MEGA_LIGHT_SAMPLES, 4);
            }
        }
        return map;
    }

    static int inferWaterPreset(BridgeGraphicsSettings g) {
        if (!g.isOverridden(Setting.WATER_P1) && !g.isOverridden(Setting.WATER_P2)
                && !g.isOverridden(Setting.WATER_P3) && !g.isOverridden(Setting.WATER_WAVES)) {
            return FOLLOW;
        }
        if (g.getOrDefault(Setting.WATER_P3, 0) == 1) return 2;
        if (g.getOrDefault(Setting.WATER_P2, 0) == 1) return 1;
        return 0;
    }

    static Map<Setting, Integer> waterUpdates(int preset) {
        var map = new LinkedHashMap<Setting, Integer>();
        switch (preset) {
            case FOLLOW -> {
                for (Setting s : List.of(Setting.WATER_P1, Setting.WATER_P2, Setting.WATER_P3,
                        Setting.WATER_WAVES, Setting.WATER_VOLUME, Setting.WATER_CAUSTICS, Setting.WATER_PARTICLES)) {
                    map.put(s, FOLLOW);
                }
            }
            case 0 -> {
                map.put(Setting.WATER_P1, 1);
                map.put(Setting.WATER_P2, 0);
                map.put(Setting.WATER_P3, 0);
                map.put(Setting.WATER_WAVES, 0);
                map.put(Setting.WATER_VOLUME, 0);
                map.put(Setting.WATER_CAUSTICS, 0);
                map.put(Setting.WATER_PARTICLES, 0);
            }
            case 1 -> {
                map.put(Setting.WATER_P1, 1);
                map.put(Setting.WATER_P2, 1);
                map.put(Setting.WATER_P3, 0);
                map.put(Setting.WATER_WAVES, 0);
                map.put(Setting.WATER_VOLUME, 1);
                map.put(Setting.WATER_CAUSTICS, 1);
                map.put(Setting.WATER_PARTICLES, 1);
            }
            default -> {
                map.put(Setting.WATER_P1, 1);
                map.put(Setting.WATER_P2, 1);
                map.put(Setting.WATER_P3, 1);
                map.put(Setting.WATER_WAVES, 1);
                map.put(Setting.WATER_VOLUME, 1);
                map.put(Setting.WATER_CAUSTICS, 1);
                map.put(Setting.WATER_PARTICLES, 1);
            }
        }
        return map;
    }

    static int inferColorStyle(int sat, int con, int temp) {
        if (sat == 100 && con == 100 && temp == 6500) return 0;
        if (sat == 106 && con == 106 && temp == 7100) return 1;
        if (sat == 118 && con == 104 && temp == 6400) return 2;
        if (sat == 94 && con == 112 && temp == 5900) return 3;
        return -1;
    }

    static Map<Setting, Integer> colorUpdates(int style) {
        return switch (style) {
            case 1 -> Map.of(Setting.SATURATION, 106, Setting.CONTRAST, 106, Setting.COLOR_TEMP, 7100);
            case 2 -> Map.of(Setting.SATURATION, 118, Setting.CONTRAST, 104, Setting.COLOR_TEMP, 6400);
            case 3 -> Map.of(Setting.SATURATION, 94, Setting.CONTRAST, 112, Setting.COLOR_TEMP, 5900);
            default -> Map.of(Setting.SATURATION, FOLLOW, Setting.CONTRAST, FOLLOW, Setting.COLOR_TEMP, FOLLOW);
        };
    }
}
