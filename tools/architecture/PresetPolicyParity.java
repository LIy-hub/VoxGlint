package dev.minecraftue.bridge;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;
import static dev.minecraftue.bridge.BridgeGraphicsSettings.FOLLOW;
import static dev.minecraftue.bridge.BridgeGraphicsSettings.Setting;

// Verbatim original policy expressions plus test-only Host. No native client.
final class PresetPolicyParity {
    private static int checks;
    private static void equal(Object a, Object b, String name) {
        ++checks;
        if (!Objects.equals(a,b))
            throw new AssertionError(name + ": " + a + " != " + b);
    }

    static final class Host {
        final BridgeGraphicsSettings settings;
        Map<Setting,Integer> updates;
        int saves;
        Host(BridgeGraphicsSettings settings) { this.settings = settings; }
        BridgeGraphicsSettings graphics() { return settings; }
        void saveGraphics(Map<Setting,Integer> values) { saves++; updates = values; }
    }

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

    private static int inferBlockLightTier(Host h) {
        int mega = h.graphics().get(Setting.MEGA_LIGHT_BUDGET);
        int fb = h.graphics().get(Setting.FALLBACK_LIGHT_BUDGET);
        if (mega == FOLLOW && fb == FOLLOW) return FOLLOW;
        int ref = mega != FOLLOW ? mega : (fb * 16);
        if (ref == 0) return 0;
        if (ref <= 256) return 1;
        if (ref <= 512) return 2;
        if (ref <= 1024) return 3;
        return 4;
    }

    private static void applyBlockLightTier(Host h, int tier) {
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
        h.saveGraphics(map);
    }

    private static int inferWaterPreset(Host h) {
        var g = h.graphics();
        if (!g.isOverridden(Setting.WATER_P1) && !g.isOverridden(Setting.WATER_P2)
                && !g.isOverridden(Setting.WATER_P3) && !g.isOverridden(Setting.WATER_WAVES)) {
            return FOLLOW;
        }
        if (g.getOrDefault(Setting.WATER_P3, 0) == 1) return 2;
        if (g.getOrDefault(Setting.WATER_P2, 0) == 1) return 1;
        return 0;
    }

    private static void applyWaterPreset(Host h, int preset) {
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
        h.saveGraphics(map);
    }

    static int inferColorStyle(int sat, int con, int temp) {
        if (sat == 100 && con == 100 && temp == 6500) return 0;
        if (sat == 106 && con == 106 && temp == 7100) return 1;
        if (sat == 118 && con == 104 && temp == 6400) return 2;
        if (sat == 94 && con == 112 && temp == 5900) return 3;
        return -1;
    }

    private static void applyColorStyle(Host h, int style) {
        switch (style) {
            case 1 -> h.saveGraphics(Map.of(Setting.SATURATION, 106, Setting.CONTRAST, 106, Setting.COLOR_TEMP, 7100));
            case 2 -> h.saveGraphics(Map.of(Setting.SATURATION, 118, Setting.CONTRAST, 104, Setting.COLOR_TEMP, 6400));
            case 3 -> h.saveGraphics(Map.of(Setting.SATURATION, 94, Setting.CONTRAST, 112, Setting.COLOR_TEMP, 5900));
            default -> h.saveGraphics(Map.of(Setting.SATURATION, FOLLOW, Setting.CONTRAST, FOLLOW, Setting.COLOR_TEMP, FOLLOW));
        }
    }

