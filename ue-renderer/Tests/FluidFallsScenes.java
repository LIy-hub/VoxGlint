package fluidqa;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Locale;
import java.util.regex.Pattern;

import net.minecraft.class_1541;
import net.minecraft.class_1944;
import net.minecraft.class_2338;
import net.minecraft.class_310;
import net.minecraft.class_7923;

/** Isolated 1.20.1 integrated-server fixture. Only fixed commands, no interpolated user input. */
public final class FluidFallsScenes {
    private static final Pattern MATRIX = Pattern.compile("fallsW(1|3|8)H(1|3|8|20|48)");
    private static final int BASE = 151;
    private static final String QUARTZ = "smooth_quartz";
    private static final String[] BUBBLES = {"soul_sand", "magma_block"};

    private FluidFallsScenes() {}

    private static boolean optics(String stage) {
        return stage.startsWith("fallsR05");
    }

    private static int time(String stage) {
        return switch (stage) {
            case "fallsR05Front" -> 600;
            case "fallsR05Back" -> 11400;
            case "fallsR05Night" -> 18000;
            default -> 6000;
        };
    }

    private static double[] opticsCamera(String stage) {
        // Feet coordinates. The snapshot also records actual MC eye height.
        return switch (stage) {
            case "fallsR05Front", "fallsR05Back", "fallsR05Noon", "fallsR05Sky", "fallsR05Seal",
                 "fallsR05Torch", "fallsR05Reopen", "fallsR05Glass", "fallsR05Rock", "fallsR05Night",
                 "fallsR05Return" -> new double[]{6.5,154,5.5,132.7,-2};
            case "fallsR05Wide" -> new double[]{9.5,158.5,15.5,149.3,-4.5};
            case "fallsR05Rear" -> new double[]{1.5,152.5,-4.5,14,20};
            case "fallsR05Before" -> new double[]{.5,151.65,-1.3,0,18};
            case "fallsR05Sheet" -> new double[]{.5,151.5,-.5,0,18};
            case "fallsR05After" -> new double[]{.5,150.95,.4,0,18};
            case "fallsR05Skim" -> new double[]{.5,150.48,.95,0,18};
            case "fallsR05Dip" -> new double[]{.5,149.65,1.5,0,18};
            case "fallsR05Deep" -> new double[]{.5,148.85,2.5,180,-16};
            case "fallsR05Rise" -> new double[]{.5,150.8,2.5,180,-16};
            default -> throw new IllegalArgumentException(stage);
        };
    }

    private static String screen(String stage) {
        return switch (stage) {
            case "fallsR05Glass" -> "glass";
            case "fallsR05Rock" -> "stone";
            default -> "air";
        };
    }

    private static boolean sealed(String stage) {
        return stage.equals("fallsR05Seal") || stage.equals("fallsR05Torch");
    }

    // Ordered after fallsW8H20. The geometry of the source, run and pool never changes.
    private static void opticsBatch(ArrayList<String> batch, String stage) {
        batch.add("time set "+time(stage));
        if (stage.equals("fallsR05Sky")) {
            batch.add("fill -10 152 -7 8 176 -7 stone");
            batch.add("fill -10 152 8 8 176 8 stone");
            batch.add("fill -10 152 -6 -10 176 7 stone");
            batch.add("fill 8 152 -6 8 176 7 stone");
            batch.add("fill -10 175 -7 8 176 8 stone");
            batch.add("fill -5 175 -2 4 176 3 air");
        }
        if (stage.equals("fallsR05Seal")) batch.add("fill -5 175 -2 4 176 3 stone");
        if (stage.equals("fallsR05Torch")) batch.add("setblock 4 152 1 torch");
        if (stage.equals("fallsR05Reopen")) {
            batch.add("setblock 4 152 1 air");
            batch.add("fill -5 175 -2 4 176 3 air");
        }
        if (stage.equals("fallsR05Glass") || stage.equals("fallsR05Rock") || stage.equals("fallsR05Night"))
            batch.add("fill -7 152 4 7 174 4 "+screen(stage));
    }

