package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.blaze3d.vertex.QuadInstance;
import net.minecraft.client.model.geom.builders.UVPair;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.SingleVariant;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.client.resources.model.SimpleModelWrapper;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.client.resources.model.geometry.QuadCollection;
import net.minecraft.client.resources.model.sprite.Material;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import org.joml.Vector3f;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

final class SectionLightingContract extends SectionLightingChecks {
    public static void main(String[] args) throws Exception {
        BlockPos origin = checkWorld();
        // Item stacks require the data-driven defaults installed normally during world loading.
        BuiltInRegistries.DATA_COMPONENT_INITIALIZERS.build(McFixtures.worldLookup())
                .forEach(pending -> pending.apply());
        HeldItemEmissionContract.verify();
        testModelColors(origin);
        testMaterialLights(args.length == 0 ? null : java.nio.file.Path.of(args[0]));
        if (args.length > 0) {
            var output = java.nio.file.Path.of(args[0]);
            VanillaEmitterFixture.write(output, new Fixture());
            TextureEmissionContract.verify(output.resolve("texture-emission"), new Fixture());
        }
        testVegetationBuckets(origin, ChunkSectionLayer.CUTOUT);
        testInnerFoliageCulling(origin);
        testConnectedGlass(origin);
        System.out.println("Section lighting contract passed");
    }

