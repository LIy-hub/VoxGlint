package fluidqa;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.CompletableFuture;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.minecraft.class_2338;
import net.minecraft.class_310;
import net.minecraft.class_7923;

/** Isolated 1.20.1 client. Only fixed fixture commands run on its integrated server. */
public final class FluidRippleProbe implements ClientModInitializer {
    private static final String LOWER = "tp @a 0.5 155.5 7.5 180 36";
    private static final String WALL = "fill 0 149 -2 0 151 2 ";
    private static final Path REQUEST = Path.of("scene.request");
    private CompletableFuture<Void> pending;
    private String stage;
    private int tick;
    private boolean open;

    // Keep the core probe independently compilable. Only the selected fixture
    // may handle an extension stage, and never treat a request as a class name.
    private static Class<?> fixture(String action) throws ClassNotFoundException {
        String name;
        if (action.startsWith("falls")) name = "FluidFallsScenes";
        else if (action.startsWith("impact")) name = "FluidImpactScenes";
        else if (action.startsWith("habitat")) name = "FluidHabitatScenes";
        else return null;
        if (!name.equals(System.getProperty("fluidqa.extraProbe")) || !action.matches("[A-Za-z0-9]{1,64}"))
            throw new IllegalArgumentException("Unselected or invalid fixture stage: " + action);
        return Class.forName("fluidqa." + name);
    }

