package fluidqa;

import java.util.ArrayList;

import net.minecraft.class_1531;
import net.minecraft.class_1690;
import net.minecraft.class_1542;
import net.minecraft.class_2338;
import net.minecraft.class_310;
import net.minecraft.class_7923;

/** Isolated vanilla-water tests inside FluidRippleProbe's copy of the save. */
public final class FluidImpactScenes {
    private static final String CLEAN = "kill @e[tag=vg_impact]";
    private static final String SIDE = "tp @a 3.5 151.65 5.5 180 10";
    private static final String DROP = "summon minecraft:armor_stand 3.5 156.875 0.5 "
            + "{Tags:[\"vg_impact\"],Invulnerable:1b,NoBasePlate:1b,Motion:[0.0d,0.0d,0.0d]}";
    private static final String ITEM = "summon minecraft:item 3.5 156.875 0.5 "
            + "{Tags:[\"vg_impact\"],Item:{id:\"minecraft:iron_ingot\",Count:1b},"
            + "PickupDelay:32767s,Motion:[0.0d,0.0d,0.0d]}";

    private FluidImpactScenes() {}

    private static String[] pressure() {
        // Multiple real entities released by the same server batch. Leave a clear
        // corridor around the player and avoid the upstream waterfall slots.
        var batch = new ArrayList<String>();
        batch.add("gamemode survival @a");
        batch.add("tp @a 3.5 156.875 0.5 180 62");
        for (int z = -2; z <= 5; ++z) for (int x = -7; x <= 0; ++x)
            batch.add(DROP.replace("3.5 156.875 0.5", (x + .5) + " 156.875 " + (z + .5)));
        return batch.toArray(String[]::new);
    }

    private static String[] loadCommands(String stage) {
        String ship = "data merge entity @e[type=minecraft:boat,tag=vg_impact,limit=1] ";
        return switch (stage) {
            case "impactLoadBoat" -> new String[]{CLEAN,
                    "summon minecraft:boat -2.5 151.875 -3.5 {Tags:[\"vg_impact\"],Type:\"oak\"}"};
            case "impactLoadEast" -> new String[]{ship + "{Motion:[0.40d,0.0d,0.0d]}"};
            case "impactLoadTurn" -> new String[]{ship + "{Motion:[0.0d,0.0d,0.40d]}"};
            case "impactLoadStop" -> new String[]{ship + "{Motion:[0.0d,0.0d,0.0d]}"};
            case "impactLoadItem" -> new String[]{CLEAN, ITEM};
            case "impactLoadStack" -> new String[]{CLEAN, "fill -5 160 -7 9 161 8 smooth_quartz",
                    "fill -4 161 -6 8 161 7 water", SIDE};
            case "impactLoadLow", "impactLoadSwitch" -> new String[]{CLEAN, DROP};
            case "impactLoadAmber" -> new String[]{"fill -4 148 -6 8 151 7 create:honey"};
            case "impactLoadBack" -> new String[]{CLEAN, "fill -4 148 -6 8 151 7 water"};
            case "impactLoadHighView" -> new String[]{CLEAN, "tp @a 3.5 162.65 5.5 180 10"};
            case "impactLoadHigh" -> new String[]{DROP.replace("156.875", "166.875")};
            case "impactLoadRain" -> new String[]{CLEAN, "gamemode spectator @a", SIDE,
                    "fillbiome -16 140 -12 15 163 11 minecraft:plains", "fill -13 152 -8 9 174 9 air",
                    "fill -13 147 -8 9 151 9 smooth_quartz", "fill -11 148 -4 8 151 7 water",
                    "fill -10 151 -6 -4 151 -6 glass", "fill -10 151 -5 -4 151 -5 air",
                    "fill -10 163 -5 -4 163 -5 water", "weather rain 300"};
            case "impactLoadCrowd" -> pressure();
            case "impactLoadClear" -> new String[]{CLEAN, "gamemode spectator @a", SIDE,
                    "weather clear", "fill -13 152 -8 9 174 9 air", "fill -13 147 -8 9 151 9 smooth_quartz",
                    "fill -4 148 -6 8 151 7 water"};
            default -> throw new IllegalArgumentException(stage);
        };
    }