    private static void testConnectedGlass(BlockPos origin) {
        var glass = Blocks.GLASS.defaultBlockState();
        var pane = Blocks.GLASS_PANE.defaultBlockState();
        var eastPane = pane.setValue(BlockStateProperties.EAST, true);
        var westPane = pane.setValue(BlockStateProperties.WEST, true);
        var elbow = westPane.setValue(BlockStateProperties.NORTH, true);
        float centerMin = 7f / 16;
        float centerMax = 9f / 16;

        try (var face = glassSprite("block/glass"); var edge = glassSprite("block/glass_pane_top")) {
            var front = glassFace(face, 0, 1, 0, 0, 1);
            var eastArm = glassFace(face, centerMax, 1, centerMin, centerMax, 1);
            var westArm = glassFace(face, 0, centerMin, centerMin, 0, centerMin);
            var northArm = new BakedQuad(new Vector3f(centerMin, 0, 0), new Vector3f(centerMin, 1, 0),
                    new Vector3f(centerMin, 1, centerMin), new Vector3f(centerMin, 0, centerMin),
                    westArm.packedUV0(), westArm.packedUV1(), westArm.packedUV2(), westArm.packedUV3(),
                    Direction.WEST, glassMaterial(face));
            var top = glassCap(edge, Direction.UP, centerMax, 1);
            var bottom = glassCap(edge, Direction.DOWN, centerMax, 1);
            var postTop = glassCap(edge, Direction.UP, centerMin, centerMax);
            var postBottom = glassCap(edge, Direction.DOWN, centerMin, centerMax);
            var models = new BlockStateModelSet(Map.of(
                    glass, glassModel(face, front),
                    pane, glassModel(face, postTop, postBottom),
                    eastPane, glassModel(face, eastArm, top, bottom, postTop, postBottom),
                    elbow, glassModel(face, westArm, northArm, postTop, postBottom)), glassModel(face));
            var world = new Fixture();
            var connected = new ConnectedGlass(models);

            check(connected.connect(world, origin, glass, front, true) == front, "isolated glass keeps its full outline");
            world.states.put(origin.east(), glass);
            world.states.put(origin.above(), glass);
            BakedQuad joined = connected.connect(world, origin, glass, front, true);
            check(UVPair.unpackU(joined.packedUV2()) == face.getU(11f / 16)
                    && UVPair.unpackV(joined.packedUV2()) == face.getV(5f / 16), "shared corner trims both texture edges");
            check(joined.packedUV0() == front.packedUV0(), "unconnected edges retain their authored UVs");
            BakedQuad otherSide = connected.connect(world, origin.east(), glass, front, true);
            check(otherSide == front, "a neighbor absent from the snapshot does not join");
            world.states.put(origin, glass);
            otherSide = connected.connect(world, origin.east(), glass, front, true);
            check(UVPair.unpackU(otherSide.packedUV0()) == face.getU(5f / 16), "both sides trim across an X section boundary");
            var red = BuiltInRegistries.BLOCK.getValue(Identifier.withDefaultNamespace("red_stained_glass")).defaultBlockState();
            check(ConnectedGlass.appliesTo(red), "registered stained glass is eligible for connections");
            world.states.put(origin.east(), red);
            world.states.remove(origin.above());
            check(connected.connect(world, origin, glass, front, true) == front, "different glass types keep their boundary");

            try (var dye = glassSprite("block/red_stained_glass")) {
                var up = unitCubeFace(Direction.UP, glassMaterial(face));
                var down = unitCubeFace(Direction.DOWN, glassMaterial(dye));
                var pair = new ConnectedGlass(new BlockStateModelSet(Map.of(
                        glass, glassModel(face, up), red, glassModel(dye, down)), glassModel(face)));
                world.states.put(origin, glass);
                world.states.put(origin.above(), red);
                for (boolean trim : new boolean[]{false, true}) {
                    check(pair.connect(world, origin, glass, up, trim) == null, "no inner highlight under another dye");
                    check(pair.connect(world, origin.above(), red, down, trim) == null, "no reverse coplanar face either");
                }
                world.states.put(origin.above(), pane);
                check(pair.connect(world, origin, glass, up, true) == up, "keep a partially exposed glass surface");
                world.states.remove(origin.above());
                check(pair.connect(world, origin, glass, up, false) == up, "removing the other block restores its face");
            }
            world.states.put(origin, eastPane);
            world.states.put(origin.east(), elbow);
            world.states.put(origin.above(), eastPane);
            joined = connected.connect(world, origin, eastPane, eastArm, true);
            check(UVPair.unpackU(joined.packedUV2()) == face.getU(11f / 16)
                    && UVPair.unpackV(joined.packedUV2()) == face.getV(5f / 16), "joined pane arm trims horizontal and vertical frames");
            check(connected.connect(world, origin.east(), elbow, northArm, true) == northArm,
                    "the perpendicular arm of an L-shaped join keeps its outline");
            check(connected.connect(world, origin, eastPane, top, true) == null, "matching stacked pane arm cap is hidden");
            check(connected.connect(world, origin.above(), eastPane, bottom, true) == null, "matching underside is hidden too");
            world.states.put(origin.above(), pane);
            check(connected.connect(world, origin, eastPane, top, true) == top, "exposed cap on an unmatched arm remains");
            check(connected.connect(world, origin, eastPane, postTop, true) == null, "matching post cap is hidden despite a different arm state");

            var emitted = new ArrayList<BakedQuad>();
            var capture = SectionCapture.begin(Map.of());
            try {
                capture.useBakedModels(models);
                capture.beginBlock(world, origin, eastPane);
                var instance = new QuadInstance();
                capture.putModelQuad(List.of(), (x, y, z, q, colors) -> emitted.add(q), 0, 0, 0, postTop, instance);
                capture.putModelQuad(List.of(), (x, y, z, q, colors) -> emitted.add(q), 0, 0, 0, eastArm, instance);
                check(emitted.size() == 1 && UVPair.unpackU(emitted.getFirst().packedUV2()) == face.getU(11f / 16)
                        && UVPair.unpackV(emitted.getFirst().packedUV2()) == face.getV(0), "section output culls and joins only matching geometry");
            } finally {
                SectionCapture.end();
            }
        }
    }

    private static TextureAtlasSprite glassSprite(String path) {
        var contents = new SpriteContents(Identifier.withDefaultNamespace(path), new FrameSize(16, 16),
                new NativeImage(16, 16, true));
        return new TextureAtlasSprite(TextureAtlas.LOCATION_BLOCKS, contents, 64, 64, 16, 16, 0) {};
    }

    private static SingleVariant glassModel(TextureAtlasSprite sprite, BakedQuad... faces) {
        var quads = new QuadCollection.Builder();
        for (BakedQuad face : faces) {
            quads.addUnculledFace(face);
        }
        return new SingleVariant(new SimpleModelWrapper(quads.build(), false, new Material.Baked(sprite, true)));
    }

