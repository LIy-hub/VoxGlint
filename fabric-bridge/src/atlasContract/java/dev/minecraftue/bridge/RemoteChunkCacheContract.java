package dev.minecraftue.bridge;

import com.mojang.serialization.Lifecycle;
import net.minecraft.SharedConstants;
import net.minecraft.core.MappedRegistry;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.Registries;
import net.minecraft.nbt.NbtIo;
import net.minecraft.resources.ResourceKey;
import net.minecraft.server.Bootstrap;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.storage.RegionFileVersion;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.attribute.FileTime;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.UUID;

final class RemoteChunkCacheContract {
    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        Path scratch = Files.createTempDirectory(Files.createDirectories(Path.of(args[0])), "remote-cache-");
        verifyRoundTrip(scratch);
        verifyServerKeys();
        verifyQuota(scratch);
        verifySessionAccess(scratch);
        verifyPreloadGates();
        verifyPreloadRequests();
        verifyPreloadRetries();
        verifyThrottle();
        verifySpiral();
        System.out.println("Remote chunk cache contract passed.");
    }

    private static void verifySessionAccess(Path scratch) throws Exception {
        for (int mask = 0; mask < 64; ++mask) {
            boolean streaming = (mask & 1) != 0;
            boolean managed = (mask & 2) != 0;
            boolean foreground = (mask & 4) != 0;
            boolean current = (mask & 8) != 0;
            boolean ready = (mask & 16) != 0;
            boolean optIn = (mask & 32) != 0;
            boolean allowed = WorldBridge.TerrainPolicy.canWrite(streaming, managed, foreground, current, ready);
            expect(allowed == (streaming && (!managed || (mask & 28) == 28)), "presentation write mask " + mask);
            var access = RemoteChunkCache.Access.forSession(streaming && optIn, allowed);
            expect((access == RemoteChunkCache.Access.RECORD) == (allowed && optIn), "record mode " + mask);
            expect((access == RemoteChunkCache.Access.OFF) == (!streaming || !optIn), "cache access " + mask);
        }
        Path root = scratch.resolve("session-access");
        Path region = root.resolve("server/world/region");
        expect(!RemoteChunkCache.regionDirectory(root, region, false) && Files.notExists(root),
                "read-only warm-up created directories");
        expect(RemoteChunkCache.regionDirectory(root, region, true) && Files.isDirectory(region),
                "authorized recording did not create region");
        expect(RemoteChunkCache.regionDirectory(root, region, false), "warm-up cannot reuse existing region");
        Path another = root.resolve("server/elsewhere/region");
        expect(!RemoteChunkCache.regionDirectory(root, another, false) && Files.notExists(another.getParent()),
                "read-only access created another dimension");
        try {
            RemoteChunkCache.regionDirectory(root, scratch.resolve("other-root"), true);
            throw new AssertionError("unrelated cache path allowed");
        } catch (java.io.IOException expected) {
            expect(Files.notExists(scratch.resolve("other-root")), "unrelated directory created");
        }
    }

    private static void verifyRoundTrip(Path scratch) throws Exception {
        var defaults = McFixtures.worldLookup().lookupOrThrow(Registries.BIOME);
        var registry = new MappedRegistry<Biome>(Registries.BIOME, Lifecycle.stable());
        defaults.listElements().forEach(biome -> Registry.register(registry, biome.key(), biome.value()));
        registry.freeze();
        var world = new TestWorld(registry);

        var biomePalette = world.biomePalette();
        var plains = TestWorld.biome(registry, Biomes.PLAINS);
        var desert = TestWorld.biome(registry, Biomes.DESERT);
        var multi = world.section(biomePalette);
        var single = world.section();
        var log = Blocks.OAK_LOG.defaultBlockState().setValue(BlockStateProperties.AXIS, net.minecraft.core.Direction.Axis.X);
        for (int y = 0; y < 16; y++) {
            for (int z = 0; z < 16; z++) {
                for (int x = 0; x < 16; x++) {
                    multi.setBlockState(x, y, z, switch ((x + 2 * z + 3 * y) % 3) {
                        case 0 -> Blocks.AIR.defaultBlockState();
                        case 1 -> Blocks.STONE.defaultBlockState();
                        default -> log;
                    });
                }
            }
        }
        int step = world.biomeStep();
        for (int y = 0; y < 4; y++) {
            for (int z = 0; z < 4; z++) {
                for (int x = 0; x < 4; x++) {
                    biomePalette.set(x * step + step / 2, y * step + step / 2, z * step + step / 2,
                            (x + y + z) % 2 == 0 ? plains : desert);
                }
            }
        }
        byte[] sky = pattern(37);
        byte[] block = pattern(67);
        var dimension = McResources.id("voxglint", "custom/highlands");
        var files = new McRegionFiles("contract", ResourceKey.create(Registries.DIMENSION, dimension));
        var pos = new ChunkPos(-33, 65);
        int dataVersion = McWorld.dataVersion();
        var snapshot = new RemoteChunkNbtWriter.Snapshot(pos, -4, dataVersion, List.of(
                new RemoteChunkNbtWriter.Section(multi, new DataLayer(sky), new DataLayer(block)),
                new RemoteChunkNbtWriter.Section(single, null, new DataLayer())));
        multi.setBlockState(0, 0, 0, Blocks.DIAMOND_BLOCK.defaultBlockState());
        biomePalette.set(0, 0, 0, desert);
        sky[0] = 0;
        block[0] = 0;

        Path region = Files.createDirectories(RemoteChunkNbtWriter.regionDirectory(scratch, dimension));
        Path file = RemoteChunkNbtWriter.regionPath(region, pos);
        expect(file.equals(scratch.resolve("dimensions/voxglint/custom/highlands/region/r.-2.2.mca")), "dimension region path");
        try (var writer = new RemoteChunkNbtWriter()) {
            writer.write(region, files, world.palettes(), snapshot);
            // A second reader sees the write while the writer still has its handle open.
            verifyNbt(files, file, region, pos, dataVersion);
            writer.closeRegion(file);
            Path moved = file.resolveSibling("closed.mca");
            Files.move(file, moved);
            Files.move(moved, file);
            writer.write(region, files, world.palettes(), snapshot);
        }
        var offsets = IntegratedChunkPreloader.readOffsets(file);
        expect(offsets.remaining() == 4096, "exact offset header length");
        expect(IntegratedChunkPreloader.containsOffset(offsets, pos), "written chunk offset");
        expect(!IntegratedChunkPreloader.containsOffset(offsets, new ChunkPos(McWorld.x(pos), McWorld.z(pos) + 1)), "empty adjacent offset");
        expect(!IntegratedChunkPreloader.containsOffset(IntegratedChunkPreloader.readOffsets(region.resolve("missing.mca")), pos),
                "absent region file");
        System.out.println("  Anvil round trip, palette data, lighting, and read-only header passed.");
    }

    private static void verifyNbt(McRegionFiles files, Path file, Path region, ChunkPos pos, int dataVersion) throws Exception {
        TestNbt tag;
        try (var reader = files.open(file, region, RegionFileVersion.VERSION_DEFLATE); var input = reader.getChunkDataInputStream(pos)) {
            expect(input != null, "region chunk input");
            tag = new TestNbt(NbtIo.read(input));
        }
        expect(tag.number("DataVersion") == dataVersion && dataVersion >= 2825, "DataVersion");
        expect(tag.number("xPos") == McWorld.x(pos) && tag.number("zPos") == McWorld.z(pos), "chunk coordinates");
        var sections = tag.list("sections", 10);
        expect(sections.size() == 2, "section count");
        var multi = sections.compound(0);
        var single = sections.compound(1);
        expect(multi.number("Y") == -4 && single.number("Y") == -3, "section Y");
        expect(Arrays.equals(multi.bytes("SkyLight"), pattern(37)), "sky light payload");
        expect(Arrays.equals(multi.bytes("BlockLight"), pattern(67)), "block light payload");
        expect(!single.contains("SkyLight") && !single.contains("BlockLight"), "absent light arrays");

        var states = multi.compound("block_states");
        var statePalette = states.list("palette", 10);
        var stateData = states.longs("data");
        expect(statePalette.size() == 3 && stateData.length == 256, "block state palette format");
        for (int index = 0; index < 4096; index++) {
            int x = index & 15;
            int z = (index >>> 4) & 15;
            int y = index >>> 8;
            int expected = (x + 2 * z + 3 * y) % 3;
            var entry = statePalette.compound(unpackIndex(stateData, index, 4));
            expect(entry.string("Name").equals(List.of("minecraft:air", "minecraft:stone", "minecraft:oak_log").get(expected)),
                    "block state at " + index);
            if (expected == 2) expect(entry.compound("Properties").string("axis").equals("x"), "oak log axis");
        }
        var biomes = multi.compound("biomes");
        var biomePalette = biomes.list("palette", 8);
        var biomeData = biomes.longs("data");
        expect(biomePalette.size() == 2 && biomeData.length == 1, "biome palette format");
        for (int index = 0; index < 64; index++) {
            boolean plains = ((index & 3) + ((index >>> 2) & 3) + (index >>> 4)) % 2 == 0;
            expect(biomePalette.string(unpackIndex(biomeData, index, 1))
                    .equals(plains ? "minecraft:plains" : "minecraft:desert"), "biome at " + index);
        }
        var singleStates = single.compound("block_states");
        var singleBiomes = single.compound("biomes");
        expect(singleStates.list("palette", 10).size() == 1 && !singleStates.contains("data"), "single block palette");
        expect(singleBiomes.list("palette", 8).size() == 1 && !singleBiomes.contains("data"), "single biome palette");
    }

    private static int unpackIndex(long[] words, int index, int bits) {
        int entriesPerWord = 64 / bits;
        return (int) (words[index / entriesPerWord] >>> (index % entriesPerWord * bits) & ((1L << bits) - 1));
    }

    private static byte[] pattern(int multiplier) {
        byte[] bytes = new byte[2048];
        for (int index = 0; index < bytes.length; index++) bytes[index] = (byte) (multiplier * (index + 1));
        return bytes;
    }

    private static void verifyServerKeys() {
        var seen = new HashSet<String>();
        for (String address : List.of("[::1]:25565", "[::2]:25565", "x:*?/\\<>|\"", "con.example",
                "_x_", "averylongdomain".repeat(6) + ".one", "averylongdomain".repeat(6) + ".two")) {
            String key = RemoteChunkCache.serverKey(address, "OTHER");
            expect(key.matches("[a-zA-Z0-9._-]{1,32}_[0-9a-f]{16}"), "Windows-safe server key: " + key);
            expect(!key.matches("(?i)(con|prn|aux|nul|com[1-9]|lpt[1-9])\\..*"), "reserved Windows device name");
            expect(seen.add(key), "server keys distinct despite shared prefixes");
        }
        expect(RemoteChunkCache.serverKey(" Example.Org ", "OTHER").equals(RemoteChunkCache.serverKey("example.org", "other")),
                "case and whitespace normalization");
        expect(!RemoteChunkCache.serverKey("example.org", "LAN").equals(RemoteChunkCache.serverKey("example.org", "OTHER")),
                "server type identity");
        System.out.println("  Server keys passed.");
    }

    private static void verifyQuota(Path scratch) throws Exception {
        Path base = Files.createDirectories(scratch.resolve("quota"));
        Path active = base.resolve("server/world-active");
        Path activeFiles = Files.createDirectories(active.resolve("region"));
        Path inactive = Files.createDirectories(base.resolve("server/world-inactive/region"));
        Path protectedRegion = fixture(activeFiles, "r.1.-1.mca", 500);
        Path protectedExternal = fixture(activeFiles, "c.63.-1.mcc", 500);
        Path oldActive = fixture(activeFiles, "r.-2.2.mca", 600);
        Path external = fixture(activeFiles, "c.-33.95.mcc", 600);
        Path newActive = fixture(activeFiles, "r.5.2.mca", 700);
        Path oldest = fixture(inactive, "r.0.0.mca", 1000);
        Path newest = fixture(inactive, "r.0.2.mca", 3000);
        Object lock = new Object();
        var protection = new RemoteChunkCache.ActiveRegion(active, 0, 0);
        try (var writer = new RemoteChunkNbtWriter()) {
            expect(RemoteChunkCache.enforceQuota(base, 6 * 64, lock, () -> protection, writer) == 6 * 64, "phase one bytes");
            expect(!Files.exists(oldest) && Files.exists(newest) && Files.exists(oldActive), "inactive world evicts first");
            expect(RemoteChunkCache.enforceQuota(base, 3 * 64, lock, () -> protection, writer) == 3 * 64, "phase two bytes");
            expect(!Files.exists(newest) && !Files.exists(oldActive) && !Files.exists(external)
                    && Files.exists(newActive), "old active region and its negative-coordinate external chunk evict together");
            long remaining = RemoteChunkCache.enforceQuota(base, 1, lock, () -> protection, writer);
            expect(remaining == 2 * 64 && Files.exists(protectedRegion) && Files.exists(protectedExternal)
                    && !Files.exists(newActive), "active neighborhood and its external files remain");
            var cache = new RemoteChunkCache();
            cache.updateQuota(remaining, 1);
            expect(!cache.admitWrite() && cache.stats().dropped() == 1, "unreleasable quota pauses and counts writes");
            cache.updateQuota(remaining, remaining);
            expect(cache.admitWrite() && cache.stats().dropped() == 1, "quota recovery admits writes");
            cache.close();
        }
        System.out.println("  Disk quota order, external chunk eviction, write pause, and recovery passed.");
    }

    private static void verifyPreloadGates() {
        var defaults = FarTerrainSettings.DEFAULT;
        for (int mask = 0; mask < 128; mask++) {
            boolean enabled = (mask & 1) != 0, auto = (mask & 2) != 0, generate = (mask & 4) != 0;
            boolean overworld = (mask & 8) != 0, override = (mask & 16) != 0;
            boolean cache = (mask & 32) != 0, streaming = (mask & 64) != 0;
            var options = defaults.withEnabled(enabled).withAutoLoad(auto).withGeneration(generate).withMultiplayerCache(cache);
            expect(IntegratedChunkPreloader.shouldPreload(options, overworld, override)
                    == (enabled && auto && generate && (overworld || override)), "generation policy " + mask);
            expect(options.allowsCache(streaming) == (enabled && cache && streaming), "recording policy " + mask);
        }
        for (boolean failed : List.of(false, true)) {
            for (boolean same : List.of(false, true)) {
                expect(!WorldBridge.TerrainPolicy.canBridge(BridgeWire.MAX_HEIGHT + 1, same, failed),
                        "unsupported worlds cannot be recorded");
                expect(WorldBridge.TerrainPolicy.canBridge(BridgeWire.MAX_HEIGHT, same, failed) == !(same && failed),
                        "terrain fallback stops recording without blocking the next world");
            }
        }
    }

    private static void verifyPreloadRequests() {
        UUID player = new UUID(1, 2);
        var first = IntegratedChunkPreloader.Request.refresh(null, null, null, player, 8, 32);
        expect(IntegratedChunkPreloader.Request.refresh(first, null, null, new UUID(1, 2), 8, 32) == first,
                "equivalent client tick must preserve the server's pending request");
        expect(IntegratedChunkPreloader.Request.refresh(first, null, null, player, 9, 32) != first,
                "changed near range cancels the old request");
        expect(IntegratedChunkPreloader.Request.refresh(first, null, null, player, 8, 48) != first,
                "changed outer radius cancels the old request");
        expect(IntegratedChunkPreloader.Request.refresh(first, null, null, new UUID(1, 3), 8, 32) != first,
                "changed player cancels the old request");
        expect(IntegratedChunkPreloader.Request.refresh(null, null, null, player, 8, 32) != first,
                "revocation followed by re-enable must not revive a cancelled request");
        var idle = IntegratedChunkPreloader.stats(null);
        expect(idle.submitted() == 0 && idle.generated() == 0 && idle.skippedOnDisk() == 0 && idle.inFlight() == 0
                && idle.throttle() == IntegratedChunkPreloader.ThrottlePolicy.PAUSED,
                "no integrated server means no preload diagnostics from a previous save");
    }

    private static void verifyPreloadRetries() {
        var retries = new IntegratedChunkPreloader.Retries();
        var low = new IntegratedChunkPreloader.RetryEntry(new ChunkPos(-7, 5), 0, 100);
        var completed = new IntegratedChunkPreloader.RetryEntry(new ChunkPos(8, 9), 0, 100);
        expect(!retries.canSchedule(low, true, false, 100), "low-stage holder defers the candidate");
        expect(!retries.canSchedule(low, true, false, 100), "duplicate dependency does not enqueue twice");
        expect(!retries.canSchedule(completed, true, true, 100), "FEATURES holder skips without retrying");
        expect(retries.poll(119) == null, "dependency observes cooldown");
        var ready = retries.poll(120);
        expect(ready != null && ready.pos().equals(low.pos()) && ready.attempts() == 1
                && retries.canSchedule(ready, false, false, 120), "released dependency can be scheduled");
        expect(retries.poll(120) == null, "no completed or duplicate candidates");
        var exhausted = new IntegratedChunkPreloader.RetryEntry(low.pos(), 8, 120);
        expect(!retries.canSchedule(exhausted, true, false, 120) && retries.poll(140) == null, "bounded retries");
        retries.canSchedule(low, true, false, 140);
        retries.clear();
        expect(retries.poll(160) == null, "reset clears obsolete coordinates");
    }

    private static Path fixture(Path root, String name, long timestamp) throws Exception {
        Path file = Files.write(root.resolve(name), new byte[64]);
        Files.setLastModifiedTime(file, FileTime.fromMillis(timestamp));
        return file;
    }

    private static void verifyThrottle() {
        var normal = IntegratedChunkPreloader.ThrottlePolicy.NORMAL;
        var slow = IntegratedChunkPreloader.ThrottlePolicy.SLOW;
        var paused = IntegratedChunkPreloader.ThrottlePolicy.PAUSED;
        long ready = 5_000_000_000L;
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(24.99, 20, false, ready, 1.5) == normal, "normal threshold");
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(25, 10, false, ready, 0) == slow, "slow threshold");
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(10, 35, false, ready, 0) == slow, "peak-induced slowdown");
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(40, 10, false, ready, 0) == paused, "average pause threshold");
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(20, 48, false, ready, 0) == paused, "peak-induced pause");
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(20, 20, false, ready, 1.51) == paused, "moving player");
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(20, 20, false, ready - 1, 0) == paused, "warmup pause");
        expect(IntegratedChunkPreloader.ThrottlePolicy.sample(20, 20, true, ready, 0) == paused, "integrated server paused");
        expect(normal.interval == 2 && normal.limit == 4 && slow.interval == 10 && slow.limit == 1, "cadence and concurrency");
    }

    private static void verifySpiral() {
        ChunkPos center = new ChunkPos(-10, 18);
        int near = 3;
        int radius = 11;
        var spiral = new IntegratedChunkPreloader.Spiral(center, near, radius);
        var positions = new HashSet<ChunkPos>();
        int lastRing = near;
        for (ChunkPos pos; (pos = spiral.next()) != null;) {
            int ring = Math.max(Math.abs(McWorld.x(pos) - McWorld.x(center)), Math.abs(McWorld.z(pos) - McWorld.z(center)));
            expect(ring >= near && ring <= radius && ring >= lastRing, "outward ring order and bounds");
            expect(positions.add(pos), "duplicate spiral position " + pos);
            lastRing = ring;
        }
        expect(positions.size() == (2 * radius + 1) * (2 * radius + 1) - (2 * near - 1) * (2 * near - 1),
                "every position in the square annulus");
        expect(new IntegratedChunkPreloader.Spiral(center, near, near - 1).next() == null, "empty annulus");
        System.out.println("  Integrated throttle and outward spiral passed.");
    }

    private static void expect(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
