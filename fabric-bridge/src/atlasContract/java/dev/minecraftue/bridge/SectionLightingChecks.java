package dev.minecraftue.bridge;

import net.minecraft.SharedConstants;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.server.Bootstrap;
import net.minecraft.world.level.block.AbstractFurnaceBlock;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.LiquidBlock;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import net.minecraft.world.level.block.state.properties.Half;
import net.minecraft.world.level.material.FluidState;

import java.nio.ByteBuffer;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/** Exercise identical light and vegetation records with actual block states from the selected game. */
abstract class SectionLightingChecks {
    static final int SURFACE = 1 << 6;
    static final int COVERED = 1 << 7;

    static BlockPos checkWorld() {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        FluidProfileContract.verifyPacks();
        BlockPos origin = new BlockPos(15, 31, -1);
        BlockState stone = Blocks.STONE.defaultBlockState();
        BlockState lantern = Blocks.SEA_LANTERN.defaultBlockState();
        BlockState lava = Blocks.LAVA.defaultBlockState();
        Fixture world = new Fixture();
        expect(world, origin, lantern, SURFACE | 0x3f, "all six faces on a floating lantern");

        for (Direction direction : Direction.values()) {
            world.states.put(origin.relative(direction), stone);
        }
        expect(world, origin, lantern, SURFACE, "sealed lantern");
        expect(world, origin, lava, SURFACE, "sealed lava");
        world.states.remove(origin.above());
        expect(world, origin, lantern, SURFACE | face(Direction.UP), "open ceiling across section boundary");
        world.states.put(origin.east(), Blocks.GLASS.defaultBlockState());
        int twoFaces = SURFACE | face(Direction.UP) | face(Direction.EAST);
        expect(world, origin, lantern, twoFaces, "transparent neighbor and two open faces");
        world.states.put(origin.above(), lava);
        expect(world, origin, lava, SURFACE | face(Direction.EAST), "shared lava face omitted");
        world.states.put(origin.east(), stone);
        expect(world, origin, lava, SURFACE, "buried and contiguous lava contributes no light");
        check(encodedCount(world, origin, lava) == 0, "buried emitters must be omitted from wire records");
        world.states.remove(origin.above());
        expect(world, origin, lava, SURFACE | face(Direction.UP), "reopening sealed lava");

        for (boolean supported : new boolean[]{false, true}) {
            var liquid = SectionCapture.begin(Map.of());
            try {
                liquid.lavaFaces = supported;
                liquid.beginBlock(world, origin, lava);
                var packet = liquid.encodeLights(7, SectionPos.of(origin), true);
                int level = Byte.toUnsignedInt(packet.get(5 + BridgeWire.SECTION_LIGHTS_HEADER_BYTES + 5));
                check(level == (supported ? 0x2f : 15), "negotiated lava source");
            } finally {
                SectionCapture.end();
            }
        }

        BlockState furnace = Blocks.FURNACE.defaultBlockState().setValue(AbstractFurnaceBlock.LIT, true)
                .setValue(AbstractFurnaceBlock.FACING, Direction.EAST);
        expect(world, origin, furnace, SURFACE, "furnace top opening cannot substitute for blocked mouth");
        world.states.remove(origin.east());
        expect(world, origin, furnace, SURFACE | face(Direction.EAST), "furnace front facing east");
        expect(world, origin, Blocks.LIGHT.defaultBlockState(), 0, "invisible light retains a center source");
        expect(world, origin, Blocks.TORCH.defaultBlockState(), 0, "torch retains a center source");
        expect(world, origin, Blocks.BEACON.defaultBlockState(), 0, "beacon transparent model retains a center source");
        var enclosedFixture = new Fixture();
        for (Direction direction : Direction.values()) enclosedFixture.states.put(origin.relative(direction), stone);
        var smallLantern = Blocks.LANTERN.defaultBlockState();
        expect(enclosedFixture, origin, smallLantern, SURFACE, "six opaque neighbors seal a point fixture");
        enclosedFixture.states.put(origin.north(), Blocks.GLASS.defaultBlockState());
        expect(enclosedFixture, origin, smallLantern, 0, "a glass opening keeps one point fixture");

        SectionCapture capture = SectionCapture.begin(Map.of());
        try {
            capture.beginBlock(world, origin, lantern);
            var frame = capture.encodeLights(7, SectionPos.of(origin), true);
            check(frame.getInt() == 1 + BridgeWire.SECTION_LIGHTS_HEADER_BYTES + BridgeWire.SECTION_LIGHT_BYTES
                            && Byte.toUnsignedInt(frame.get()) == BridgeWire.SECTION_LIGHTS && frame.getInt() == 7,
                    "record length and scene");
            frame.position(frame.position() + 12);
            check(frame.getShort() == 1 && Short.toUnsignedInt(frame.getShort()) == 0xfff, "one corner block");
            check(readRgb(frame) == 0xd9f4ff, "palette supplies light color when the model has no emission data");
            check(Byte.toUnsignedInt(frame.get()) == 15 && Byte.toUnsignedInt(frame.get()) == twoFaces
                            && !frame.hasRemaining(), "level and two faces in separate bytes");
        } finally {
            SectionCapture.end();
        }

        // The production SceneMeshStream uses the same dispatch for every block change.
        Set<Long> affected = new HashSet<>();
        SectionPos.aroundAndAtBlockPos(origin.east().asLong(), affected::add);
        check(affected.contains(SectionPos.of(origin).asLong()) && affected.contains(SectionPos.of(origin.east()).asLong()),
                "an edit across X=15/16 marks the emitter's section");
        testCoveredLamp(origin);
        testSculkClusters();
        testVoxelTail();
        testLavaFlow();
        return origin;
    }