    public static String[] commands(String stage) {
        if (stage.startsWith("impactLoad")) return loadCommands(stage);
        if (stage.startsWith("impactClean")) return new String[]{CLEAN};
        if (stage.startsWith("impactStride")) {
            double x = 2.5 + .375 * Integer.parseInt(stage.substring("impactStride".length()));
            return new String[]{"tp @a " + x + " 151.01 0.5 -90 46"};
        }
        return switch (stage) {
            case "impactSet" -> new String[]{
                    CLEAN, "gamerule doEntityDrops false", "gamerule doMobLoot false",
                    "gamemode spectator @a", "time set noon", "weather clear",
                    "fill -13 148 -8 9 162 9 air", "fill -13 147 -8 9 151 9 smooth_quartz",
                    "fill -4 148 -6 8 151 7 water", SIDE
            };
            case "impactOverhead" -> new String[]{"tp @a 3.5 157 0.5 180 90"};
            case "impactUnder" -> new String[]{"tp @a 3.5 149.45 4.5 180 -7"};
            case "impactSide" -> new String[]{"gamemode spectator @a", SIDE};
            case "impactBody", "impactBodyTop", "impactBodyWet", "impactBodyOff" -> new String[]{DROP};
            case "impactItem", "impactBlockedItem" -> new String[]{ITEM};
            case "impactCap" -> new String[]{"fill 1 152 -2 6 152 3 smooth_quartz"};
            case "impactOpen" -> new String[]{"fill 1 152 -2 6 152 3 air"};
            case "impactPlayer" -> new String[]{
                    "gamemode survival @a", "tp @a 3.5 156.875 0.5 180 82"
            };
            case "impactWade" -> new String[]{
                    "fill -4 148 -6 8 150 7 smooth_quartz", "gamemode survival @a",
                    "tp @a 2.5 151.01 0.5 -90 46"
            };
            case "impactEnd" -> new String[]{CLEAN, "gamemode spectator @a", SIDE};
            default -> throw new IllegalArgumentException(stage);
        };
    }

    private static boolean block(class_310 client, int x, int y, int z, String id) {
        var state = client.field_1687.method_8320(new class_2338(x, y, z));
        return class_7923.field_41175.method_10221(state.method_26204()).toString().equals(id.contains(":") ? id : "minecraft:" + id);
    }

    private static boolean near(double a, double b) { return Math.abs(a - b) < .06; }

