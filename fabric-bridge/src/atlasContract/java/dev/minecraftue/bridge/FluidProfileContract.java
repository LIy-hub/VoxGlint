package dev.minecraftue.bridge;

import com.google.gson.JsonObject;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.LiquidBlock;
import net.minecraft.world.level.material.Fluids;

import java.nio.file.Files;
import java.nio.file.Path;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.util.List;

final class FluidProfileContract {
    // Treat lava as a dielectric in this isolated contract. Both families use
    // real Minecraft states, including flowing variants, without needing Create.
    private static void checkBoundaries() {
        var water = Blocks.WATER.defaultBlockState();
        var flow = water.setValue(LiquidBlock.LEVEL, 5);
        var other = Blocks.LAVA.defaultBlockState();
        var shallow = other.setValue(LiquidBlock.LEVEL, 5);
        var p = new FluidRuns.Profile("lab:water",2,0xffffff,255);
        var profiles = new FluidProfiles(java.util.Map.ofEntries(
                java.util.Map.entry(water.getFluidState().getType(),p),
                java.util.Map.entry(other.getFluidState().getType(),p)));
        var map = new java.util.HashMap<net.minecraft.core.BlockPos,net.minecraft.world.level.block.state.BlockState>();
        var origin = net.minecraft.core.BlockPos.ZERO;
        var level = (net.minecraft.world.level.BlockGetter)java.lang.reflect.Proxy.newProxyInstance(
                FluidProfileContract.class.getClassLoader(),new Class[]{net.minecraft.world.level.BlockGetter.class},
                (proxy,m,args)->{
                    var state=map.getOrDefault(args[0],Blocks.STONE.defaultBlockState());
                    return switch(m.getName()) {
                        case "getBlockState" -> state;
                        case "getFluidState" -> state.getFluidState();
                        default -> throw new UnsupportedOperationException(m.getName());
                    };
                });
        map.put(origin,water);
        map.put(origin.east(),other);
        map.put(origin.east().above(),other);
        float high=WaterCapture.corners(level,origin,water.getFluidState(),profiles)[1];
        map.remove(origin.east().above());
        float low=WaterCapture.corners(level,origin,water.getFluidState(),profiles)[1];
        map.put(origin.east(),Blocks.AIR.defaultBlockState());
        float air=WaterCapture.corners(level,origin,water.getFluidState(),profiles)[1];
        map.put(origin.east(),flow);
        var both = new java.util.HashMap<net.minecraft.world.level.material.Fluid,FluidRuns.Profile>();
        for(var state:List.of(water,flow,other,shallow)) both.put(state.getFluidState().getType(),p);
        var enhanced=new FluidProfiles(both);
        float slope=WaterCapture.corners(level,origin,water.getFluidState(),enhanced)[1];
        map.put(origin.east(),shallow);
        float thin=WaterCapture.corners(level,origin,water.getFluidState(),enhanced)[1];
        System.out.println("Water corner high="+high+" low="+low+" thin="+thin+" air="+air+" sameSource="+slope);
        if(high!=low || low!=thin || low!=WaterCapture.SOURCE_SURFACE_HEIGHT || air>=low || slope>=low)
            throw new AssertionError("foreign surface contaminated shared corner");
        map.remove(origin.east());
        map.put(origin.north().east(),flow);
        if (WaterCapture.corners(level,origin,water.getFluidState(),enhanced)[1]!=low)
            throw new AssertionError("diagonal point contact");
        map.remove(origin.north().east());
        var slab = Blocks.OAK_SLAB.defaultBlockState().setValue(
                net.minecraft.world.level.block.state.properties.BlockStateProperties.WATERLOGGED,true);
        if (!WaterCapture.sameSource(water.getFluidState(),slab.getFluidState()))
            throw new AssertionError("waterlogged slab lost source identity");
        map.put(origin.east(),Blocks.GOLD_BLOCK.defaultBlockState());
        // Inject the result of proxy selection, without a dependency on an optional mod.
        try {
            var ctor = FluidProfiles.class.getDeclaredConstructor(java.util.Map.class,java.util.Map.class);
            ctor.setAccessible(true);
            var foreign = ctor.newInstance(both,java.util.Map.of(Blocks.GOLD_BLOCK,Fluids.LAVA));
            var local = ctor.newInstance(both,java.util.Map.of(Blocks.GOLD_BLOCK,Fluids.WATER));
            if (WaterCapture.corners(level,origin,water.getFluidState(),foreign)[1]!=low
                    || WaterCapture.corners(level,origin,water.getFluidState(),local)[1]!=1)
                throw new AssertionError("proxy identity");
        } catch (ReflectiveOperationException ex) {
            throw new AssertionError(ex);
        }
    }