    private static void checkStaticProxy(BlockPos origin) {
        // Stand in for an already validated MI block. The surrogate's MC fluid state
        // stays empty; the falling cell above would otherwise generate an impact.
        var world = new Fixture();
        var wet = Blocks.WATER.defaultBlockState().getFluidState();
        var profile = new FluidRuns.Profile("lab:proxy", 2, 0x123456, 255, 0, 0x123456);
        var profiles = new FluidProfiles(Map.of(wet.getType(), profile), Map.of(Blocks.STONE, wet.getType()));
        world.states.put(origin, Blocks.STONE.defaultBlockState());
        world.states.put(origin.above(), Blocks.WATER.defaultBlockState()
                .setValue(LiquidBlock.LEVEL, 8));
        var capture = new WaterCapture();
        capture.profiles = profiles;
        capture.useRegion(world);
        var cell = capture.cell(origin);
        check(world.getFluidState(origin).isEmpty() && profiles.get(cell.fluid().getType()) == profile
                && profiles.proxy(world.getBlockState(origin.above())) == null, "proxy optical identity only");
        check(!cell.falling() && cell.flow().lengthSqr() == 0 && cell.strength() == 0 && cell.turbulence() == 0
                && cell.impact() == 0 && cell.drop() == 0 && cell.corners()[0] == 1, "static proxy motion");
    }

    private static void checkFluidRoutes(BlockPos origin, ChunkSectionLayer layer) {
        checkStaticProxy(origin);
        var world = new Fixture();
        var water = Blocks.WATER.defaultBlockState();
        var lava = Blocks.LAVA.defaultBlockState();
        var wet = water.getFluidState();
        var hot = lava.getFluidState();
        for (int family : new int[]{1, 2}) {
            var profiles = new FluidProfiles(Map.of(
                    wet.getType(), new FluidRuns.Profile("lab:water", family, 0xaabbff, 255),
                    hot.getType(), new FluidRuns.Profile("lab:lava", family == 1 ? 1 : 3, 0xffffff, 192)));
            var capture = SectionCapture.begin(Map.of());
            try {
                capture.lavaFaces = true;
                capture.profiles = profiles;
                capture.water().profiles = profiles;
                world.states.put(origin, water);
                capture.beginBlock(world, origin, water);
                capture.setFluid(wet);
                capture.selectLayer(layer, 0);
                capture.setFluid(null);
                var other = origin.east();
                world.states.put(other, lava);
                capture.beginBlock(world, other, lava);
                capture.setFluid(hot);
                capture.selectLayer(layer, 4);
                capture.setFluid(null);
                var buckets = capture.bucketsFor(layer, 8, new int[BridgeWire.TERRAIN_BUCKETS]);
                check(capture.fluidRuns != null, "fluid source ranges");
                check((buckets[0] & SectionCapture.BUCKET_MASK) ==
                        (family == 1 ? BridgeWire.CUTOUT : BridgeWire.WATER), "water routing");
                check((buckets[1] & SectionCapture.BUCKET_MASK) ==
                        (family == 1 ? BridgeWire.CUTOUT : BridgeWire.SOLID), "lava routing");
                check(((buckets[1] & 0x80) != 0) == (family == 2), "lava velocity encoding");
                check(profiles.get(wet.getType()).family() == family && profiles.get(hot.getType()).family() == (family == 1 ? 1 : 3),
                        "camera follows profile ownership");
            } finally {
                SectionCapture.end();
            }
        }
    }