    private static BakedQuad glassFace(TextureAtlasSprite sprite, float left, float right, float depth,
                                      float uStart, float uEnd) {
        return new BakedQuad(new Vector3f(left, 0, depth), new Vector3f(left, 1, depth),
                new Vector3f(right, 1, depth), new Vector3f(right, 0, depth),
                UVPair.pack(sprite.getU(uStart), sprite.getV(1)), UVPair.pack(sprite.getU(uStart), sprite.getV(0)),
                UVPair.pack(sprite.getU(uEnd), sprite.getV(0)), UVPair.pack(sprite.getU(uEnd), sprite.getV(1)),
                Direction.NORTH, glassMaterial(sprite));
    }

    private static BakedQuad glassCap(TextureAtlasSprite sprite, Direction face, float left, float right) {
        float height = face == Direction.UP ? 1 : 0;
        return new BakedQuad(new Vector3f(left, height, 7f / 16), new Vector3f(left, height, 9f / 16),
                new Vector3f(right, height, 9f / 16), new Vector3f(right, height, 7f / 16),
                0, 0, 0, 0, face, glassMaterial(sprite));
    }

    private static BakedQuad.MaterialInfo glassMaterial(TextureAtlasSprite sprite) {
        return McFixtures.material(sprite, ChunkSectionLayer.TRANSLUCENT, 0);
    }

