package fluidqa;

import java.util.ArrayList;

import net.minecraft.class_1690;
import net.minecraft.class_2338;
import net.minecraft.class_310;
import net.minecraft.class_7923;

/** Fixed command list, for FluidRippleProbe's isolated 1.20.1 + Create save copy only. */
public final class FluidHabitatScenes {
    private FluidHabitatScenes() {}
    private static final String EYE = "tp @a -2.5 154.5 6.5 180 30";
    private static final String LOW = "tp @a -2.5 152.4 6.5 180 13";
    private static final String BED = "fill -13 150 -9 12 150 8 ";
    private static final String BIOME = "fillbiome -16 140 -12 15 163 11 minecraft:";
    private static final String ICE = "fill -10 151 -9 -4 151 8 ";
    private static final String CROWN = "fill -11 156 -8 5 156 7 ";

    private static String[] build() {
        ArrayList<String> result = new ArrayList<>();
        result.add("gamemode spectator @a");
        result.add("gamerule randomTickSpeed 0");
        result.add("gamerule doDaylightCycle false");
        result.add("gamerule doWeatherCycle false");
        result.add("weather clear");
        result.add("time set noon");
        result.add(EYE);
        result.add("forceload add -16 -12 15 11");
        // Each fill <= 30,720 blocks. Remove hidden aquifers before constructing stacked controls.
        for (int y = -64; y <= 319; y += 40)
            result.add("fill -16 " + y + " -12 15 " + Math.min(319, y+39) + " 11 " + (y < 136 ? "stone" : "air"));
        result.add("fill -14 145 -10 13 151 9 smooth_quartz");
        result.add("fill -13 146 -9 12 151 8 water");
        result.add(BIOME + "frozen_ocean");
        return result.toArray(String[]::new);
    }

    // Independent dynamic suite. The pool and the stream both straddle x=0.
    // Only the integrated server moves an actual boat. No injected UE impulses.
    private static final String MOTION_EYE = "tp @a -0.5 152.25 4.5 180 25";
    private static final String MOTION_POOL = "fill -8 151 -2 7 151 4 ";
    private static final String MOTION_CROWN = "fill -7 156 0 6 156 2 ";
    private static final String PETALS = "cherry_leaves[persistent=true]";
    private static final String BOAT = "@e[type=minecraft:boat,tag=habitatProbe,limit=1]";

    private static String[] motion(String stage) {
        return switch (stage) {
            case "habitatMotionPool" -> {
                var commands = new ArrayList<>(java.util.Arrays.asList(build()));
                commands.add(BIOME + "plains");
                commands.add("fill -13 146 -9 12 151 8 stone");
                commands.add("fill -8 150 -2 7 150 4 mud");
                commands.add(MOTION_POOL + "water");
                commands.add(MOTION_CROWN + PETALS);
                commands.add(MOTION_EYE);
                yield commands.toArray(String[]::new);
            }
            case "habitatMotionWade" -> new String[]{"gamemode adventure @a", "tp @a -0.5 153.50 1.5 180 65"};
            case "habitatMotionHoney" -> new String[]{"gamemode spectator @a", MOTION_EYE,
                    MOTION_POOL + "create:honey", MOTION_CROWN + "air"};
            case "habitatMotionRestore" -> new String[]{MOTION_POOL + "water"};
            case "habitatMotionRecover" -> new String[]{MOTION_CROWN + PETALS};
            case "habitatMotionBoat" -> new String[]{
                    "summon minecraft:boat -7.0 151.60 1.5 {Tags:[\"habitatProbe\"],Type:\"oak\",Rotation:[-90f,0f]}"};
            // Change velocity only. MC physics and network interpolation own the entire path.
            case "habitatMotionLaunch" -> new String[]{"data merge entity " + BOAT + " {Motion:[0.55d,0.0d,0.0d]}"};
            case "habitatMotionMid" -> new String[]{"data merge entity " + BOAT + " {Motion:[0.68d,0.0d,0.0d]}"};
            case "habitatMotionCoast" -> new String[]{"data merge entity " + BOAT + " {Motion:[0.65d,0.0d,0.0d]}"};
            case "habitatMotionGone" -> new String[]{"kill " + BOAT};
            case "habitatMotionAcross" -> new String[]{"tp @a 5.5 152.25 4.5 135 25"};
            case "habitatMotionBack" -> new String[]{MOTION_EYE};
            case "habitatMotionRain" -> new String[]{"weather rain"};
            case "habitatMotionClear" -> new String[]{"weather clear"};
            case "habitatMotionStream" -> new String[]{MOTION_POOL + "stone", MOTION_CROWN + "air",
                    "fill -4 151 -2 3 151 4 air", "fill -4 151 -2 -4 151 4 water",
                    "fill -3 156 -2 -1 156 4 " + PETALS, MOTION_EYE};
            default -> throw new IllegalArgumentException(stage);
        };
    }