    private static String[] commands(String action) throws ReflectiveOperationException {
        var scene = fixture(action);
        if (scene != null) return (String[]) scene.getMethod("commands", String.class).invoke(null, action);
        return switch (action) {
            case "start" -> new String[] {
                "gamemode spectator @a", "gamerule doDaylightCycle false", "gamerule doWeatherCycle false",
                "gamerule doMobSpawning false", "weather clear", "time set noon", LOWER,
                "forceload add -14 -9 10 10"
            };
            case "build" -> new String[] {
                // A hidden aquifer below the test pools would be a third surface and
                // intentionally disable the entire column. Isolate all test columns.
                "fill -13 -64 -8 9 7 9 stone",
                "fill -13 8 -8 9 79 9 stone",
                "fill -13 80 -8 9 147 9 air",
                "fill -14 148 -9 10 208 10 air",
                "fill -13 209 -8 9 278 9 air",
                "fill -13 279 -8 9 319 9 air",
                "fill -13 148 -8 9 151 9 smooth_quartz",
                "fill -9 158 -8 0 161 9 smooth_quartz",
                "fill -8 159 -7 -1 161 8 water",
                "fill -8 149 -7 -1 151 8 water",
                "fill 1 149 -7 8 151 8 water",
                "fill -12 149 -7 -9 151 8 create:honey",
                "forceload remove -14 -9 10 10"
            };
            case "profilePools" -> new String[]{
                "fill -13 148 -8 9 151 9 smooth_quartz",
                "fill -10 158 -8 0 161 9 air",
                "fill -12 149 -6 -9 151 5 create:honey",
                "fill -7 149 -6 -4 151 5 water",
                "tp @a -7.5 155.5 7.5 180 36"
            };
            case "mixedBudget" -> new String[]{
                "fill -13 149 -8 9 151 9 smooth_quartz", "fill -10 158 -8 0 161 9 air",
                "fill -12 149 -7 -10 151 5 create:honey", "fill -8 149 -7 5 151 5 water",
                "fill 7 149 -7 8 151 5 lava", "fill -8 149 -7 5 159 -6 polished_deepslate",
                "fill -5 159 -6 1 159 -6 water", "fill -8 149 -2 -7 149 -2 soul_sand",
                "fill 2 150 -1 2 151 2 polished_andesite",
                "fill -7 158 -1 -4 160 3 smooth_quartz", "fill -6 160 0 -5 160 2 water",
                "tp @a 0.5 155.5 8.5 180 29"
            };
            case "channel" -> new String[]{
                "fill -13 149 -8 9 151 9 smooth_quartz",
                "fill -11 150 -7 8 150 8 polished_deepslate",
                "fill -10 158 -8 0 161 9 air",
                "fill -3 151 0 1 151 0 air", "setblock -1 151 0 polished_andesite",
                "fill -2 151 -1 0 151 -1 air",
                "fill 1 150 0 7 150 0 air","fill 1 151 0 7 151 0 air",
                "fill 5 150 -1 7 150 1 water","fill 5 151 -1 7 151 1 air",
                "fill -5 151 -6 -3 151 -6 air", "fill -3 151 -5 -1 151 -5 air",
                "fill -1 151 -4 0 151 -4 air","setblock -5 151 -6 water",
                "fill -6 151 -3 -4 151 -3 water",
                "fill -10 151 3 -4 151 7 air","setblock -6 151 5 stone","setblock -7 151 5 water",
                "setblock -3 151 0 water","tp @a -0.5 153.65 2.8 180 59"
            };
            case "rightOnly" -> new String[]{"fill -2 151 -1 0 151 -1 smooth_quartz",
                    "fill -2 151 1 0 151 1 air"};
            case "both" -> new String[]{"fill -2 151 -1 0 151 -1 air"};
            case "blocked" -> new String[]{"fill -2 151 1 0 151 1 smooth_quartz"};
            case "stackBuild" -> new String[]{
                "fill -13 159 -8 9 162 9 smooth_quartz",
                "fill -13 162 -8 9 162 9 air",
                "clone -13 149 -8 9 151 9 -13 159 -8 replace normal",
                "fill -2 161 1 0 161 1 smooth_quartz"
            };
            case "stackCamera" -> new String[]{"tp @a -0.5 163.65 2.8 180 59"};
            case "stackReturn" -> new String[]{"tp @a -0.5 153.65 2.8 180 59"};
            case "stackDrain" -> new String[]{"fill -13 159 -8 9 162 9 air"};
            case "scalarStraight" -> new String[]{
                "fill -13 149 -8 9 151 9 smooth_quartz",
                "fill -6 151 0 1 151 0 air", "setblock -6 151 0 water",
                "tp @a -1.5 155.1 4.5 180 46"
            };
            case "scalarCounter" -> new String[]{"setblock 1 151 0 water"};
            case "scalarQuiet" -> new String[]{"fill -6 151 0 1 151 0 water"};
            case "scalarDetail" -> new String[]{"tp @a -1.45 151.15 .58 180 46"};
            case "scalarAway" -> new String[]{"tp @a -0.5 153.65 2.8 0 14"};
            case "scalarReturn" -> new String[]{"tp @a -0.5 153.65 2.8 180 59"};
            case "side" -> new String[]{"tp @a -2.32 150.70 1.50 -90 18"};
            case "along" -> new String[]{"tp @a -3.10 151.18 0.5 -90 26"};
            case "cap" -> new String[] {"fill -13 152 -8 -13 152 9 smooth_quartz",
                    "fill -12 152 -8 -9 152 -8 smooth_quartz","fill -12 152 9 -9 152 9 smooth_quartz",
                    "fill -12 152 -7 -9 152 8 smooth_quartz",
                    "fill -8 152 -7 -8 152 8 glass"};
            case "raise" -> new String[] {"fill -12 152 -7 -9 152 8 create:honey"};
            case "lowerHoney" -> new String[] {"fill -12 152 -7 -9 152 8 smooth_quartz"};
            case "swap" -> new String[] {WALL + "create:honey"};
            case "restore", "reopen" -> new String[] {WALL + "water"};
            case "step" -> new String[] {"fill 0 148 -6 9 153 -4 smooth_quartz",
                    "fill 1 152 -5 8 154 -5 air", "fill 4 151 -5 8 151 -5 air",
                    "fill 1 152 -5 3 152 -5 water"};
            case "clearDrop" -> new String[] {"kill @e[type=minecraft:item,x=0,y=148,z=-6,dx=10,dy=10,dz=2]"};
            case "stepTop", "stepBase" -> new String[] {
                    "summon minecraft:item " + (action.equals("stepTop") ? "2.5" : "6.5")
                    + " 155 -4.5 {Item:{id:\"minecraft:iron_ingot\",Count:1b},PickupDelay:32767s}"};
            case "drain" -> {
                // Remove unrelated cave water from the entire 48 m sweep,
                // including the one-block selection halo, in the isolated save.
                var batch = new java.util.ArrayList<String>();
                batch.add("forceload add -3 -20 54 35");
                for (int y=-64; y<=147; y+=10)
                    batch.add("fill 0 "+y+" -20 54 "+Math.min(y+9,147)+" 35 stone replace water");
                yield batch.toArray(String[]::new);
            }
            case "walk" -> new String[] {"tp @a 24.5 155.5 7.5 90 18"};
            case "out1", "out2", "out3" -> new String[] {"tp @a 26.5 155.5 7.5 90 18"};
            case "in1", "in2", "in3" -> new String[] {"tp @a 23.5 155.5 7.5 90 18"};
            case "upper" -> new String[] {"tp @a -4.0 165.5 7.5 180 36"};
            case "west" -> new String[] {"tp @a -8.0 155.5 7.5 180 36"};
            case "lower", "back" -> new String[] {LOWER};
            case "open" -> new String[] {WALL + "water"};
            case "seal" -> new String[] {WALL + "smooth_quartz"};
            case "away" -> new String[] {"tp @a 320.5 199.5 320.5 180 22"};
            case "drop" -> new String[] {
                "summon minecraft:item -1.5 155.0 0.5 {Item:{id:\"minecraft:iron_ingot\",Count:1b},"
                        + "Motion:[0.0d,0.0d,0.0d],PickupDelay:32767s}"
            };
            default -> throw new IllegalArgumentException(action);
        };
    }