    private static void testInnerFoliageCulling(BlockPos origin) {
        var leaves = Blocks.OAK_LEAVES.defaultBlockState();
        var stone = Blocks.STONE.defaultBlockState();
        try (var sprite = glassSprite("block/oak_leaves")) {
            var material = McFixtures.material(sprite, ChunkSectionLayer.CUTOUT, 0);
            var builder = new QuadCollection.Builder();
            var quads = new HashMap<Direction, BakedQuad>();
            for (Direction face : Direction.values()) {
                BakedQuad quad = unitCubeFace(face, material);
                quads.put(face, quad);
                builder.addCulledFace(face, quad);
            }
            var model = new SingleVariant(new SimpleModelWrapper(builder.build(), false, new Material.Baked(sprite, false)));
            var models = new BlockStateModelSet(Map.of(leaves, model), model);
            var parts = new ArrayList<net.minecraft.client.renderer.block.dispatch.BlockStateModelPart>();
            model.collectParts(net.minecraft.util.RandomSource.create(0), parts);
            var instance = new QuadInstance();

            // 1. Isolated leaf block: all 6 faces stay outer shadow-casting FOLIAGE.
            var singleWorld = new Fixture();
            singleWorld.states.put(origin, leaves);
            var single = emitLeafFaces(singleWorld, models, parts, quads, instance, origin, leaves, true, true);
            check(single.size() == 6, "isolated leaf keeps all 6 outer faces: " + single.size());
            for (var entry : single.entrySet()) {
                check(entry.getValue() == BridgeWire.FOLIAGE, "isolated outer face must stay FOLIAGE: " + entry.getKey());
            }

            // 2. Three leaves in a row: even(8,10,8) - odd(9,10,8) - even(10,10,8).
            var rowWorld = new Fixture();
            BlockPos evenPos = new BlockPos(8, 10, 8);
            BlockPos oddPos = new BlockPos(9, 10, 8);
            BlockPos evenPos2 = new BlockPos(10, 10, 8);
            rowWorld.states.put(evenPos, leaves);
            rowWorld.states.put(oddPos, leaves);
            rowWorld.states.put(evenPos2, leaves);

            // Toggle OFF: keeps positive leaf-to-leaf faces untagged (shadow-casting), only deduplicates negative planes.
            var oddOff = emitLeafFaces(rowWorld, models, parts, quads, instance, oddPos, leaves, false, true);
            check(oddOff.size() == 5 && !oddOff.containsKey(Direction.WEST) && oddOff.get(Direction.EAST) == BridgeWire.FOLIAGE,
                    "toggle off keeps positive EAST face as shadow-casting FOLIAGE and only drops negative WEST");
            var evenOff = emitLeafFaces(rowWorld, models, parts, quads, instance, evenPos, leaves, false, true);
            check(evenOff.get(Direction.EAST) == BridgeWire.FOLIAGE,
                    "toggle off does not tag even shared EAST face as inner foliage");

            // Toggle ON: thins odd-parity shared planes and tags retained inner planes when UE supports the capability.
            var evenEmitted = emitLeafFaces(rowWorld, models, parts, quads, instance, evenPos, leaves, true, true);
            check(evenEmitted.size() == 6, "even outer leaf keeps 5 outer faces + 1 inner EAST face");
            check(evenEmitted.get(Direction.EAST) == (BridgeWire.FOLIAGE | BridgeWire.FACE_VEGETATION),
                    "even shared EAST face is tagged as inner foliage when negotiated");
            for (Direction dir : Direction.values()) {
                if (dir != Direction.EAST) {
                    check(evenEmitted.get(dir) == BridgeWire.FOLIAGE, "outer face stays shadow-casting FOLIAGE: " + dir);
                }
            }
            var evenLegacy = emitLeafFaces(rowWorld, models, parts, quads, instance, evenPos, leaves, true, false);
            check(evenLegacy.get(Direction.EAST) == BridgeWire.FOLIAGE,
                    "legacy receiver without CAP_INNER_FOLIAGE_FACES receives untagged FOLIAGE");

            var oddEmitted = emitLeafFaces(rowWorld, models, parts, quads, instance, oddPos, leaves, true, true);
            check(oddEmitted.size() == 4, "odd leaf culls negative WEST and odd-parity positive EAST: " + oddEmitted.keySet());
            check(!oddEmitted.containsKey(Direction.WEST) && !oddEmitted.containsKey(Direction.EAST),
                    "both internal leaf-to-leaf faces on odd leaf are culled");
            for (var entry : oddEmitted.entrySet()) {
                check(entry.getValue() == BridgeWire.FOLIAGE, "remaining outer faces on odd leaf cast shadow");
            }

            // 3. Enclosed core leaf (even parity) surrounded on all 6 sides by leaves/solid culls all positive inner faces.
            var coreWorld = new Fixture();
            BlockPos core = new BlockPos(4, 10, 4);
            coreWorld.states.put(core, leaves);
            for (Direction dir : Direction.values()) {
                coreWorld.states.put(core.relative(dir), dir == Direction.WEST ? stone : leaves);
            }
            var enclosedOff = emitLeafFaces(coreWorld, models, parts, quads, instance, core, leaves, false, true);
            check(enclosedOff.size() == 4, "toggle off keeps enclosed core leaf's 3 positive faces + WEST: " + enclosedOff.keySet());
            var enclosedEmitted = emitLeafFaces(coreWorld, models, parts, quads, instance, core, leaves, true, true);
            check(enclosedEmitted.size() == 1 && enclosedEmitted.containsKey(Direction.WEST),
                    "fully enclosed core leaf culls all 5 leaf-to-leaf faces: " + enclosedEmitted.keySet());

            // Opening one neighbor exposes the block to air, restoring its 3 even-parity inner faces (as no-shadow inner foliage).
            coreWorld.states.remove(core.west());
            var exposedEmitted = emitLeafFaces(coreWorld, models, parts, quads, instance, core, leaves, true, true);
            check(exposedEmitted.size() == 4, "exposing one side restores 3 positive inner faces + 1 outer WEST: " + exposedEmitted.keySet());
            check(exposedEmitted.get(Direction.WEST) == BridgeWire.FOLIAGE, "air-facing WEST face casts shadow");
            for (Direction posDir : new Direction[]{Direction.UP, Direction.SOUTH, Direction.EAST}) {
                check(exposedEmitted.get(posDir) == (BridgeWire.FOLIAGE | BridgeWire.FACE_VEGETATION),
                        "restored positive leaf-to-leaf face is inner foliage: " + posDir);
            }

            // 4. Negative coordinates maintain alternating parity across x=0.
            var negWorld = new Fixture();
            BlockPos negEven = new BlockPos(-1, 64, -1); // -1 + 64 - 1 = 62 (even)
            BlockPos negOdd = new BlockPos(0, 64, -1);   // 0 + 64 - 1 = 63 (odd)
            negWorld.states.put(negEven, leaves);
            negWorld.states.put(negOdd, leaves);
            var negEvenFaces = emitLeafFaces(negWorld, models, parts, quads, instance, negEven, leaves, true, true);
            var negOddFaces = emitLeafFaces(negWorld, models, parts, quads, instance, negOdd, leaves, true, true);
            check(negEvenFaces.get(Direction.EAST) == (BridgeWire.FOLIAGE | BridgeWire.FACE_VEGETATION),
                    "negative even leaf keeps inner EAST across x=0");
            check(!negOddFaces.containsKey(Direction.WEST), "adjacent leaf across x=0 drops duplicate WEST");
        }
    }