    static void testVegetationBuckets(BlockPos origin, ChunkSectionLayer cutout) {
        checkFluidRoutes(origin, cutout);
        var world = new Fixture();
        BlockState[] plants = {
                McTerrain.shortGrass().defaultBlockState(),
                Blocks.TALL_GRASS.defaultBlockState(),
                Blocks.SUGAR_CANE.defaultBlockState(),
                Blocks.DANDELION.defaultBlockState(),
                Blocks.WHEAT.defaultBlockState(),
                Blocks.VINE.defaultBlockState(),
                Blocks.LILY_PAD.defaultBlockState()
        };
        BlockState[] nonPlantCutouts = {
                Blocks.RAIL.defaultBlockState(),
                Blocks.REDSTONE_WIRE.defaultBlockState(),
                Blocks.COBWEB.defaultBlockState()
        };
        for (boolean enabled : new boolean[]{true, false}) {
            var capture = SectionCapture.begin(Map.of(), enabled);
            try {
                int vertex = 0;
                for (BlockState plant : plants) {
                    capture.beginBlock(world, origin, plant);
                    capture.selectLayer(cutout, vertex);
                    vertex += 4;
                }
                for (BlockState other : nonPlantCutouts) {
                    capture.beginBlock(world, origin, other);
                    capture.selectLayer(cutout, vertex);
                    vertex += 4;
                }
                capture.beginBlock(world, origin, Blocks.OAK_LEAVES.defaultBlockState());
                capture.selectLayer(cutout, vertex);
                vertex += 4;

                int[] counts = new int[BridgeWire.TERRAIN_BUCKETS];
                byte[] packed = capture.bucketsFor(cutout, vertex, counts);
                check(counts[BridgeWire.CUTOUT_NO_SHADOW] == (plants.length + nonPlantCutouts.length) * 4,
                        "plants and thin non-plant cutouts stay in CUTOUT_NO_SHADOW");
                check(counts[BridgeWire.FOLIAGE] == 4, "leaves stay in FOLIAGE");
                int expectedPlant = BridgeWire.CUTOUT_NO_SHADOW | (enabled ? BridgeWire.FACE_VEGETATION : 0);
                for (int i = 0; i < plants.length; i++) {
                    check((packed[i] & 0xff) == expectedPlant,
                            "plant " + plants[i] + " enabled=" + enabled + " entry=" + (packed[i] & 0xff));
                }
                for (int i = 0; i < nonPlantCutouts.length; i++) {
                    check((packed[plants.length + i] & 0xff) == BridgeWire.CUTOUT_NO_SHADOW,
                            "non-plant cutout must not set FACE_VEGETATION: " + nonPlantCutouts[i]);
                }
                check((packed[plants.length + nonPlantCutouts.length] & 0xff) == BridgeWire.FOLIAGE,
                        "leaves must not set FACE_VEGETATION");
            } finally {
                SectionCapture.end();
            }
        }
    }