    public static String[] commands(String stage) {
        if (stage.startsWith("habitatMotion")) return motion(stage);
        return switch (stage) {
            case "habitatBase" -> build();
            case "habitatIce" -> new String[]{ICE + "ice", "fill -9 152 -8 -7 154 -6 packed_ice", EYE};
            case "habitatUnder" -> new String[]{"tp @a -5.5 149.3 6.5 -90 -16"};
            case "habitatOcean" -> new String[]{"fill -9 152 -8 -7 154 -6 air", ICE + "water", EYE};
            case "habitatDeep" -> new String[]{BIOME + "warm_ocean", "fill -13 144 -9 12 144 8 stone",
                    "fill -13 145 -9 12 145 8 sand", EYE};
            case "habitatSand" -> new String[]{"fill -13 146 -9 12 149 8 stone", BED + "sand", EYE};
            case "habitatRock" -> new String[]{BED + "stone"};
            case "habitatCoral" -> new String[]{BED + "tube_coral_block"};
            case "habitatMud" -> new String[]{BED + "mud"};
            case "habitatWade" -> new String[]{"gamemode adventure @a", "tp @a -2.5 153.5 6.5 180 66"};
            case "habitatCanopy" -> new String[]{"gamemode spectator @a", LOW, BIOME + "cherry_grove",
                    CROWN + "cherry_leaves[persistent=true]", "fill 1 151 -2 1 152 3 oak_fence",
                    "fill -6 151 -1 -5 153 1 stone"};
            case "habitatLeaves" -> new String[]{CROWN + "oak_leaves[persistent=true]"};
            case "habitatRoof" -> new String[]{"fill -12 155 -9 6 155 8 glass"};
            case "habitatRoots" -> new String[]{"fill -12 155 -9 6 156 8 air", BIOME + "mangrove_swamp",
                    "fill -4 151 -9 -4 151 8 mangrove_roots[waterlogged=false]", EYE};
            case "habitatDesert" -> new String[]{BIOME + "desert", ICE + "ice", EYE};
            case "habitatHoney" -> new String[]{"fill -3 151 5 -2 151 7 create:honey"};
            case "habitatBack" -> new String[]{"fill -3 151 5 -2 151 7 water"};
            case "habitatStack" -> new String[]{"fill -10 160 -7 4 162 8 smooth_quartz",
                    "fill -9 161 -6 3 161 7 sand", "fill -9 162 -6 3 162 7 water"};
            case "habitatRain" -> new String[]{"fill -10 160 -7 4 162 8 air", ICE + "water",
                    BIOME + "plains", BED + "gravel", "weather rain", EYE};
            case "habitatSnow" -> new String[]{BIOME + "frozen_ocean", BED + "stone", "weather rain"};
            case "habitatClear" -> new String[]{"weather clear"};
            case "habitatEmpty" -> new String[]{"fill -13 146 -9 12 152 8 stone", "forceload remove -16 -12 15 11"};
            default -> throw new IllegalArgumentException(stage);
        };
    }

    private static boolean block(class_310 client, int x, int y, int z, String key) {
        var state = client.field_1687.method_8320(new class_2338(x,y,z));
        var id = class_7923.field_41175.method_10221(state.method_26204());
        return (key.contains(":") ? key : "minecraft:" + key).equals(id.toString());
    }

