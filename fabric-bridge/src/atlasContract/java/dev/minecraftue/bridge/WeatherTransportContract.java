package dev.minecraftue.bridge;

import com.mojang.serialization.Lifecycle;
import net.minecraft.SharedConstants;
import net.minecraft.core.BlockPos;
import net.minecraft.core.MappedRegistry;
import net.minecraft.core.QuartPos;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.ResourceKey;
import net.minecraft.server.Bootstrap;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.BiomeManager;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.levelgen.Heightmap;

import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Set;

final class WeatherTransportContract {
    private static final int SCENE = 29;
    private static final int SEA_LEVEL = 63;
    private static final int MIN_Y = -64;
    private static final int HEIGHT = 384;
    private static final int VALID = 0x4000;
    private static final int RAIN = 0x1000;
    private static final int SNOW = 0x2000;
    private static final int DRY = 0x0800;
    private static final int COLD = 0x8000;
    private static final int HUMID = DRY | COLD;

    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        var defaults = McFixtures.worldLookup().lookupOrThrow(Registries.BIOME);
        // 26.3 heightmaps test vanilla block tags. Bootstrap alone leaves those tags empty.
        var vanilla = TestPacks.vanilla();
        vanilla.reload();
        vanilla.setSelected(List.of("vanilla"));
        try (var packs = new MultiPackResourceManager(PackType.SERVER_DATA, vanilla.openAllSelected())) {
            TestWorld.blocks(packs);
        }
        check(Heightmap.Types.MOTION_BLOCKING.isOpaque().test(Blocks.STONE.defaultBlockState()),
                "Vanilla stone must block motion before sampling the test chunk");
        var biomes = new MappedRegistry<Biome>(Registries.BIOME, Lifecycle.stable());
        defaults.listElements().forEach(biome -> Registry.register(biomes, biome.key(), biome.value()));
        biomes.freeze();

        expectBiome(biomes, Biomes.PLAINS, 64, RAIN);
        expectBiome(biomes, Biomes.DESERT, 64, DRY);
        expectBiome(biomes, Biomes.BADLANDS, 64, DRY);
        expectBiome(biomes, Biomes.SNOWY_PLAINS, 64, SNOW | COLD);
        expectBiome(biomes, Biomes.ICE_SPIKES, 64, SNOW | COLD);
        expectBiome(biomes, Biomes.FROZEN_OCEAN, 230, SNOW | COLD);
        expectBiome(biomes, Biomes.SWAMP, 64, RAIN | HUMID);
        expectBiome(biomes, Biomes.MANGROVE_SWAMP, 64, RAIN | HUMID);
        expectBiome(biomes, Biomes.JUNGLE, 64, RAIN | HUMID);
        expectBiome(biomes, Biomes.TAIGA, 64, RAIN);
        expectBiome(biomes, Biomes.TAIGA, 300, SNOW | COLD);