    private static void testVoxelTail() {
        var world = new Fixture();
        var section = SectionPos.of(-2, -1, 3);
        var base = section.origin();
        world.states.put(base, Blocks.STONE.defaultBlockState());
        world.states.put(base.east(), Blocks.STONE.defaultBlockState());
        world.states.put(base.south(), Blocks.OAK_SLAB.defaultBlockState());
        world.states.put(base.above(), Blocks.GLASS.defaultBlockState());
        world.states.put(base.offset(15, 15, 15), Blocks.SEA_LANTERN.defaultBlockState());
        var volume = SectionVoxels.capture(section, world, GlassFilterMaterials.EMPTY);
        var legacy = SectionMeshEncoder.encode(section, Map.of(), null);
        var mesh = SectionMeshEncoder.encode(section, Map.of(), null, volume);
        check(mesh.getInt(0) == mesh.remaining() - 4 && mesh.remaining() == legacy.remaining() + volume.remaining(),
                "optional tail counts toward the shared lease");
        check(mesh.slice(5, legacy.remaining() - 5).equals(legacy.position(5)), "legacy mesh payload preserved");
        mesh.position(legacy.limit());
        check(mesh.slice().equals(volume) && mesh.getInt() == SectionVoxels.MAGIC, "VXG1 tail starts after metadata");
        int runs = Short.toUnsignedInt(mesh.getShort()), words = Short.toUnsignedInt(mesh.getShort());
        int[] cells = new int[4096];
        int end = 0;
        for (int i = 0; i < runs; ++i) {
            int count = Short.toUnsignedInt(mesh.getShort());
            java.util.Arrays.fill(cells, end, end + count, mesh.getInt());
            end += count;
        }
        check(end == 4096 && words * 4 == mesh.remaining(), "RLE covers one section exactly");
        check(cells[0] == cells[1] && cells[0] > 0 && cells[2] == 0, "hidden solids and air");
        check(cells[16] == SectionVoxels.SHAPE && mesh.getInt() > 0 && mesh.getInt() == 1
                && mesh.getInt() == 0 && mesh.getInt() == 0x804080, "bottom slab retains the half-block gap");
        check((cells[256] & SectionVoxels.FILTER) != 0 && ((cells[4095] >>> 24) & 15) == 15,
                "glass, emission and native X/Z/Y order");
        var retained = volume.duplicate();
        var plain = new Fixture();
        plain.states.put(base.offset(15, 15, 15), Blocks.STONE.defaultBlockState());
        var capture = SectionCapture.begin(Map.of());
        try {
            var next = SectionVoxels.capture(section, plain, GlassFilterMaterials.EMPTY, capture);
            check(next.getShort(4) == 2 && (next.getInt(16) & 0x0f000000) == 0,
                    "a former light slot is cleared before sparse emission writes");
        } finally {
            SectionCapture.end();
        }
        check(mesh.slice(legacy.limit(), retained.remaining()).equals(retained),
                "reusing worker storage preserves the previous queued VXG1 tail");
        check(SectionVoxels.withLight(cells[16], 4, 11) == 0x800da000
                        && SectionVoxels.withLight(cells[16] | 2047, 0, 0) == 0x800807ff
                        && SectionVoxels.withLight(0, 4, 11) == 0xb4,
                "light in slab gaps preserves the reference, including a known dark cell");
        world.states.clear();
        check(SectionVoxels.capture(section, world, GlassFilterMaterials.EMPTY).remaining() == 14,
                "an empty section compresses to one run");
        world.states.put(base, Blocks.LIGHT.defaultBlockState());
        var invisible = SectionVoxels.capture(section, world, GlassFilterMaterials.EMPTY);
        check(invisible.remaining() == 14 && invisible.getInt(10) == 0,
                "an invisible light is not an opaque emitter");
        var thin = SectionVoxels.filterWord(new GlassFilterMaterials.Material(.78f, .24f, .025f, .125f));
        check(thin == (SectionVoxels.OCCUPIED | SectionVoxels.FILTER | 0x03c73d06),
                "thin panes preserve authored low transmittance instead of rounding it to black");
        var thick = SectionVoxels.filterWord(new GlassFilterMaterials.Material(1, .5f, 0, 4));
        check(thick == (SectionVoxels.OCCUPIED | SectionVoxels.FILTER | 0x0aff8000),
                "long attenuation lengths use reciprocal scale and preserve exact black");
        var sky = new net.minecraft.world.level.chunk.DataLayer(15);
        var block = new net.minecraft.world.level.chunk.DataLayer(0);
        check(SectionVoxels.encodeAir(true, null, null) == null && SectionVoxels.encodeAir(true, sky, block) == null
                        && SectionVoxels.encodeAir(false, null, block) == null,
                "no extra payload for missing or fully sunlit air");
        sky.fill(0);
        var dark = SectionVoxels.encodeAir(true, sky, null);
        check(dark.remaining() == 14 && dark.getInt(10) == 0, "fully dark air does not become sky");
        sky.set(3, 2, 1, 4);
        block.set(3, 2, 1, 11);
        var shaded = SectionVoxels.encodeAir(true, sky, block);
        check(shaded.getShort(4) == 3 && shaded.getShort(8) == 3 + 2 * 256 + 16 && shaded.getInt(16) == 0xb4,
                "shadowed air preserves both native light layers in X/Z/Y order");
        sky.fill(15);
        check(SectionVoxels.encodeAir(true, sky, block).getInt(16) == 0xbf
                        && SectionVoxels.encodeAir(false, null, block).getInt(16) == 0xb0
                        && SectionVoxels.encodeAir(true, null, block) == null,
                "sunlit and skyless sections keep block light without assuming an unknown sky layer is dark");
        block.fill(8);
        check(SectionVoxels.encodeAir(false, null, block).getInt(10) == 0x80,
                "uniform block light in skyless air uses one run");
    }