    // Check the client copy after replication, not the server command return value.
    private boolean ready(class_310 client) throws ReflectiveOperationException {
        var scene = fixture(stage);
        if (scene != null)
            return (boolean) scene.getMethod("ready", class_310.class, String.class, int.class)
                    .invoke(null, client, stage, tick);
        var player = client.field_1724;
        double x = player.method_23317(), y = player.method_23318(), z = player.method_23321();
        if (stage.equals("profilePools")) {
            if (tick<20 || x!=-7.5) return false;
            for (int i=-12;i<=-4;++i) for (int k=-6;k<=5;++k) for (int j=149;j<=151;++j) {
                String b = i == -8 ? "minecraft:smooth_quartz" : i<-8 ? "create:honey" : "minecraft:water";
                if (!matches(client,i,j,k,b)) return false;
            }
            return true;
        }
        if (stage.equals("mixedBudget")) {
            return tick>=100 && z==8.5 && matches(client,-5,159,-6,"minecraft:water") &&
                matches(client,-3,153,-5,"minecraft:water") && matches(client,4,151,1,"minecraft:water") &&
                matches(client,-6,160,0,"minecraft:water") && matches(client,-10,151,0,"create:honey") &&
                matches(client,7,151,2,"minecraft:lava") && matches(client,6,151,2,"minecraft:smooth_quartz");
        }
        if (stage.equals("channel") || stage.equals("rightOnly") || stage.equals("both") || stage.equals("blocked")) {
            boolean left = !stage.equals("rightOnly");
            boolean right = stage.equals("rightOnly") || stage.equals("both");
            return tick>=40 && matches(client,-1,151,-1,left?"minecraft:water":"minecraft:smooth_quartz")
                    && matches(client,-1,151,1,right?"minecraft:water":"minecraft:smooth_quartz")
                    && matches(client,0,151,0,"minecraft:water") && matches(client,1,151,0,"minecraft:water");
        }
        if (stage.startsWith("stack")) {
            if (tick<50 || Math.abs(y-(stage.equals("stackCamera")?163.65:153.65))>.01) return false;
            for (int i=-2;i<=0;i++) {
                if (!matches(client,i,151,-1,"minecraft:water") || !matches(client,i,151,1,"minecraft:water")) return false;
                if (stage.equals("stackDrain")) {
                    if (!matches(client,i,161,-1,"minecraft:air")) return false;
                } else if (!matches(client,i,161,-1,"minecraft:water") ||
                        !matches(client,i,161,1,"minecraft:smooth_quartz")) return false;
            }
            return true;
        }
        if (stage.equals("scalarAway") || stage.equals("scalarReturn")) {
            return Math.abs(z-2.8)<.01 && Math.cos(Math.toRadians(player.method_36454())) *
                    (stage.equals("scalarAway") ? 1 : -1) > .95;
        }
        if (stage.equals("scalarDetail"))
            return Math.abs(x+1.45)<.01 && Math.abs(z-.58)<.01 && Math.abs(y-151.15)<.01;
        if (stage.startsWith("scalar")) {
            if (tick<65 || Math.abs(z-4.5)>.01) return false;
            for (int i=-6;i<=1;i++) {
                if (!matches(client,i,151,0,"minecraft:water")) return false;
                var state=client.field_1687.method_8320(new class_2338(i,151,0));
                boolean source=i==-6 || stage.equals("scalarQuiet") || (stage.equals("scalarCounter") && i==1);
                if (state.method_26227().method_15771()!=source) return false;
            }
            return true;
        }
        if (stage.equals("side")) return z==1.5;
        if (stage.equals("along")) return Math.abs(x+3.10)<0.01;
        if (stage.equals("drain")) return tick >= 40;
        if (stage.startsWith("out")) return x == 26.5;
        if (stage.startsWith("in")) return x == 23.5;
        if (stage.equals("walk")) return x == 24.5;
        if (stage.startsWith("step") || stage.equals("clearDrop")) {
            for (int i=1; i<=8; ++i)
                if (!matches(client,i,i<=4 ? 152 : 151,-5,"minecraft:water")) return false;
            return true;
        }
        if (stage.equals("cap") || stage.equals("lowerHoney") || stage.equals("raise"))
            return matches(client,-9,152,0,stage.equals("raise") ? "create:honey" : "minecraft:smooth_quartz")
                    && matches(client,-8,151,0,"minecraft:water");
        if (stage.equals("swap")) return matches(client,0,151,0,"create:honey");
        if (stage.equals("away")) return x == 320.5 && y == 199.5 && z == 320.5;
        if (z != 7.5 || y != (stage.equals("upper") ? 165.5 : 155.5)
                || x != (stage.equals("upper") ? -4.0 : stage.equals("west") ? -8.0 : 0.5)) return false;
        if (stage.equals("start")) return true;
        for (int i = -12; i <= 8; ++i) {
            for (int k = -7; k <= 8; ++k) {
                String block = i < -8 ? "create:honey" :
                        i == 0 && !(open && Math.abs(k) <= 2) ? "minecraft:smooth_quartz" : "minecraft:water";
                for (int j = 149; j <= 151; ++j) {
                    if (!matches(client, i, j, k, block)) return false;
                    if (i >= -8 && i < 0 && !matches(client, i, j + 10, k, "minecraft:water")) return false;
                }
            }
        }
        return true;
    }