    private static int[] shape(String stage) {
        if (optics(stage)) return new int[]{8,20};
        var match = MATRIX.matcher(stage);
        if (match.matches()) return new int[]{Integer.parseInt(match.group(1)),Integer.parseInt(match.group(2))};
        return switch (stage) {
            case "fallsCurveColumn", "fallsCurveSeam" -> new int[]{1,11};
            case "fallsCurveSlope", "fallsCurveLip", "fallsCurveSheet", "fallsCurveBack", "fallsCurveDip" -> new int[]{5,7};
            case "fallsWall", "fallsOpen", "fallsReroute", "fallsOff", "fallsSide" -> new int[]{3,8};
            case "fallsFoot" -> new int[]{8,48};
            case "fallsCascade" -> new int[]{2,8};
            case "fallsTrayGone" -> new int[]{1,14};
            case "fallsBubbles", "fallsCap", "fallsSwap", "fallsStop" -> new int[]{0,0};
            default -> throw new IllegalArgumentException(stage);
        };
    }

    private static double[] camera(String stage) {
        if (optics(stage)) return opticsCamera(stage);
        if (stage.startsWith("fallsCurve")) return switch (stage) {
            case "fallsCurveColumn" -> new double[]{-2.5,155.1,9.5,149,0};
            case "fallsCurveSeam"   -> new double[]{-4,158.4,7.2,151,0};
            case "fallsCurveSlope"  -> new double[]{-8,157.5,9.4,180,12};
            case "fallsCurveLip"    -> new double[]{-4.2,158.2,8.4,142,22};
            case "fallsCurveSheet"  -> new double[]{-.4,153.8,8.3,130,2};
            case "fallsCurveBack"   -> new double[]{-1,154.8,7.8,126,-12};
            case "fallsCurveDip"    -> new double[]{-4.45,149.75,4.75,106,-40};
            default -> throw new IllegalArgumentException(stage);
        };
        int[] shape = shape(stage);
        int width = shape[0], height = shape[1];
        if (width == 0) return new double[]{0.5,155.5,7.5,180,40};
        if (stage.equals("fallsCascade") || stage.equals("fallsTrayGone"))
            return new double[]{1.5,156.5,14.0,180,-2};
        if (stage.equals("fallsFoot")) return new double[]{0,152.25,8.5,180,10};
        if (stage.equals("fallsSide")) return new double[]{-6.5,153.0,3.5,-120,-5};
        if (stage.equals("fallsReroute") || stage.equals("fallsOff"))
            return new double[]{3.0,154.0,11.5,180,1};
        double distance = Math.max(width + 3.5,Math.max(6.5,0.8*height+1.0));
        return new double[]{(width & 1)*0.5, BASE + Math.max(1.45,0.45*height), distance,180,
                height <= 3 ? 16 : height >= 20 ? -2 : 2};
    }

    private static String row(int left, int width, int y, int z, String material) {
        return "fill "+left+" "+y+" "+z+" "+(left+width-1)+" "+y+" "+z+" "+material;
    }

    private static void basin(ArrayList<String> batch, int left, int width) {
        int right = left + width - 1;
        // One and only one adjacent source per falling foot. Keep the back
        // edge closed with glass so even a one-block drop has a visible side.
        batch.add("fill "+left+" 148 0 "+right+" 151 3 water");
        batch.add(row(left,width,151,-2,"glass"));
        batch.add(row(left,width,151,-1,"air"));
    }

    private static void bases(ArrayList<String> batch, boolean swap, boolean stop) {
        for (int i=0; i<2; ++i) batch.add("setblock "+(4*i-2)+" 147 1 "+
                (stop ? QUARTZ : BUBBLES[swap ? 1-i : i]));
    }

    // R09 runs only under the separate, disposable integrated-server fixture.
    // No extra Java classes: the common driver packages only FluidFallsScenes.class.
    private static final String DYNAMIC = "fallsR09";
    private static final String VIEW = "tp @a 1.5 154 8.5 180 -4";
    private static int settled;
    private static String lastRow = "";

    private static void platform(ArrayList<String> batch) {
        batch.add("fill -13 152 -8 9 211 9 air");
        batch.add("fill -13 147 -8 9 151 9 smooth_quartz");
    }