    private static void testLavaFlow() {
        var world = new Fixture();
        var lava = Blocks.LAVA.defaultBlockState();
        var at = new BlockPos(15, 4, -1);
        world.states.put(at, lava);
        int still = new LavaFlow(world).corner(new BlockPos(0, 0, -16), 16, 4.88f, 16);
        check(still == 0x80800000, "still pool has zero transport");
        world.states.put(at.east(), lava.setValue(BlockStateProperties.LEVEL, 4));
        int left = new LavaFlow(world).corner(new BlockPos(0, 0, -16), 16, 4.52f, 16);
        int right = new LavaFlow(world).corner(new BlockPos(16, 0, 0), 0, 4.52f, 0);
        check(left == right && ((left >>> 16) & 255) < 128, "shared corner flows east across both section edges");

        world.states.clear();
        var falling = lava.setValue(BlockStateProperties.LEVEL, 8);
        for (int i = 0; i < 24; ++i) world.states.put(at.above(i), falling);
        var jet = new LavaFlow(world);
        int toe = jet.corner(new BlockPos(0, 0, -16), 16, 4, 16);
        int mid = jet.corner(new BlockPos(0, 16, -16), 16, 0, 16);
        int lip = jet.corner(new BlockPos(0, 16, -16), 16, 11, 16);
        check((toe & 255) == 254 && (mid & 255) == 0, "impact restricted to the toe");
        check((mid & 0xff00) > (lip & 0xff00) && (mid >>> 8 & 255) == 252, "jet saturates within the section halo");
    }

    static void testCoveredLamp(BlockPos origin) {
        var world = new Fixture();
        for (Direction face : Direction.values()) {
            world.states.put(origin.relative(face), Blocks.NETHERRACK.defaultBlockState());
        }
        world.states.put(origin.below(), Blocks.MAGMA_BLOCK.defaultBlockState());
        var bulb = TestTerrain.lamp()
                .defaultBlockState().setValue(BlockStateProperties.LIT, true);
        var trapdoor = Blocks.OAK_TRAPDOOR.defaultBlockState().setValue(BlockStateProperties.HALF, Half.BOTTOM);
        int topFace = SURFACE | face(Direction.UP);
        world.states.put(origin.above(), trapdoor);
        expect(world, origin, bulb, topFace | COVERED, "closed bottom trapdoor intersects the light's hover space");
        var capture = SectionCapture.begin(Map.of());
        try {
            capture.beginBlock(world, origin, bulb);
            var extended = capture.encodeLights(7, SectionPos.of(origin), true);
            var legacy = capture.encodeLights(7, SectionPos.of(origin), false);
            check(Byte.toUnsignedInt(extended.get(extended.limit() - 1)) == (topFace | COVERED), "covered face on the wire");
            check(Byte.toUnsignedInt(legacy.get(legacy.limit() - 1)) == topFace, "legacy face flags remain compatible");
        } finally {
            SectionCapture.end();
        }
        world.states.put(origin.above(), trapdoor.setValue(BlockStateProperties.HALF, Half.TOP));
        expect(world, origin, bulb, topFace, "top trapdoor is above the hover space");
        world.states.put(origin.above(), Blocks.GLASS.defaultBlockState());
        expect(world, origin, bulb, topFace, "transparent blocks retain the exposed light");
        world.states.remove(origin.above());
        expect(world, origin, bulb, topFace, "removing the cover restores the exposed light");
    }

    static int readRgb(ByteBuffer frame) {
        return Byte.toUnsignedInt(frame.get()) << 16 | Byte.toUnsignedInt(frame.get()) << 8 | Byte.toUnsignedInt(frame.get());
    }