    private static boolean motionReady(class_310 client, String stage, int tick) {
        boolean sailing = stage.equals("habitatMotionLaunch") || stage.equals("habitatMotionMid")
                || stage.equals("habitatMotionCoast");
        if (tick < (sailing ? 4 : stage.equals("habitatMotionStream") ? 65 : 16)) return false;
        var player = client.field_1724;
        boolean wade = stage.equals("habitatMotionWade");
        if (Math.abs(player.method_23317() - (stage.equals("habitatMotionAcross") ? 5.5 : -.5)) > .02
                || Math.abs(player.method_23321() - (wade ? 1.5 : 4.5)) > .02
                || (wade ? player.method_23318() >= 152 : Math.abs(player.method_23318() - 152.25) > .02))
            return false;
        boolean stream = stage.equals("habitatMotionStream");
        boolean honey = stage.equals("habitatMotionHoney");
        boolean restored = stage.equals("habitatMotionRestore");
        if (!block(client,-1,156,1, honey || restored ? "air" : "cherry_leaves")) return false;
        boolean boat = false;
        for (var entity : client.field_1687.method_18112()) {
            if (!(entity instanceof class_1690) || Math.abs(entity.method_23321() - 1.5) > .35
                    || Math.abs(entity.method_23318() - 151.6) > .8 || Math.abs(entity.method_23317()) > 8) continue;
            double x = entity.method_23317();
            if (tick % 20 == 0) System.out.printf("QA %s tick=%d boat x=%.3f%n", stage,tick,x);
            boolean reached = switch (stage) {
                case "habitatMotionBoat" -> Math.abs(x + 7) < .15;
                case "habitatMotionLaunch" -> x > -4.8;
                case "habitatMotionMid" -> x > -.7;
                case "habitatMotionCoast" -> x > 3.5;
                default -> false;
            };
            if (boat || !reached) return false;
            boat = true;
        }
        if (boat != (sailing || stage.equals("habitatMotionBoat"))) return false;
        for (int z = -2; z <= 4; ++z) for (int x = -8; x < 8; ++x) {
            String id = stream && (x < -4 || x > 3) ? "stone" : honey ? "create:honey" : "water";
            boolean wrongSource = id.equals("water") && client.field_1687.method_8320(new class_2338(x,151,z))
                    .method_26227().method_15771() != (!stream || x == -4);
            if (wrongSource || !block(client,x,151,z,id) || !block(client,x,150,z,"mud")) {
                if (tick % 40 == 0) System.out.printf("QA %s tick=%d mismatch at %d/151/%d expected %s%n",
                        stage,tick,x,z,id);
                return false;
            }
        }
        return true;
    }

    public static boolean ready(class_310 client, String stage, int tick) {
        if (stage.startsWith("habitatMotion")) return motionReady(client, stage, tick);
        if (tick < 16) return false;
        var player = client.field_1724;
        double x = stage.equals("habitatUnder") ? -5.5 : -2.5;
        double y = switch (stage) {
            case "habitatUnder" -> 149.3;
            case "habitatCanopy", "habitatLeaves", "habitatRoof" -> 152.4;
            default -> 154.5;
        };
        if (tick % 40 == 0) System.out.printf("QA %s tick=%d player=%.3f/%.3f/%.3f center=%s bed=%s west=%s%n",
                stage, tick, player.method_23317(), player.method_23318(), player.method_23321(),
                client.field_1687.method_8320(new class_2338(-3,151,6)),
                client.field_1687.method_8320(new class_2338(-3,150,6)),
                client.field_1687.method_8320(new class_2338(-4,151,6)));
        if (Math.abs(player.method_23317() - x) > .02 || Math.abs(player.method_23321() - 6.5) > .02 ||
                (!stage.equals("habitatWade") && Math.abs(player.method_23318() - y) > .02)) return false;
        if (stage.equals("habitatEmpty")) return block(client,-3,151,6,"stone");
        if (stage.equals("habitatHoney")) return block(client,-3,151,6,"create:honey");
        if (!block(client,-3,151,6,"water")) return false;
        return switch (stage) {
            case "habitatBase" -> block(client,-3,145,6,"smooth_quartz") && block(client,-3,162,6,"air");
            case "habitatIce", "habitatDesert", "habitatBack" -> block(client,-4,151,6,"ice");
            case "habitatUnder" -> block(client,-6,151,6,"ice") && block(client,-6,150,6,"water");
            case "habitatOcean" -> block(client,-4,151,6,"water");
            case "habitatDeep" -> block(client,-3,145,6,"sand") && block(client,-3,150,6,"water");
            case "habitatSand" -> block(client,-3,150,6,"sand");
            case "habitatRock" -> block(client,-3,150,6,"stone");
            case "habitatCoral" -> block(client,-3,150,6,"tube_coral_block");
            case "habitatMud" -> block(client,-3,150,6,"mud");
            case "habitatWade" -> player.method_23318()<152 && block(client,-3,150,6,"mud");
            case "habitatCanopy" -> block(client,-3,156,6,"cherry_leaves");
            case "habitatLeaves" -> block(client,-3,156,6,"oak_leaves");
            case "habitatRoof" -> block(client,-3,155,6,"glass");
            case "habitatRoots" -> block(client,-4,151,6,"mangrove_roots") && block(client,-3,155,6,"air");
            case "habitatStack" -> block(client,-3,162,6,"water") && block(client,-3,161,6,"sand");
            case "habitatRain" -> block(client,-3,150,6,"gravel") && block(client,-3,162,6,"air");
            case "habitatSnow", "habitatClear" -> block(client,-3,150,6,"stone");
            default -> throw new IllegalArgumentException(stage);
        };
    }
}