    // Only place sources. Let the MC server propagate the slope and drop.
    private static void curveBatch(ArrayList<String> batch, String stage) {
        if (stage.equals("fallsCurveBack")) batch.add("time set 11400");
        if (stage.equals("fallsCurveDip")) batch.add("time set 6000");
        if (!stage.equals("fallsCurveColumn") && !stage.equals("fallsCurveSlope")) return;
        platform(batch);
        batch.add("fill -6 148 1 -2 151 7 water");
        if (stage.equals("fallsCurveColumn")) {
            batch.add("setblock -6 162 4 water");
        } else {
            batch.add("fill -14 157 -7 -7 157 9 polished_deepslate");
            batch.add("fill -10 158 2 -10 158 6 water");
        }
    }

    private static boolean curveReady(class_310 client, int width, int height, StringBuilder rows) {
        boolean ok = true;
        for (int z=4-width/2; z<=4+width/2; ++z) {
            ok &= cell(client,rows,-5,151,z,"water","level=0]");
            for (int y=152; y<151+height; ++y)
                ok &= cell(client,rows,-6,y,z,"water","level=8]");
            if (width == 1) {
                ok &= cell(client,rows,-6,162,z,"water","level=0]");
            } else {
                for (int x=-10; x<=-6; ++x)
                    ok &= cell(client,rows,x,158,z,"water","level="+(x+10)+"]");
            }
        }
        return ok;
    }

    private static String phase(String stage) {
        String name = stage.substring(DYNAMIC.length());
        return name.endsWith("Hold") ? name.substring(0,name.length()-4) : name;
    }

    private static String[] dynamics(String stage) {
        if (stage.endsWith("Hold")) return new String[0]; // passive MC confirmation after UE converges
        var batch = new ArrayList<String>();
        switch (phase(stage)) {
            case "GateInit" -> {
                platform(batch);
                basin(batch,0,1);
                basin(batch,3,1);
                batch.add("gamerule doTileDrops false");
                batch.add("fill -1 159 -2 4 159 0 obsidian");
                batch.add("fill 0 159 -1 3 159 -1 air");
                batch.add("fill 1 158 -1 2 158 -1 obsidian");
                batch.add("setblock -1 158 -1 piston[facing=east]");
                batch.add("setblock 1 159 -2 piston[facing=south]");
                batch.add("setblock 1 159 -3 redstone_block");
            }
            case "GateMain" -> batch.add("setblock 0 159 -1 water");
            case "DivertA", "DivertB" -> {
                batch.add("setblock -2 158 -1 redstone_block");
                batch.add("setblock 1 159 -3 air");
            }
            case "BackA", "BackB" -> {
                batch.add("setblock 1 159 -3 redstone_block");
                batch.add("setblock -2 158 -1 air");
            }
            case "Bank" -> {
                platform(batch);
                basin(batch,2,1);
                // Dry blast cell at x=1, immediately beside a dirt wall. Keep
                // the reservoir, funnel floor and end stop outside the blast damage.
                batch.add("fill -2 159 -2 3 159 0 obsidian");
                batch.add("fill -1 158 -1 1 158 -1 obsidian");
                batch.add("fill 1 159 -1 2 159 -1 air");
                batch.add("setblock 0 159 -1 dirt");
                batch.add("setblock -1 159 -1 water");
            }
            case "Breach" -> batch.add("summon minecraft:tnt 1.5 159 -0.5 {Fuse:36s,NoGravity:1b,Motion:[0d,0d,0d]}");
            case "Pool" -> {
                platform(batch);
                // A one-cell source with a solid floor. The only lateral
                // connection is to the foot of the descending column.
                batch.add("setblock 0 151 -2 glass");
                batch.add("setblock 0 151 -1 air");
                batch.add("setblock 0 151 0 water");
                batch.add("setblock 0 159 -1 water");
            }
            case "Direct" -> batch.add("setblock 0 151 0 lava");
            case "Recycle", "Revive" -> batch.add("setblock 0 151 0 water");
            case "Drain" -> batch.add("setblock 0 159 -1 air");
            case "Lava" -> {
                batch.add("setblock 0 151 -1 glass");
                batch.add("setblock 0 151 0 lava");
            }
            case "Touch" -> batch.add("setblock 0 151 -1 water");
            case "OverRock" -> {
                batch.add("setblock 0 151 -1 air");
                batch.add("setblock 0 159 -1 water");
            }
            case "Long" -> {
                platform(batch);
                basin(batch,0,1);
                batch.add("setblock 0 199 -1 water");
            }
            case "LongCut", "LongCutB" -> batch.add("setblock 0 199 -1 air");
            case "LongBack" -> batch.add("setblock 0 199 -1 water");
            default -> throw new IllegalArgumentException(stage);
        }
        batch.add(VIEW);
        return batch.toArray(String[]::new);
    }