    private static Map<Direction, Integer> emitLeafFaces(
            Fixture world, BlockStateModelSet models,
            List<net.minecraft.client.renderer.block.dispatch.BlockStateModelPart> parts,
            Map<Direction, BakedQuad> quads, QuadInstance instance,
            BlockPos pos, BlockState state, boolean cullInnerLeaves, boolean innerFoliageCap) {
        var emittedDirs = new ArrayList<Direction>();
        var capture = SectionCapture.begin(Map.of(), true, false, false, false, false, cullInnerLeaves, innerFoliageCap);
        try {
            capture.useBakedModels(models);
            capture.beginBlock(world, pos, state);
            for (Direction dir : Direction.values()) {
                capture.putModelQuad(parts, (x, y, z, q, inst) -> {
                    capture.selectLayer(ChunkSectionLayer.CUTOUT, emittedDirs.size() * 4);
                    emittedDirs.add(q.direction());
                }, 0, 0, 0, quads.get(dir), instance);
            }
            int[] counts = new int[BridgeWire.TERRAIN_BUCKETS];
            byte[] buckets = capture.bucketsFor(ChunkSectionLayer.CUTOUT, emittedDirs.size() * 4, counts);
            check(counts[BridgeWire.FOLIAGE] == emittedDirs.size() * 4, "all leaf quads land in wire FOLIAGE bucket");
            var result = new HashMap<Direction, Integer>();
            for (int i = 0; i < emittedDirs.size(); i++) {
                result.put(emittedDirs.get(i), buckets[i] & (SectionCapture.BUCKET_MASK | BridgeWire.FACE_VEGETATION));
            }
            return result;
        } finally {
            SectionCapture.end();
        }
    }

    private static BakedQuad unitCubeFace(Direction face, BakedQuad.MaterialInfo material) {
        return switch (face) {
            case DOWN -> new BakedQuad(new Vector3f(0, 0, 0), new Vector3f(1, 0, 0), new Vector3f(1, 0, 1), new Vector3f(0, 0, 1),
                    0, 0, 0, 0, face, material);
            case UP -> new BakedQuad(new Vector3f(0, 1, 0), new Vector3f(0, 1, 1), new Vector3f(1, 1, 1), new Vector3f(1, 1, 0),
                    0, 0, 0, 0, face, material);
            case NORTH -> new BakedQuad(new Vector3f(0, 0, 0), new Vector3f(0, 1, 0), new Vector3f(1, 1, 0), new Vector3f(1, 0, 0),
                    0, 0, 0, 0, face, material);
            case SOUTH -> new BakedQuad(new Vector3f(0, 0, 1), new Vector3f(1, 0, 1), new Vector3f(1, 1, 1), new Vector3f(0, 1, 1),
                    0, 0, 0, 0, face, material);
            case WEST -> new BakedQuad(new Vector3f(0, 0, 0), new Vector3f(0, 0, 1), new Vector3f(0, 1, 1), new Vector3f(0, 1, 0),
                    0, 0, 0, 0, face, material);
            case EAST -> new BakedQuad(new Vector3f(1, 0, 0), new Vector3f(1, 1, 0), new Vector3f(1, 1, 1), new Vector3f(1, 0, 1),
                    0, 0, 0, 0, face, material);
        };
    }