        Path output = Files.createDirectories(Path.of(args[0]));
        testChunk(biomes, output);
        verifyNetherEnvironmentState(biomes);
        System.out.println("Weather transport contract passed.");
    }

    private static void verifyNetherEnvironmentState(Registry<Biome> biomes) {
        check(ControlSharedMemory.CAP_NETHER_ATMOSPHERE == (1L << 16), "CAP_NETHER_ATMOSPHERE bit must be 16");
        check(BridgeWire.ENVIRONMENT_STATE_BYTES == 72 && BridgeWire.ENVIRONMENT_STATE_NETHER_BYTES == 80,
                "EnvironmentState base/extended sizes must be 72/80");
        check(EnvironmentState.netherBiome(TestWorld.biome(biomes, Biomes.NETHER_WASTES)) == EnvironmentState.NETHER_BIOME_WASTES,
                "nether_wastes -> 1");
        check(EnvironmentState.netherBiome(TestWorld.biome(biomes, Biomes.CRIMSON_FOREST)) == EnvironmentState.NETHER_BIOME_CRIMSON_FOREST,
                "crimson_forest -> 2");
        check(EnvironmentState.netherBiome(TestWorld.biome(biomes, Biomes.WARPED_FOREST)) == EnvironmentState.NETHER_BIOME_WARPED_FOREST,
                "warped_forest -> 3");
        check(EnvironmentState.netherBiome(TestWorld.biome(biomes, Biomes.SOUL_SAND_VALLEY)) == EnvironmentState.NETHER_BIOME_SOUL_SAND_VALLEY,
                "soul_sand_valley -> 4");
        check(EnvironmentState.netherBiome(TestWorld.biome(biomes, Biomes.BASALT_DELTAS)) == EnvironmentState.NETHER_BIOME_BASALT_DELTAS,
                "basalt_deltas -> 5");
        check(EnvironmentState.netherBiome(TestWorld.biome(biomes, Biomes.PLAINS)) == EnvironmentState.NETHER_BIOME_UNKNOWN,
                "plains -> 0");
        check(EnvironmentState.netherBiome(null) == EnvironmentState.NETHER_BIOME_UNKNOWN, "null biome -> 0");

        check(EnvironmentState.fireResistanceStrength(true, -1, 0.5f) == 1.0f, "infinite fire resistance -> 1.0");
        check(EnvironmentState.fireResistanceStrength(false, 200, 0.5f) == 1.0f, ">100 ticks fire resistance -> 1.0");
        check(EnvironmentState.fireResistanceStrength(false, 100, 0.0f) == 1.0f, "100 ticks partial 0 -> 1.0");
        check(Math.abs(EnvironmentState.fireResistanceStrength(false, 100, 0.5f) - 0.995f) < 1e-6f,
                "100 ticks partial 0.5 -> 0.995");
        check(Math.abs(EnvironmentState.fireResistanceStrength(false, 50, 0.0f) - 0.5f) < 1e-6f,
                "50 ticks -> 0.5");
        check(EnvironmentState.fireResistanceStrength(false, 0, 0.5f) == 0.0f, "expired clamps to 0.0");

        var state = new EnvironmentState(
                EnvironmentState.NETHER, 2, 3, 0x01,
                1.25f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                0x330808, 0.25f, 0.05f, 0.12f,
                42.5f, 0.0f, 0.0f, 0.0f, 0.0f,
                new EnvironmentState.HeldLight(15, 1, 1850),
                EnvironmentState.NETHER_BIOME_WARPED_FOREST,
                EnvironmentState.NETHER_FLAG_FIRE_RESISTANCE,
                0.75f);

        ByteBuffer legacyDefault = state.encode(SCENE);
        ByteBuffer legacyExplicit = state.encode(SCENE, false);
        check(legacyDefault.equals(legacyExplicit), "single-arg encode defaults to 72-byte base packet");
        check(legacyDefault.remaining() == 5 + 72, "72-byte base wire frame size");
        check(legacyDefault.getInt() == 1 + 72 && Byte.toUnsignedInt(legacyDefault.get()) == BridgeWire.ENVIRONMENT_STATE,
                "72-byte frame length and type");
        byte[] basePayload = new byte[72];
        legacyDefault.get(basePayload);
        check(!legacyDefault.hasRemaining(), "72-byte frame consumed");

        ByteBuffer extended = state.encode(SCENE, true);
        check(extended.remaining() == 5 + 80, "80-byte extended wire frame size");
        check(extended.getInt() == 1 + 80 && Byte.toUnsignedInt(extended.get()) == BridgeWire.ENVIRONMENT_STATE,
                "80-byte frame length and type");
        byte[] extendedPrefix = new byte[72];
        extended.get(extendedPrefix);
        check(java.util.Arrays.equals(basePayload, extendedPrefix), "80-byte prefix matches 72-byte payload byte-for-byte");
        check(Byte.toUnsignedInt(extended.get()) == EnvironmentState.NETHER_BIOME_WARPED_FOREST, "netherBiome byte");
        check(Byte.toUnsignedInt(extended.get()) == EnvironmentState.NETHER_FLAG_FIRE_RESISTANCE, "netherFlags byte");
        check(Short.toUnsignedInt(extended.getShort()) == 0, "reserved u16 must be 0");
        check(Math.abs(extended.getFloat() - 0.75f) < 1e-6f, "fireResistance float");
        check(!extended.hasRemaining(), "80-byte frame consumed");
        var optics = new FluidRuns.Profile("lab:metal",3,0xfca531,128,0x9c07,0xdd8822);
        check(state.encode(SCENE,false, optics).equals(state.encode(SCENE)), "no optics on legacy environment");
        var rich = state.encode(SCENE,true,optics);
        check(rich.remaining()==93 && rich.getInt(0)==89 && rich.getInt(85)==0x01fca531
                && Short.toUnsignedInt(rich.getShort(89))==0x9c07 && rich.getShort(91)==0, "fluid optics extension");
        check(rich.slice(4,81).equals(state.encode(SCENE,true).slice(4,81)), "environment prefix unchanged");
    }

    private static void expectBiome(Registry<Biome> biomes, ResourceKey<Biome> key, int y, int bits) {
        BlockPos pos = new BlockPos(-23, y, 71);
        var holder = TestWorld.biome(biomes, key);
        int encoded = Short.toUnsignedInt(PrecipitationGridStream.encodeColumn(y - MIN_Y, holder, pos, SEA_LEVEL));
        check(encoded == (VALID | bits | (y - MIN_Y)), "Incorrect column bits for " + key + " at y=" + y);
        System.out.printf("%s y=%d native=%s cell=0x%04x%n", McWorld.id(key), y,
                McWorld.precipitation(holder.value(), pos, SEA_LEVEL), encoded);
    }

    private static void testChunk(Registry<Biome> biomes, Path output) throws Exception {
        ChunkPos chunkPos = new ChunkPos(-2, 3);
        var chunk = TestWorld.chunk(chunkPos, LevelHeightAccessor.create(MIN_Y, HEIGHT), biomes);
        place(chunk, 4, 63, 4, Blocks.STONE);
        place(chunk, 12, 63, 4, Blocks.SAND);
        place(chunk, 4, 63, 12, Blocks.ICE);
        place(chunk, 12, 63, 12, Blocks.STONE);
        place(chunk, 12, 70, 12, Blocks.GLASS);
        place(chunk, 5, 319, 4, Blocks.STONE);
        Heightmap.primeHeightmaps(chunk, Set.of(Heightmap.Types.MOTION_BLOCKING));

        var plains = TestWorld.biome(biomes, Biomes.PLAINS);
        var desert = TestWorld.biome(biomes, Biomes.DESERT);
        var snow = TestWorld.biome(biomes, Biomes.SNOWY_PLAINS);
        var swamp = TestWorld.biome(biomes, Biomes.SWAMP);
        BiomeManager interpolator = new BiomeManager((x, y, z) -> {
            if (QuartPos.toSection(x) != McWorld.x(chunkPos) || QuartPos.toSection(z) != McWorld.z(chunkPos)) {
                return null;
            }
            if ((z & 3) < 2) {
                return (x & 3) < 2 ? plains : desert;
            }
            return (x & 3) < 2 ? snow : swamp;
        }, 74631L);
        var cursor = new BlockPos.MutableBlockPos();
        short[] cells = PrecipitationGridStream.sampleChunk(chunk, SEA_LEVEL, (source, pos) -> interpolator.getBiome(pos), cursor);
        expectCell(cells, 4, 4, VALID | RAIN | 128);
        expectCell(cells, 12, 4, VALID | DRY | 128);
        expectCell(cells, 4, 12, VALID | SNOW | COLD | 128);
        expectCell(cells, 12, 12, VALID | RAIN | HUMID | 135);
        expectCell(cells, 5, 4, VALID | RAIN | HEIGHT);
        expectCell(cells, 4, 5, VALID | RAIN);
        int missing = 0;
        for (short cell : cells) {
            if (cell == 0) missing++;
        }
        check(missing > 0 && missing < 100, "Missing biome sources must leave only the affected border columns invalid");
        short[] loaded = PrecipitationGridStream.sampleChunk(chunk, SEA_LEVEL,
                (source, pos) -> plains, cursor);
        for (short cell : loaded) {
            check((cell & VALID) != 0, "Complete source data must leave no invalid columns");
        }

        ByteBuffer frame = PrecipitationGridStream.encodeChunk(SCENE, chunkPos, cells);
        ByteBuffer reader = frame.duplicate();
        check(reader.getInt() == 525 && reader.get() == 35, "Frame keeps the v28 ChunkPrecipitation size and type");
        check(reader.getInt() == SCENE && reader.getInt() == -2 && reader.getInt() == 3,
                "Frame keeps scene and signed chunk coordinates");
        for (short cell : cells) {
            check(reader.getShort() == cell, "Columns must serialize in lz * 16 + lx order");
        }
        check(!reader.hasRemaining(), "Frame is fully consumed");
        Files.write(output.resolve("chunk-precipitation-v28.bin"), frame.array());

        place(chunk, 12, 70, 12, Blocks.AIR);
        chunk.getOrCreateHeightmapUnprimed(Heightmap.Types.MOTION_BLOCKING).update(12, 70, 12, Blocks.AIR.defaultBlockState());
        expectCell(PrecipitationGridStream.sampleChunk(chunk, SEA_LEVEL, (source, pos) -> interpolator.getBiome(pos), cursor), 12, 12,
                VALID | RAIN | HUMID | 128);
        System.out.printf("Chunk=(-2,3) scene=%d missing=%d glassTop=71 openTop=64 maxTop=320%n", SCENE, missing);
    }

    private static void place(ProtoChunk chunk, int x, int y, int z, net.minecraft.world.level.block.Block block) {
        TestWorld.place(chunk, chunk.getPos().getBlockAt(x, y, z), block);
    }

    private static void expectCell(short[] cells, int x, int z, int expected) {
        int actual = Short.toUnsignedInt(cells[z * 16 + x]);
        check(actual == expected, "Incorrect cell (" + x + "," + z + "): expected " + expected + ", got " + actual);
        System.out.printf("local=(%d,%d) cell=0x%04x%n", x, z, actual);
    }

    private static void check(boolean good, String reason) {
        if (!good) throw new AssertionError(reason);
    }
}