    private static String[] dynamicCommands(String stage) {
        if (!"FluidFallsScenes".equals(System.getProperty("fluidqa.extraProbe")) ||
                !Files.isRegularFile(Path.of("r09.local")) || !Files.isRegularFile(Path.of("saves/Ripples/level.dat")))
            throw new IllegalStateException("R09 needs an isolated Ripples fixture");
        String[] batch = dynamics(stage);
        try {
            Files.write(Path.of(stage+".commands"),java.util.List.of(batch),java.nio.file.StandardOpenOption.CREATE_NEW);
        } catch (IOException ex) {
            throw new UncheckedIOException(ex);
        }
        settled = 0;
        lastRow = "";
        return batch;
    }

    private static char sample(class_310 client, int x, int y, int z) {
        var pos = new class_2338(x,y,z);
        var block = client.field_1687.method_8320(pos);
        var fluid = client.field_1687.method_8316(pos);
        String id = class_7923.field_41175.method_10221(block.method_26204()).toString();
        if (id.equals("minecraft:water") || id.equals("minecraft:lava")) {
            String state = block.toString();
            int start = state.indexOf("level=")+6;
            int level = Integer.parseInt(state.substring(start,state.indexOf(']',start)));
            if (fluid.method_15769() || fluid.method_15771() != (level==0) ||
                    fluid.method_15761() != (level>=8 ? 8 : 8-level)) throw new IllegalStateException("Fluid mismatch "+state+" "+fluid);
            if (id.equals("minecraft:lava")) return level==0 ? 'L' : 'l';
            return Character.forDigit(level,16);
        }
        if (!fluid.method_15769()) return '?';
        return switch (id) {
            case "minecraft:air", "minecraft:cave_air" -> '.';
            case "minecraft:obsidian" -> 'O';
            case "minecraft:dirt" -> 'D';
            case "minecraft:glass" -> 'G';
            case "minecraft:smooth_quartz" -> 'Q';
            case "minecraft:redstone_block" -> 'R';
            case "minecraft:piston_head" -> 'H';
            case "minecraft:moving_piston" -> 'M';
            case "minecraft:piston" -> block.toString().contains("extended=true") ? 'P' : 'p';
            default -> '?';
        };
    }

    private static String column(class_310 client, int x, int h) {
        var result = new StringBuilder();
        for (int y=BASE; y<=BASE+h; ++y) result.append(sample(client,x,y,-1));
        return result.toString();
    }

    private static boolean dry(String column, int h) {
        // A neighbouring pool can keep a non-falling film in the very bottom cell.
        return ".1234567".indexOf(column.charAt(0))>=0 && column.substring(1,h).equals(".".repeat(h-1));
    }