    private static void testModelColors(BlockPos origin) {
        var name = Identifier.fromNamespaceAndPath("example", "block/blue_emitter");
        var contents = new SpriteContents(name, new FrameSize(1, 1), new NativeImage(1, 1, true));
        try (var sprite = new TextureAtlasSprite(TextureAtlas.LOCATION_BLOCKS, contents, 16, 16, 0, 0, 0) {}) {
            var material = McFixtures.material(sprite, ChunkSectionLayer.SOLID, 0);
            var quad = new BakedQuad(new Vector3f(0, 1, 0), new Vector3f(0, 1, 1), new Vector3f(1, 1, 1),
                    new Vector3f(1, 1, 0), 0, 0, 0, 0, Direction.UP, material);
            var capture = SectionCapture.begin(Map.of(name, new TerrainEmission.Color(0, 0, 1)));
            try {
                var world = new Fixture();
                var emitter = Blocks.CRYING_OBSIDIAN.defaultBlockState();
                capture.beginBlock(world, origin, emitter);
                capture.putModelQuad(List.of(), (x, y, z, q, instance) -> {}, 0, 0, 0, quad, new QuadInstance());
                capture.beginBlock(world, origin.below(), Blocks.STONE.defaultBlockState());
                capture.putModelQuad(List.of(), (x, y, z, q, instance) -> {}, 0, 0, 0, quad, new QuadInstance());
                capture.beginBlock(world, origin.west(), emitter);

                world.states.put(origin, emitter);
                var volume = SectionVoxels.capture(SectionPos.of(origin), world, GlassFilterMaterials.EMPTY, capture);
                check(volume.getInt(volume.limit() - 4) == (SectionVoxels.OCCUPIED | (emitter.getLightEmission() << 24) | 0xff),
                        "voxel hit uses the authored emitter color from the same mesh capture");
                var frame = capture.encodeLights(7, SectionPos.of(origin), true);
                frame.position(5 + 16);
                check(frame.getShort() == 2, "authored textures only light states with a nonzero MC light level");
                frame.getShort();
                check(readRgb(frame) == 0x0000ff, "the rendered model face overrides the vanilla palette");
                frame.position(frame.position() + 2);
                frame.getShort();
                int fallback = readRgb(frame);
                check((fallback & 255) > (fallback >>> 16) && ((fallback >>> 8) & 255) < 64,
                        "missing model emission retains a purple crying obsidian fallback");
            } finally {
                SectionCapture.end();
            }
        }
        var paletteCapture = SectionCapture.begin(Map.of());
        try {
            var world = new Fixture();
            paletteCapture.beginBlock(world, origin, Blocks.NETHER_PORTAL.defaultBlockState());
            paletteCapture.beginBlock(world, origin.east(), Blocks.SHROOMLIGHT.defaultBlockState());
            var frame = paletteCapture.encodeLights(7, SectionPos.of(origin), true);
            frame.position(5 + 16);
            check(frame.getShort() == 2, "nether portal and shroomlight fallback emitters");
            frame.getShort();
            check(readRgb(frame) == 0xB424FF, "nether portal fallback retains saturated psychedelic purple");
            frame.position(frame.position() + 2);
            frame.getShort();
            check(readRgb(frame) == 0xFF9A28, "shroomlight fallback retains saturated golden-amber");
        } finally {
            SectionCapture.end();
        }
    }