    static void testSculkClusters() {
        var origin = new BlockPos(-32, 32, -48);
        var section = SectionPos.of(origin);
        var sculk = Blocks.SCULK.defaultBlockState();
        var vein = Blocks.SCULK_VEIN.defaultBlockState().setValue(BlockStateProperties.DOWN, true);
        var stone = Blocks.DEEPSLATE.defaultBlockState();
        int countOffset = 5 + BridgeWire.SECTION_LIGHTS_HEADER_BYTES - Short.BYTES;
        for (var state : List.of(sculk, vein)) {
            var world = new Fixture();
            var at = origin.offset(15, 3, 8);
            for (var face : Direction.values()) world.states.put(at.relative(face), stone);
            var buried = SectionCapture.begin(Map.of(), false, true);
            try {
                buried.beginBlock(world, at, state);
                check(buried.encodeLights(7, section, true).getShort(countOffset) == 0, "buried " + state);
            } finally {
                SectionCapture.end();
            }
            // The only light-transmitting face is in the next section.
            world.states.put(at.east(), Blocks.GLASS.defaultBlockState());
            var exposed = SectionCapture.begin(Map.of(), false, false, true, false);
            try {
                exposed.beginBlock(world, at, state);
                var packet = exposed.encodeLights(7, section, true);
                packet.position(countOffset);
                check(packet.getShort() == 1 && packet.getShort() == 0x83f && readRgb(packet) == 0x16c8d8 &&
                                packet.get() == 3 && packet.get() == (SURFACE | face(Direction.EAST)) && !packet.hasRemaining(),
                        "one standard level-3 light on the exposed boundary face of " + state);
            } finally {
                SectionCapture.end();
            }
        }

        var world = new Fixture();
        for (int y : new int[]{2, 10}) {
            for (int z = -1; z <= 16; ++z) for (int x = -1; x <= 16; ++x) {
                world.states.put(origin.offset(x, y - 1, z), stone);
                world.states.put(origin.offset(x, y, z), (x < 0 || x >= 16 || z < 0 || z >= 16) ? stone
                        : x % 2 == 0 ? sculk : vein);
            }
        }
        var dense = SectionCapture.begin(Map.of(), false, true);
        try {
            // Reverse scan order to assert that equal-distance ties use the position, irrespective of iteration order.
            for (int y : new int[]{10, 2}) for (int z = 15; z >= 0; --z) for (int x = 15; x >= 0; --x) {
                var at = origin.offset(x, y, z);
                dense.beginBlock(world, at, world.getBlockState(at));
            }
            var packet = dense.encodeLights(7, section, true);
            check(packet.equals(dense.encodeLights(7, section, false)), "repeat encoding must preserve cluster count and layout");
            packet.position(countOffset);
            check(packet.getShort() == 8, "512 exposed blocks must fit eight cluster lights");
            for (int z : new int[]{3, 11}) for (int y : new int[]{2, 10}) for (int x : new int[]{3, 11}) {
                check(packet.getShort() == (x | y << 4 | z << 8) && readRgb(packet) == 0x16c8d8 &&
                                packet.get() == 6 && packet.get() == (SURFACE | face(Direction.UP)),
                        "dense cluster emits from its closest exposed face");
            }
            check(!packet.hasRemaining(), "no per-block lights or extra fields");
        } finally {
            SectionCapture.end();
        }
    }

    static int encodedCount(Fixture world, BlockPos pos, BlockState state) {
        SectionCapture capture = SectionCapture.begin(Map.of());
        try {
            capture.beginBlock(world, pos, state);
            return Short.toUnsignedInt(capture.encodeLights(7, SectionPos.of(pos), true).getShort(5 + 16));
        } finally {
            SectionCapture.end();
        }
    }

    static int face(Direction face) {
        return 1 << face.get3DDataValue();
    }

    static void expect(Fixture world, BlockPos pos, BlockState state, int flags, String label) {
        int actual = SectionCapture.lightFaces(world, pos, state);
        check(actual == flags, label + " expected=" + flags + " actual=" + actual);
    }

    static void check(boolean value, String message) {
        if (!value) {
            throw new AssertionError(message);
        }
    }

    static final class Fixture implements TestBlocks {
        final Map<BlockPos, BlockState> states = new HashMap<>();

        @Override
        public BlockEntity getBlockEntity(BlockPos pos) {
            return null;
        }

        @Override
        public BlockState getBlockState(BlockPos pos) {
            return states.getOrDefault(pos, Blocks.AIR.defaultBlockState());
        }

        @Override
        public FluidState getFluidState(BlockPos pos) {
            return getBlockState(pos).getFluidState();
        }

        @Override
        public int getHeight() {
            return 384;
        }

    }
}