    private static boolean dynamicReady(class_310 client, String stage, int tick) {
        var p = client.field_1724;
        boolean camera = Math.abs(p.method_23317()-1.5)<.01 && Math.abs(p.method_23318()-154)<.01 &&
                Math.abs(p.method_23321()-8.5)<.01 && Math.abs(Math.IEEEremainder(p.method_36454()-180,360))<.2 &&
                Math.abs(p.method_36455()+4)<.2;
        String a = column(client,0,48);
        String b = column(client,3,8);
        String c = column(client,2,8);
        String gate = ""+sample(client,-1,158,-1)+sample(client,0,158,-1)+sample(client,1,159,-2)
                +sample(client,1,159,-1)+sample(client,-2,158,-1)+sample(client,1,159,-3);
        String bank = ""+sample(client,-1,159,-1)+sample(client,0,159,-1)+sample(client,1,159,-1)+sample(client,2,159,-1);
        String pool = ""+sample(client,0,151,0)+sample(client,3,151,0)+sample(client,2,151,0);
        int fuse = -1;
        for (var entity : client.field_1687.method_18112()) {
            if (entity instanceof class_1541 tnt && Math.abs(tnt.method_23317()-1.5)<.9 &&
                    Math.abs(tnt.method_23318()-159)<.9 && Math.abs(tnt.method_23321()+.5)<.9)
                fuse = tnt.method_6969();
        }
        String phase = phase(stage);
        boolean jet = a.startsWith("888888880");
        boolean rock = pool.charAt(0)=='O';
        boolean water = pool.charAt(0)=='0';
        boolean ok = camera && (switch (phase) {
            case "GateInit" -> gate.equals("p.PH.R") && dry(a,8) && dry(b,8) && pool.startsWith("00");
            case "GateMain", "BackA", "BackB" -> gate.equals("p8PH.R") && jet && dry(b,8) && b.charAt(8)=='.' && pool.startsWith("00");
            case "DivertA", "DivertB" -> gate.equals("PHp1R.") && dry(a,7) && a.charAt(8)=='0' && b.equals("888888883") && pool.startsWith("00");
            case "Bank" -> bank.equals("0D..") && dry(c,8) && pool.charAt(2)=='0';
            case "Breach" -> fuse<0 && bank.equals("0123") && c.equals("888888883") && pool.charAt(2)=='0';
            case "Pool", "Recycle", "Revive" -> jet && water;
            case "Direct", "OverRock" -> jet && rock;
            case "Drain" -> dry(a,9) && water;
            case "Lava" -> pool.charAt(0)=='L' && a.charAt(0)=='G';
            case "Touch" -> rock && a.charAt(0)=='0';
            case "Long", "LongBack" -> a.equals("8".repeat(48)+"0") && water;
            case "LongCut", "LongCutB" -> dry(a,49) && water;
            default -> throw new IllegalArgumentException(stage);
        });
        String row = "A="+a+" B="+b+" C="+c+" gate="+gate+" bank="+bank+" pool="+pool+" fuse="+fuse+" camera="+(camera?1:0);
        settled = ok ? (row.equals(lastRow) ? settled+1 : 1) : 0;
        lastRow = row;
        String line = "tick="+tick+" world="+client.field_1687.method_8510()+" ms="+System.currentTimeMillis()+
                " stable="+settled+" "+row+"\n";
        try {
            Files.writeString(Path.of(stage+".r09"),line,java.nio.file.StandardOpenOption.CREATE,java.nio.file.StandardOpenOption.APPEND);
        } catch (IOException ex) {
            throw new UncheckedIOException(ex);
        }
        return settled >= 12;
    }

    public static String[] commands(String stage) {
        if (stage.startsWith(DYNAMIC)) return dynamicCommands(stage);
        int[] shape = shape(stage);
        int width = shape[0], height = shape[1];
        var batch = new ArrayList<String>();
        if (optics(stage)) {
            opticsBatch(batch,stage);
        } else if (stage.startsWith("fallsCurve")) {
            curveBatch(batch,stage);
        } else if (MATRIX.matcher(stage).matches() || stage.equals("fallsBubbles") || stage.equals("fallsCascade")) {
            // Stay inside the aquifer-free region created by the base probe.
            // The largest fill is 23*60*18 = 24,840 cells.
            batch.add("fill -13 152 -8 9 211 9 air");
            batch.add("fill -13 147 -8 9 151 9 smooth_quartz");
            if (stage.equals("fallsCascade")) {
                // Upper column at (0,-1) feeds the first tray. The last
                // tray source at (2,0) has an open floor over the lower pool.
                basin(batch,0,1);
                batch.add("fill 2 148 1 2 151 4 water");
                batch.add("setblock 2 151 -1 glass");
                batch.add("setblock 2 151 0 air");
                batch.add("fill -1 156 -2 3 157 1 smooth_quartz");
                batch.add("setblock 0 157 -2 glass");
                batch.add("setblock 0 157 -1 air");
                batch.add("setblock 2 156 0 air");
                batch.add("fill 0 157 0 2 157 0 water");
                batch.add("setblock 0 165 -1 water");
            } else if (width > 0) {
                int left = -(width/2);
                basin(batch,left,width);
                if (stage.equals("fallsW3H8")) {
                    basin(batch,4,3);
                    // Confine the high source when the gate underneath closes.
                    batch.add("fill -2 159 -2 2 159 0 glass");
                }
                // The server's liquid ticks build the entire descending run.
                batch.add(row(left,width,BASE+height,-1,"water"));
            } else {
                batch.add("fill -4 148 -3 4 151 4 water");
                bases(batch,false,false);
            }
        } else switch (stage) {
            case "fallsTrayGone" -> batch.add("fill -1 156 -2 3 157 1 air");
            case "fallsWall" -> batch.add(row(-1,3,158,-1,QUARTZ));
            case "fallsOpen" -> batch.add(row(-1,3,158,-1,"air"));
            case "fallsReroute" -> {
                batch.add(row(-1,3,159,-1,QUARTZ));
                batch.add(row(4,3,159,-1,"water"));
            }
            case "fallsOff" -> batch.add(row(4,3,159,-1,"air"));
            case "fallsCap" -> batch.add("setblock -2 152 1 smooth_quartz");
            case "fallsSwap" -> {
                batch.add("setblock -2 152 1 air");
                bases(batch,true,false);
            }
            case "fallsStop" -> bases(batch,false,true);
            case "fallsSide", "fallsFoot" -> { /* camera only */ }
            default -> throw new IllegalArgumentException(stage);
        }
        var c = camera(stage);
        batch.add(String.format(Locale.ROOT,"tp @a %.3f %.3f %.3f %.1f %.1f",c[0],c[1],c[2],c[3],c[4]));
        return batch.toArray(String[]::new);
    }