    private static void testMaterialLights(java.nio.file.Path output) throws Exception {
        var pos = new BlockPos(8, 1, 8);
        var world = new Fixture();
        String path = "block/test_material_lamp";
        try (var sprite = glassSprite(path)) {
            var tile = new SurfaceEmission.Tile(16, 16);
            // Black bars on top/bottom; equally bright red and blue windows.
            for (int y = 4; y < 12; y++) for (int x = 0; x < 16; x++) {
                tile.add(x, y, x < 8 ? 65025 : 0, 0, x < 8 ? 0 : 65025);
            }
            tile.finish();
            for (boolean mirror : List.of(false, true)) {
                var quad = glassFace(sprite, 0, 1, 0, mirror ? 1 : 0, mirror ? 0 : 1);
                var patches = tile.patches(quad);
                check(patches.size() == 2, "two contiguous, differently coloured windows");
                for (var p : patches) {
                    boolean red = p.energy().x > 0;
                    check(Math.abs(p.center().x - (red != mirror ? 0.25 : 0.75)) < 1e-5 &&
                            Math.abs(p.center().y - 0.5) < 1e-5 && p.normal().z < -0.99, "UVs locate each colour");
                    check(Math.abs(p.power() - 0.25) < 1e-5 && Math.abs(p.width() - 0.5) < 1e-5 &&
                            Math.abs(p.height() - 0.5) < 1e-5, "black border supplies no area or energy");
                }
                var colors = Map.of(Identifier.withDefaultNamespace(path), new TerrainEmission.Color(.25, 0, .25, tile));
                var capture = SectionCapture.begin(colors, false, true);
                try {
                    capture.beginBlock(world, pos, Blocks.SEA_LANTERN.defaultBlockState());
                    capture.putModelQuad(List.of(), (x,y,z,q,instance) -> capture.selectLayer(ChunkSectionLayer.TRANSLUCENT, 0),
                            8, 1, 8, quad, new QuadInstance());
                    var buckets = capture.bucketsFor(ChunkSectionLayer.TRANSLUCENT, 4, new int[BridgeWire.TERRAIN_BUCKETS]);
                    check((buckets[0] & SectionCapture.MATERIAL_LIGHT_BIT) != 0, "material emitter suppresses block fill on the lamp itself");
                    var frame = capture.encodeLights(1, SectionPos.of(pos), true);
                    int levelOffset = 5 + BridgeWire.SECTION_LIGHTS_HEADER_BYTES + 5;
                    check(frame.get(levelOffset) == (byte) 0x8f && frame.get(levelOffset + 2) == 2 &&
                            frame.remaining() == levelOffset + 3 + 2 * SurfaceEmission.PATCH_BYTES, "bounded wire records");
                    var limited = capture.encodeLights(1, SectionPos.of(pos), true, BridgeWire.SECTION_LIGHTS_HEADER_BYTES + 7);
                    check(limited.get(levelOffset) == 15 && limited.remaining() == levelOffset + 2, "full lane fallback");
                    if (output != null) {
                        java.nio.file.Files.createDirectories(output);
                        byte[] bytes = new byte[frame.remaining()];
                        frame.get(bytes);
                        java.nio.file.Files.write(output.resolve(mirror ? "lamp-mirror.bin" : "lamp.bin"), bytes);
                    }
                } finally { SectionCapture.end(); }
            }
            for (boolean enabled : List.of(false, true)) {
                var authored = new TerrainEmission.Color(.25, 0, .25, tile);
                var capture = SectionCapture.begin(Map.of(Identifier.withDefaultNamespace(path), authored), false, enabled);
                try {
                    capture.beginBlock(world, pos, Blocks.STONE.defaultBlockState());
                    var quad = glassFace(sprite, 0, 1, 0, 0, 1);
                    capture.putModelQuad(List.of(), (x,y,z,q,instance) -> {}, 8.125f, 1.25f, 7.75f, quad, new QuadInstance());
                    var frame = capture.encodeLights(1, SectionPos.of(pos), true);
                    int headerEnd = 5 + BridgeWire.SECTION_LIGHTS_HEADER_BYTES;
                    check(frame.getShort(headerEnd - 2) == (enabled ? 1 : 0), "resource-pack lamp works on MC level zero when negotiated");
                    if (enabled) {
                        int first = headerEnd + BridgeWire.SECTION_LIGHT_BYTES + 1;
                        check(frame.get(headerEnd + 5) == (byte) 0x8f && frame.getShort(first + 2) == 768 &&
                                frame.getShort(first + 4) == -256, "light follows the model's section-local translation");
                    }
                } finally { SectionCapture.end(); }
            }
            var dark = new SurfaceEmission.Tile(16, 16);
            var capture = SectionCapture.begin(Map.of(Identifier.withDefaultNamespace(path),
                    new TerrainEmission.Color(0, 0, 0, dark)), false, true);
            try {
                capture.beginBlock(world, pos, Blocks.SEA_LANTERN.defaultBlockState());
                capture.putModelQuad(List.of(), (x,y,z,q,instance) -> {}, 8, 1, 8, glassFace(sprite, 0, 1, 0, 0, 1), new QuadInstance());
                var frame = capture.encodeLights(1, SectionPos.of(pos), true);
                check(frame.get(frame.limit() - 1) == 0 && frame.get(frame.limit() - 3) == (byte) 0x8f,
                        "explicit black mask suppresses the legacy block lamp");
            } finally { SectionCapture.end(); }
        }
    }
}