    static void verifyPacks() {
        checkBoundaries();
        var stream = new WaterGridStream();
        if (stream.beginScene(false) != 0 || stream.group(Fluids.WATER) != 0) throw new AssertionError("legacy grid");
        var flowingWater = Blocks.WATER.defaultBlockState().setValue(LiquidBlock.LEVEL, 4).getFluidState();
        var flowingLava = Blocks.LAVA.defaultBlockState().setValue(LiquidBlock.LEVEL, 4).getFluidState();
        if (stream.beginScene(true) != 8 || stream.group(Fluids.WATER) != 1 || stream.group(flowingWater.getType()) != 1
                || stream.group(Fluids.LAVA) != 2 || stream.group(flowingLava.getType()) != 2)
            throw new AssertionError("fluid source group");
        stream.reset();
        if (stream.group(Fluids.WATER) != 0) throw new AssertionError("stale grid negotiation");
        try {
            Path root = Files.createTempDirectory("voxglint-fluid-test");
            Path low = root.resolve("low/assets/minecraft/voxglint/fluids/water.json");
            Path high = root.resolve("high/assets/minecraft/voxglint/fluids/water.json");
            Path broken = low.resolveSibling("broken.json");
            Path user = root.resolve("user.json");
            var o = new JsonObject();
            o.addProperty("schema", 1);
            o.addProperty("id", "minecraft:water");
            o.addProperty("family", "dielectric");
            o.addProperty("tint", "234567");
            Files.createDirectories(low.getParent());
            Files.createDirectories(high.getParent());
            Files.writeString(low, o.toString());
            Files.writeString(broken, "{\"schema\":1,\"id\":\"minecraft:broken\",\"extends\":\"lab:absent\"}");
            o.remove("family");
            o.remove("tint");
            o.addProperty("motion", 0.25);
            Files.writeString(high, o.toString());
            try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES,
                    List.of(TestPacks.open("low", root.resolve("low")), TestPacks.open("high", root.resolve("high"))))) {
                var base = FluidProfiles.load(resources, true, user);
                var p = base.get(Fluids.WATER);
                if (FluidProfiles.EMPTY.worldFlags()!=0 || base.worldFlags()!=2 || p == null || p.family()!=2 || p.motion()!=64 || p.fog()!=0x234567 || !p.custom())
                    throw new AssertionError("resource pack overlay " + p);
                o.addProperty("enhanced", false);
                var entries = new JsonObject();
                entries.add("minecraft:water",o);
                Files.writeString(user,entries.toString());
                var override = FluidProfiles.load(resources,true,user);
                var rollback = override.get(Fluids.WATER);
                if (override.worldFlags()!=0 || !override.captured(Fluids.WATER.defaultFluidState()) || base.get(Fluids.WATER).family()!=2
                        || rollback.custom() || rollback.tint()!=0xffffff || rollback.motion()!=255)
                    throw new AssertionError("override or immutable snapshot");
                for (int generation=0; generation<20; ++generation) {
                    o.addProperty("enhanced", generation%2 == 0);
                    Files.writeString(user,entries.toString());
                    var current = FluidProfiles.load(resources,true,user);
                    if (current.get(Fluids.WATER).family() != (generation%2 == 0 ? 2 : 1)
                            || !override.captured(Fluids.WATER.defaultFluidState()) || !p.equals(base.get(Fluids.WATER)))
                        throw new AssertionError("stale fluid profile on reload " + generation);
                }
                Files.writeString(user,"{");
                if (!p.equals(FluidProfiles.load(resources,true,user).get(Fluids.WATER)))
                    throw new AssertionError("malformed file must not remove resource profile");
            } finally {
                Files.deleteIfExists(user);
                Files.deleteIfExists(broken);
                for (var file : List.of(low, high)) {
                    for (Path path=file; !path.equals(root); path=path.getParent()) Files.deleteIfExists(path);
                }
                Files.delete(root);
            }
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
    }

    static void verify() {
        FluidProfileWireContract.verify();
        var o = new JsonObject();
        o.addProperty("schema", 1);
        o.addProperty("id", "lab:water");
        o.addProperty("family", "dielectric");
        o.addProperty("tint", "80ffde");
        o.addProperty("motion", 0.5);
        var p = FluidProfileConfig.parse("lab:water",o);
        if (p.family()!=2 || p.fog()!=0x80ffde || !p.custom() || p.motion()!=128) throw new AssertionError(p);
        var data = o.deepCopy();
        data.add("absorptionPerMeter", com.google.gson.JsonParser.parseString("[0.1,1.4,2.5]"));
        data.add("scatteringPerMeter", com.google.gson.JsonParser.parseString("[0.2,0.01,0]"));
        data.addProperty("tier","low");
        data.addProperty("reflection",0.0);
        var test=FluidProfileConfig.parse("lab:water",data);
        if (test.tint()!=0xe73f15 || (test.options() & 0xf007)!=0x8007) throw new AssertionError(test);
        var child = o.deepCopy();
        child.addProperty("id","lab:child");
        child.addProperty("extends","lab:water");
        var definitions=java.util.Map.of("lab:water",data,"lab:child",child);
        if (FluidProfileConfig.parse("lab:child",FluidProfileConfig.resolveDefinition(definitions,"lab:child",
                new java.util.HashSet<>())).options()!=test.options()) throw new AssertionError("inheritance");
        data.addProperty("extends","lab:child");
        try {
            FluidProfileConfig.resolveDefinition(definitions,"lab:child",new java.util.HashSet<>());
            throw new AssertionError("cycle");
        } catch (IllegalArgumentException expected) {
            if (!expected.getMessage().contains("cycle")) throw expected;
        }
        for (var field : new String[]{"id","family","tint","schema","motion","unknown","tier","reflection",
                "scatteringPerMeter","absorptionPerMeter","fog","emission","roughness","blockProxy"}) {
            var bad=o.deepCopy();
            bad.addProperty(field, "invalid");
            try {
                FluidProfileConfig.parse("lab:water",bad);
                throw new AssertionError(field);
            } catch (IllegalArgumentException expected) {
                // Reject malformed or unrecognized settings before they reach a mesh worker.
            }
        }
        for (double v : new double[]{-1,1.01,Double.NaN,Double.POSITIVE_INFINITY}) {
            o.addProperty("motion",v);
            try {
                FluidProfileConfig.parse("lab:water",o);
                throw new AssertionError(v);
            } catch (IllegalArgumentException expected) {
                // Out of range.
            }
        }
    }
}