    private static boolean cell(class_310 client, StringBuilder rows, int x, int y, int z,
                                String block, String property) {
        var state = client.field_1687.method_8320(new class_2338(x,y,z));
        String id = class_7923.field_41175.method_10221(state.method_26204()).toString();
        String value = state.toString();
        rows.append(x).append(' ').append(y).append(' ').append(z).append(' ').append(value).append('\n');
        if (block == null) {
            if (!id.equals("minecraft:water")) return true;
            // Levels 8..15 all denote falling water, even as a source drains.
            int level = value.indexOf("level=");
            return level >= 0 && Integer.parseInt(value.substring(level+6,value.indexOf(']',level))) < 8;
        }
        return id.equals("minecraft:"+block) && (property == null || value.contains(property));
    }

    private static boolean lanes(class_310 client, StringBuilder rows, int left, int width, int height,
                                 boolean running) {
        boolean ok = true;
        for (int x=left; x<left+width; ++x) {
            ok &= cell(client,rows,x,BASE,0,"water","level=0]");
            for (int y=BASE; y<BASE+height; ++y)
                ok &= cell(client,rows,x,y,-1,running ? "water" : null,"level=8]");
            if (running) ok &= cell(client,rows,x,BASE+height,-1,"water","level=0]");
        }
        return ok;
    }

    private static boolean opticsReady(class_310 client, String stage, StringBuilder rows) {
        var level = client.field_1687;
        long now = Math.floorMod(level.method_8532(),24000L);
        int sky = level.method_8314(class_1944.field_9284,new class_2338(0,153,1));
        rows.append(String.format(Locale.ROOT,"optics time=%d sky=%d eyeY=%.4f%n",
                now,sky,client.field_1724.method_23320()));
        boolean cave = !stage.equals("fallsR05Wide") && !stage.equals("fallsR05Front") && !stage.equals("fallsR05Back") && !stage.equals("fallsR05Noon");
        boolean ok = now == time(stage) && sky == (sealed(stage) ? 0 : 15);
        for (int x=-10; x<=8; ++x) for (int z=-7; z<=8; ++z) {
            boolean hole = x>=-5 && x<=4 && z>=-2 && z<=3 && !sealed(stage);
            for (int y=175; y<=176; ++y)
                ok &= cell(client,rows,x,y,z,cave && !hole ? "stone" : "air",null);
            if (cave && (x==-10 || x==8 || z==-7 || z==8))
                for (int y=152; y<=174; ++y) ok &= cell(client,rows,x,y,z,"stone",null);
        }
        for (int x=-7; x<=7; ++x) for (int y=152; y<=174; ++y)
            ok &= cell(client,rows,x,y,4,screen(stage),null);
        ok &= cell(client,rows,4,152,1,stage.equals("fallsR05Torch") ? "torch" : "air",null);
        for (int x=-4; x<=3; ++x) for (int z=0; z<=3; ++z)
            for (int y=148; y<=151; ++y) ok &= cell(client,rows,x,y,z,"water","level=0]");
        return ok;
    }