    private static boolean loadReady(class_310 client, String stage, int tick) {
        boolean honey = stage.equals("impactLoadAmber");
        if (!block(client, 3, 151, 0, honey ? "create:honey" : "water")) return false;
        var player = client.field_1724;
        double y = player.method_23318();
        int stands = 0;
        for (var entity : client.field_1687.method_18112()) {
            double ex = entity.method_23317(), ey = entity.method_23318(), ez = entity.method_23321();
            if (ex < -11 || ex > 9 || ez < -6 || ez > 8 || ey < 147. || ey > 167.) continue;
            if (entity instanceof class_1690) {
                if (stage.equals("impactLoadBoat")) return tick >= 15 && near(ex, -2.5) && near(ez, -3.5);
                if (stage.equals("impactLoadEast")) return ex > -1.25 && near(ez, -3.5);
                if (stage.equals("impactLoadTurn")) return ex > -1.25 && ez > -2.25;
                if (stage.equals("impactLoadStop")) return tick >= 20 && ex > -1.25 && ez > -2.25;
            }
            if (entity instanceof class_1531) {
                ++stands;
                if (near(ex, 3.5) && near(ez, .5)) {
                    if (stage.equals("impactLoadHigh")) return ey > 160.;
                    if (stage.equals("impactLoadLow") || stage.equals("impactLoadSwitch")) return ey < 160.;
                }
            }
            if (stage.equals("impactLoadItem") && entity instanceof class_1542 && near(ex, 3.5) && near(ez, .5))
                return true;
        }
        return switch (stage) {
            case "impactLoadStack", "impactLoadBack", "impactLoadAmber" ->
                    block(client, 3, 160, 0, "smooth_quartz") && block(client, 3, 161, 0, "water")
                    && block(client, 3, 148, 0, honey ? "create:honey" : "water") && (honey || stands == 0);
            case "impactLoadHighView" -> near(y, 162.65) && stands == 0;
            case "impactLoadRain" -> tick >= 60 && near(y, 151.65) && block(client, -7, 163, -5, "water")
                    && block(client, -7, 151, -5, "water") && block(client, 3, 161, 0, "air");
            case "impactLoadCrowd" -> stands >= 48 && near(player.method_23317(), 3.5) && near(player.method_23321(), .5);
            case "impactLoadClear" -> tick >= 25 && stands == 0 && near(y, 151.65)
                    && block(client, -7, 163, -5, "air") && block(client, -7, 151, -5, "smooth_quartz");
            default -> false;
        };
    }

    public static boolean ready(class_310 client, String stage, int tick) {
        if (client.field_1687 == null || client.field_1724 == null || tick < 4) return false;
        if (stage.startsWith("impactLoad")) return loadReady(client, stage, tick);
        var player = client.field_1724;
        double x = player.method_23317(), y = player.method_23318(), z = player.method_23321();
        if (!block(client, 3, 151, 0, "water")) return false;
        if (stage.startsWith("impactStride")) {
            double target = 2.5 + .375 * Integer.parseInt(stage.substring("impactStride".length()));
            return near(x, target) && near(z, .5) && near(y, 151.);
        }
        if (stage.startsWith("impactBody") || stage.startsWith("impactClean")
                || stage.equals("impactItem") || stage.equals("impactBlockedItem")) {
            boolean clean = stage.startsWith("impactClean");
            for (var entity : client.field_1687.method_18112()) {
                if (!(entity instanceof class_1531 || entity instanceof class_1542)
                        || !near(entity.method_23317(), 3.5) || !near(entity.method_23321(), .5)) continue;
                if (clean) return false;
                if (stage.startsWith("impactBody") != (entity instanceof class_1531)) continue;
                double ey = entity.method_23318();
                if (stage.equals("impactBlockedItem")) return tick >= 25 && near(ey, 153.);
                return ey > 147. && ey < 157.;
            }
            return clean;
        }
        return switch (stage) {
            case "impactSet" -> tick >= 25 && near(z, 5.5) && near(x, 3.5)
                    && block(client, 3, 148, 0, "water") && block(client, 3, 147, 0, "smooth_quartz")
                    && block(client, 3, 152, 0, "air") && block(client, -1, 158, 0, "air");
            case "impactOverhead" -> near(x, 3.5) && near(y, 157.) && near(z, .5);
            case "impactUnder" -> near(x, 3.5) && near(y, 149.45) && near(z, 4.5);
            case "impactSide", "impactEnd" -> near(x, 3.5) && near(y, 151.65) && near(z, 5.5);
            case "impactCap" -> tick >= 12 && block(client, 3, 152, 0, "smooth_quartz");
            case "impactOpen" -> tick >= 12 && block(client, 3, 152, 0, "air");
            case "impactPlayer" -> near(x, 3.5) && near(z, .5) && y > 147. && y <= 156.875;
            case "impactWade" -> tick >= 12 && near(x, 2.5) && near(z, .5)
                    && near(y, 151.) && block(client, 3, 150, 0, "smooth_quartz");
            default -> throw new IllegalArgumentException(stage);
        };
    }
}