    private boolean matches(class_310 client, int x, int y, int z, String expected) {
        var state = client.field_1687.method_8320(new class_2338(x, y, z));
        var id = class_7923.field_41175.method_10221(state.method_26204());
        if (expected.equals(id.toString())) return true;
        if (tick % 40 == 0) System.out.printf("QA %s: %d %d %d expected %s, saw %s%n", stage, x, y, z, expected, id);
        return false;
    }

    @Override public void onInitializeClient() {
        ClientTickEvents.END_CLIENT_TICK.register(client -> {
            var server = client.method_1576();
            if (client.field_1687 == null || client.field_1724 == null || server == null) return;
            try {
                if (pending != null) {
                    if (!pending.isDone()) return;
                    pending.join();
                    if (++tick < 4 || !ready(client)) return;
                    if (Files.exists(Path.of("flow.audit"))) {
                        var rows = new StringBuilder();
                        for (int k=-7; k<=7; ++k) for (int i=-10; i<=8; ++i)
                            for (int j=150; j<=152; ++j)
                                rows.append(i+" "+j+" "+k+" "+client.field_1687.method_8320(new class_2338(i,j,k))+"\n");
                        Files.writeString(Path.of(stage + ".blocks"), rows);
                    }
                    Files.createFile(Path.of(stage + ".done"));
                    pending = null;
                } else if (Files.exists(REQUEST)) {
                    stage = Files.readString(REQUEST).trim();
                    Files.delete(REQUEST);
                    tick = 0;
                    if (stage.equals("quit")) {
                        client.method_1592();
                    } else if (stage.equals("reload")) {
                        pending = client.method_1521();
                    } else {
                        if (stage.equals("open") || stage.equals("restore") || stage.equals("reopen")) open = true;
                        if (stage.equals("seal")) open = false;
                        String[] batch = commands(stage);
                        pending = server.method_20493(() -> {
                            var source = server.method_3739();
                            for (String cmd : batch) {
                                int changed = server.method_3734().method_44252(source, cmd);
                                if (cmd.startsWith("summon ") && changed != 1)
                                    throw new IllegalStateException("Failed to spawn the test item");
                            }
                        });
                    }
                }
            } catch (ReflectiveOperationException ex) {
                throw new IllegalStateException("Replay fixture failed at " + stage, ex);
            } catch (IOException ex) {
                throw new UncheckedIOException(ex);
            }
        });
    }
}