    // Offline command-plan check only. This method does not launch a world.
    public static void main(String[] stages) {
        for (String stage : stages)
            for (String command : stage.startsWith(DYNAMIC) ? dynamics(stage) : commands(stage))
                System.out.println(stage + " " + command);
    }

    // tick counts END_CLIENT_TICK callbacks after the server batch completed.
    // Verify every relevant client block, not elapsed wall time or command acceptance.
    public static boolean ready(class_310 client, String stage, int tick) {
        if (stage.startsWith(DYNAMIC)) return dynamicReady(client,stage,tick);
        if (tick < 20 || tick % 4 != 0) return false;
        var c = camera(stage);
        var player = client.field_1724;
        if (Math.abs(player.method_23317()-c[0]) > 0.01 || Math.abs(player.method_23318()-c[1]) > 0.01 ||
                Math.abs(player.method_23321()-c[2]) > 0.01 ||
                Math.abs(Math.IEEEremainder(player.method_36454()-c[3],360)) > 0.2 ||
                Math.abs(player.method_36455()-c[4]) > 0.2) return false;
        var rows = new StringBuilder(String.format(Locale.ROOT,"camera %.3f %.3f %.3f %.1f %.1f%n",
                c[0],c[1],c[2],c[3],c[4]));
        int[] shape = shape(stage);
        boolean ok = true;
        if (stage.startsWith("fallsCurve")) {
            ok = curveReady(client,shape[0],shape[1],rows);
        } else if (stage.equals("fallsCascade") || stage.equals("fallsTrayGone")) {
            boolean tray = stage.equals("fallsCascade");
            ok &= cell(client,rows,0,165,-1,"water","level=0]");
            for (int y=tray ? 157 : 151;y<165;++y)
                ok &= cell(client,rows,0,y,-1,"water","level=8]");
            ok &= cell(client,rows,0,tray ? 157 : 151,0,"water","level=0]");
            ok &= cell(client,rows,2,157,0,tray ? "water" : "air",tray ? "level=0]" : null);
            for (int y=151;y<157;++y)
                ok &= cell(client,rows,2,y,0,tray ? "water" : null,"level=8]");
            ok &= cell(client,rows,2,151,1,"water","level=0]");
        } else if (shape[0] > 0) {
            boolean shifted = stage.equals("fallsReroute") || stage.equals("fallsOff");
            boolean closed = stage.equals("fallsWall");
            ok &= lanes(client,rows,-(shape[0]/2),shape[0],shape[1],!shifted && !closed);
            if (closed) {
                ok &= cell(client,rows,0,158,-1,QUARTZ,null);
                ok &= cell(client,rows,0,159,-1,"water","level=0]");
            }
            if (shifted) {
                ok &= cell(client,rows,0,159,-1,QUARTZ,null);
                ok &= lanes(client,rows,4,3,8,stage.equals("fallsReroute"));
                if (stage.equals("fallsOff")) ok &= cell(client,rows,5,159,-1,"air",null);
            }
        } else {
            boolean stop = stage.equals("fallsStop"), swap = stage.equals("fallsSwap");
            ok &= cell(client,rows,-2,152,1,stage.equals("fallsCap") ? QUARTZ : "air",null);
            for (int i=0; i<2; ++i) {
                int index = swap ? 1-i : i;
                ok &= cell(client,rows,4*i-2,147,1,stop ? QUARTZ : BUBBLES[index],null);
                for (int y=148;y<=151;++y)
                    ok &= cell(client,rows,4*i-2,y,1,stop ? "water" : "bubble_column",
                            stop ? "level=0]" : "drag="+(index==1));
            }
        }
        if (optics(stage)) ok &= opticsReady(client,stage,rows);
        if (ok || tick % 40 == 0) {
            try {
                Files.writeString(Path.of(stage+".falls-blocks"),rows);
            } catch (IOException ex) {
                throw new UncheckedIOException(ex);
            }
        }
        if (ok) System.out.printf("FallsFixture %s width=%d drop=%d ticks=%d%n",stage,shape[0],shape[1],tick);
        return ok;
    }
}