    public static void main(String[] args) throws Exception {
        Path root=Path.of(args[0]);
        Path oldPath=root.resolve("old.txt"), newPath=root.resolve("new.txt");
        Host host=new Host(new BridgeGraphicsSettings(oldPath));
        var nextSettings=new BridgeGraphicsSettings(newPath);
        for (BridgeQuality quality : BridgeQuality.values()) {
            equal(presetIndex(quality),VoxGlintPresetPolicy.presetIndex(quality),"index");
            equal(quality,VoxGlintPresetPolicy.presetFromIndex(VoxGlintPresetPolicy.presetIndex(quality)),"round trip");
            for (boolean mac : new boolean[]{false,true}) {
                for (String previous : List.of("Performance","Startup","High","", "performance")) {
                    for (String visual : List.of("0","2","4","", "04")) {
                        for (int mode=0; mode<4; mode++) {
                            Map<String,String> effective=new HashMap<>();
                            effective.put("VisualTier",visual);
                            if ((mode&1)!=0) effective.put("QualityPreset",previous);
                            if ((mode&2)!=0) effective.put("RequestedQuality",previous);
                            equal(macPerformance(quality,mac,effective),
                                  VoxGlintPresetPolicy.macPerformance(quality,mac,effective),"Mac precedence");
                        }
                    }
                }
            }
        }
        for(int i=-10;i<20;i++)
            equal(presetFromIndex(i),VoxGlintPresetPolicy.presetFromIndex(i),"index fallback");
        for (int tier=-5; tier<=8; tier++) {
            for (int family=0;family<3;family++) {
                host.saves=0;
                Map<Setting,Integer> candidate;
                switch(family) {
                    case 0 -> { applyBlockLightTier(host,tier); candidate=VoxGlintPresetPolicy.blockLightUpdates(tier); }
                    case 1 -> { applyWaterPreset(host,tier); candidate=VoxGlintPresetPolicy.waterUpdates(tier); }
                    default -> { applyColorStyle(host,tier); candidate=VoxGlintPresetPolicy.colorUpdates(tier); }
                }
                equal(host.saves,1,"baseline save count");
                equal(host.updates,candidate,"update values/absent fields");
                equal(new ArrayList<>(host.updates.entrySet()),new ArrayList<>(candidate.entrySet()),"ordered updates");
                host.settings.changeAll(host.updates);
                nextSettings.changeAll(candidate);
                equal(host.settings.snapshot(),nextSettings.snapshot(),"settings persistence values");
                equal(Files.exists(oldPath),Files.exists(newPath),"persistence file presence");
                if (Files.exists(oldPath)) {
                    equal(Files.readString(oldPath),Files.readString(newPath),"persisted keys/order/values");
                    equal(BridgeGraphicsSettings.read(oldPath).snapshot(),BridgeGraphicsSettings.read(newPath).snapshot(),"reload");
                }
            }
        }
        final List<Setting> water=List.of(Setting.WATER_P1,Setting.WATER_P2,Setting.WATER_P3,Setting.WATER_WAVES);
        for (int combo=0;combo<81;combo++) {
            int code=combo;
            Map<Setting,Integer> update=new EnumMap<>(Setting.class);
            for (Setting s:water) {
                update.put(s,code%3-1); code/=3;
            }
            host.settings.changeAll(update);
            equal(inferWaterPreset(host),VoxGlintPresetPolicy.inferWaterPreset(host.settings),"water inference");
        }
        for (int mega : new int[]{FOLLOW,0,1,255,256,257,512,513,1024,1025,2048}) {
            for (int fallback : new int[]{FOLLOW,0,1,15,16,17,31,32,33,63,64,65,128}) {
                host.settings.changeAll(Map.of(Setting.MEGA_LIGHT_BUDGET,mega,Setting.FALLBACK_LIGHT_BUDGET,fallback));
                equal(inferBlockLightTier(host),VoxGlintPresetPolicy.inferBlockLightTier(host.settings),"light inference");
            }
        }
        for (int saturation:new int[]{94,100,106,118,0,200})
            for(int contrast:new int[]{100,104,106,112,0,200})
                for(int temp:new int[]{5900,6400,6500,7100,0,15000})
                    equal(inferColorStyle(saturation,contrast,temp),VoxGlintPresetPolicy.inferColorStyle(saturation,contrast,temp),"color inference");
        // Tier 0 intentionally leaves sample override unchanged; FOLLOW clears it.
        equal(false,VoxGlintPresetPolicy.blockLightUpdates(0).containsKey(Setting.MEGA_LIGHT_SAMPLES),"omitted light samples");
        equal(FOLLOW,VoxGlintPresetPolicy.blockLightUpdates(FOLLOW).get(Setting.MEGA_LIGHT_SAMPLES),"clear light samples");
        equal(7,VoxGlintPresetPolicy.waterUpdates(FOLLOW).size(),"water reset coverage");
        equal(BridgeQuality.High,BridgeQuality.parse("4",BridgeQuality.Startup),"legacy numeric 4");
        equal(BridgeQuality.Cinematic,BridgeQuality.parse("Cinematic",BridgeQuality.Startup),"named Cinematic");
        System.out.println(checks+" policy equivalence/persistence assertions passed");
    }
}
