package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.minecraft.client.Minecraft;
import net.minecraft.client.server.IntegratedServer;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.dimension.DimensionType;
import net.minecraft.world.level.storage.LevelResource;
import org.slf4j.Logger;

import java.io.EOFException;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.UUID;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class IntegratedChunkPreloader {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int MAX_RADIUS = BridgeMath.clamp(Integer.getInteger("minecraftue.pregen.maxRadius", 80), 0, 128);
    private static final int MAX_IN_FLIGHT = 4;
    private static final int MAX_SCAN_PER_TICK = 128;
    private static final long WARMUP_NS = 5_000_000_000L;
    private static final long HEADER_TTL_NS = 2_000_000_000L;
    private static final int OFFSETS_BYTES = 4096;
    private static final ExecutorService HEADERS = Executors.newSingleThreadExecutor(task -> {
        Thread thread = new Thread(task, "VoxGlint-PreloadRegionHeaders");
        thread.setDaemon(true);
        thread.setPriority(Thread.MIN_PRIORITY + 1);
        return thread;
    });

    private static volatile Request request;
    private static final Stats INACTIVE = new Stats(0, 0, 0, 0, ThrottlePolicy.PAUSED);
    // Each state is owned by the server thread. Publish only the immutable diagnostics to the client.
    private static final Map<MinecraftServer, IntegratedChunkPreloader> SERVERS = new ConcurrentHashMap<>();

    record Request(IntegratedServer server, ServerLevel level, UUID player, int near, int radius) {
        // The server uses identity as the cancellation token. A normal client tick must not revoke it.
        static Request refresh(Request previous, IntegratedServer server, ServerLevel level, UUID player, int near, int radius) {
            if (previous != null && previous.server == server && previous.level == level
                    && previous.player.equals(player) && previous.near == near && previous.radius == radius) {
                return previous;
            }
            return new Request(server, level, player, near, radius);
        }
    }
    private record Flight(ChunkPos pos, McPreloadTicket ticket) {}
    record RetryEntry(ChunkPos pos, int attempts, int readyTick) {}
    private record HeaderKey(Path modern, Path legacy) {}
    private record HeaderRead(HeaderKey key, CompletableFuture<Offsets> result) {}
    private record Offsets(ByteBuffer modern, ByteBuffer legacy, long loadedAt) {
        boolean contains(ChunkPos pos) {
            return containsOffset(modern, pos) || containsOffset(legacy, pos);
        }
    }

    record Stats(long submitted, long generated, long skippedOnDisk, int inFlight, ThrottlePolicy throttle) {}

    enum ThrottlePolicy {
        NORMAL(2, MAX_IN_FLIGHT), SLOW(10, 1), PAUSED(0, 0);

        final int interval;
        final int limit;

        ThrottlePolicy(int interval, int limit) {
            this.interval = interval;
            this.limit = limit;
        }

        static ThrottlePolicy sample(double averageMs, double recentPeakMs, boolean paused, long worldAgeNs,
                                     double chunksPerSecond) {
            double effectiveMs = Math.max(averageMs, recentPeakMs * 0.85);
            if (paused || worldAgeNs < WARMUP_NS || chunksPerSecond > 1.5 || effectiveMs >= 40) return PAUSED;
            return effectiveMs < 25 ? NORMAL : SLOW;
        }
    }

    /** Clockwise square rings in increasing Chebyshev distance from the player's chunk. */
    static final class Spiral {
        private final ChunkPos center;
        private final int outer;
        private int ring;
        private int index;

        Spiral(ChunkPos center, int near, int outer) {
            this.center = center;
            this.ring = Math.max(1, near);
            this.outer = outer;
        }

        ChunkPos next() {
            if (ring > outer) return null;
            int edge = 2 * ring;
            int step = index % edge;
            int x;
            int z;
            switch (index / edge) {
                case 0 -> { x = -ring + step; z = -ring; }
                case 1 -> { x = ring; z = -ring + step; }
                case 2 -> { x = ring - step; z = ring; }
                default -> { x = -ring; z = ring - step; }
            }
            if (++index == 4 * edge) {
                ring++;
                index = 0;
            }
            return new ChunkPos(McWorld.x(center) + x, McWorld.z(center) + z);
        }
    }

    static final class Retries {
        private static final int LIMIT = 1024;
        private static final int MAX_ATTEMPTS = 8;
        private static final int COOLDOWN_TICKS = 20;
        private final ArrayDeque<RetryEntry> pending = new ArrayDeque<>();
        private final HashSet<ChunkPos> queued = new HashSet<>();

        boolean canScan() { return pending.size() < LIMIT; }

        RetryEntry poll(int tick) {
            RetryEntry entry = pending.peekFirst();
            if (entry == null || tick - entry.readyTick < 0) return null;
            pending.removeFirst();
            queued.remove(entry.pos);
            return entry;
        }

        // A dependency holder waits for another pass. A holder that reached FEATURES is complete.
        boolean canSchedule(RetryEntry entry, boolean hasHolder, boolean hasFeatures, int tick) {
            if (!hasHolder) return true;
            if (!hasFeatures && entry.attempts < MAX_ATTEMPTS && canScan() && queued.add(entry.pos)) {
                pending.addLast(new RetryEntry(entry.pos, entry.attempts + 1, tick + COOLDOWN_TICKS));
            }
            return false;
        }

        void clear() {
            pending.clear();
            queued.clear();
        }
    }

    private final Map<ChunkPos, Flight> flights = new HashMap<>();
    private final Retries retries = new Retries();
    private final LinkedHashMap<HeaderKey, Offsets> headers = new LinkedHashMap<>(16, 0.75f, true);
    private final MinecraftServer server;
    private ServerLevel level;
    private ServerPlayer player;
    private Path modernRegion;
    private Path legacyRegion;
    private HeaderRead reading;
    private Spiral spiral;
    private ChunkPos center;
    private RetryEntry candidate;
    private int near;
    private int radius;
    private long enteredAt;
    private long lastMotionSample;
    private double previousX;
    private double previousZ;
    private double movementSpeed;
    private int lastScheduledTick;
    private long submitted;
    private long generated;
    private long skippedOnDisk;
    private volatile Stats stats = INACTIVE;
    private long lastFailureLog;
    private ThrottlePolicy throttle = ThrottlePolicy.PAUSED;

    private IntegratedChunkPreloader(MinecraftServer server) {
        this.server = server;
    }

    static void updateRequest(Minecraft minecraft, ServerLevel level, int near) {
        var settings = FarTerrainSettings.current();
        var server = minecraft.getSingleplayerServer();
        var listener = minecraft.getConnection();
        var player = minecraft.player;
        request = MAX_RADIUS > 0 && server != null && level != null && player != null
                && shouldPreload(settings, level.dimension().equals(Level.OVERWORLD),
                        Boolean.getBoolean("minecraftue.preload.allowAllDimensions"))
                && listener != null && listener.getConnection().isConnected()
                ? Request.refresh(request, server, level, player.getUUID(), near, Math.min(settings.radius(), MAX_RADIUS)) : null;
    }

    static boolean shouldPreload(FarTerrainSettings settings, boolean overworld, boolean allowAllDimensions) {
        return settings.allowsGeneration() && (overworld || allowAllDimensions);
    }

    static int maxRadius() {
        return MAX_RADIUS;
    }

    static void suspend() {
        request = null;
    }

    static Stats stats(MinecraftServer server) {
        IntegratedChunkPreloader state = server == null ? null : SERVERS.get(server);
        if (state == null) return INACTIVE;
        Request current = request;
        Stats snapshot = state.stats;
        return current == null || current.server != server || McGeneration.paused(current.server)
                ? new Stats(snapshot.submitted, snapshot.generated, snapshot.skippedOnDisk, snapshot.inFlight, ThrottlePolicy.PAUSED) : snapshot;
    }

    public static void onServerTick(MinecraftServer server) {
        Request current = request;
        IntegratedChunkPreloader state = SERVERS.get(server);
        if (current != null && current.server == server && state == null) {
            state = new IntegratedChunkPreloader(server);
            SERVERS.put(server, state);
        }
        if (state == null) return;
        try {
            state.tick(current != null && current.server == server ? current : null);
        } catch (RuntimeException failure) {
            state.throttle = ThrottlePolicy.PAUSED;
            state.reportFailure("tick", failure);
            state.resetLevel();
        }
        state.publishStats();
    }

    public static void onServerStop(MinecraftServer server) {
        IntegratedChunkPreloader state = SERVERS.remove(server);
        if (state == null) return;
        state.resetLevel();
    }

    private void tick(Request current) {
        ServerPlayer owner = current == null ? null : server.getPlayerList().getPlayer(current.player);
        if (owner == null || owner.level() != current.level) {
            resetLevel();
            throttle = ThrottlePolicy.PAUSED;
            return;
        }
        long now = System.nanoTime();
        if (level != current.level || player != owner) {
            resetLevel();
            level = current.level;
            player = owner;
            Path save = server.getWorldPath(LevelResource.ROOT);
            modernRegion = DimensionType.getStorageFolder(level.dimension(), save).resolve("region");
            legacyRegion = level.dimension().equals(Level.OVERWORLD) ? save.resolve("region") : null;
            enteredAt = now;
            lastMotionSample = now;
            previousX = owner.getX();
            previousZ = owner.getZ();
            movementSpeed = 0;
            lastScheduledTick = server.getTickCount();
        }
        ChunkPos position = owner.chunkPosition();
        if (spiral == null || distance(center, position) > 4 || near != current.near || radius != current.radius) {
            center = position;
            near = current.near;
            radius = current.radius;
            spiral = new Spiral(center, near, radius);
            candidate = null;
            retries.clear();
        }
        double dt = (now - lastMotionSample) / 1_000_000_000.0;
        if (dt >= 0.25) {
            movementSpeed = Math.hypot(owner.getX() - previousX, owner.getZ() - previousZ) / (16 * dt);
            previousX = owner.getX();
            previousZ = owner.getZ();
            lastMotionSample = now;
        }
        int tick = server.getTickCount();
        long[] durations = McGeneration.tickTimes(server);
        long peak = 0;
        // Minecraft records tickCount % durations.length before the TAIL hook.
        for (int age = 0; age < 5; age++) peak = Math.max(peak, durations[Math.floorMod(tick - age, durations.length)]);
        throttle = ThrottlePolicy.sample(McGeneration.averageTickMillis(server), peak / 1_000_000.0,
                McGeneration.paused(server), now - enteredAt, movementSpeed);
        if (throttle == ThrottlePolicy.PAUSED || flights.size() >= throttle.limit
                || tick - lastScheduledTick < throttle.interval) return;

        var chunkMap = level.getChunkSource().chunkMap;
        for (int scanned = 0; scanned < MAX_SCAN_PER_TICK; scanned++) {
            if (candidate == null) {
                candidate = retries.poll(tick);
                if (candidate == null) {
                    if (!retries.canScan()) return;
                    ChunkPos next = spiral.next();
                    if (next == null) return;
                    candidate = new RetryEntry(next, 0, tick);
                }
            }
            ChunkPos pos = candidate.pos;
            if (!McPreloadTicket.valid(pos) || flights.containsKey(pos)) {
                candidate = null;
                continue;
            }
            var holder = McPreloadTicket.holder(chunkMap, pos);
            if (!retries.canSchedule(candidate, holder != null,
                    holder != null && McGeneration.generated(holder), tick)) {
                candidate = null;
                continue;
            }
            Offsets offsets = offsets(pos, now);
            if (offsets == null) return;
            // Leave the candidate and throttle untouched if the client changed the request mid-scan.
            if (request != current) return;
            candidate = null;
            if (offsets.modern == null) continue;
            if (offsets.contains(pos)) {
                skippedOnDisk++;
                continue;
            }
            lastScheduledTick = tick;
            submit(pos);
            return;
        }
    }

    private void submit(ChunkPos pos) {
        ServerLevel target = level;
        var cache = target.getChunkSource();
        var ticket = new McPreloadTicket();
        Flight job = new Flight(pos, ticket);
        flights.put(pos, job);
        try {
            ticket.add(cache, pos);
            submitted++;
            ((dev.minecraftue.bridge.mixin.ServerChunkCacheAccessor) cache).minecraftUe$runDistanceManagerUpdates();
            var holder = McPreloadTicket.holder(cache.chunkMap, pos);
            if (holder == null) throw new IllegalStateException("No updating holder for preload ticket " + pos);
            McGeneration.schedule(server, holder, cache.chunkMap,
                    (chunk, failure) -> complete(target, job, chunk, failure));
        } catch (RuntimeException failure) {
            complete(target, job, null, failure);
        }
    }

    private void complete(ServerLevel target, Flight job, ChunkAccess chunk, Throwable failure) {
        if (!flights.remove(job.pos, job)) return;
        try {
            if (failure != null) reportFailure("generation at " + job.pos, failure);
            if (chunk != null) {
                McPreloadTicket.markUnsaved(chunk);
                DirtyChunkSaves.edit(target, job.pos);
                generated++;
            }
        } catch (RuntimeException completionFailure) {
            reportFailure("completion at " + job.pos, completionFailure);
        } finally {
            release(target, job);
            publishStats();
        }
    }

    private void resetLevel() {
        for (Flight job : flights.values()) release(level, job);
        flights.clear();
        // The original futures are shared with vanilla. Their callbacks ignore retired tickets.
        headers.clear();
        level = null;
        player = null;
        spiral = null;
        candidate = null;
        retries.clear();
    }

    private static void release(ServerLevel target, Flight job) {
        job.ticket.remove(target.getChunkSource(), job.pos);
    }

    private Offsets offsets(ChunkPos pos, long now) {
        if (reading != null && reading.result.isDone()) {
            HeaderRead finished = reading;
            reading = null;
            headers.put(finished.key, finished.result.getNow(null));
            if (headers.size() > 64) OrderedEntries.removeFirst(headers);
        }
        var key = new HeaderKey(RemoteChunkNbtWriter.regionPath(modernRegion, pos),
                legacyRegion == null ? null : RemoteChunkNbtWriter.regionPath(legacyRegion, pos));
        Offsets cached = headers.get(key);
        if (cached != null && now - cached.loadedAt < HEADER_TTL_NS) return cached;
        if (reading == null) reading = new HeaderRead(key, CompletableFuture.supplyAsync(() -> loadOffsets(key), HEADERS));
        return null;
    }

    private static Offsets loadOffsets(HeaderKey key) {
        try {
            return new Offsets(readOffsets(key.modern), key.legacy == null ? null : readOffsets(key.legacy), System.nanoTime());
        } catch (IOException | RuntimeException failure) {
            LOGGER.warn("VoxGlint could not read preload region headers for {}", key.modern, failure);
            return new Offsets(null, null, System.nanoTime());
        }
    }

    static ByteBuffer readOffsets(Path file) throws IOException {
        try (var input = Files.newInputStream(file)) {
            byte[] bytes = input.readNBytes(OFFSETS_BYTES);
            if (bytes.length == 0) return ByteBuffer.allocate(0).asReadOnlyBuffer();
            if (bytes.length != OFFSETS_BYTES) throw new EOFException("Truncated region offset header: " + file);
            return ByteBuffer.wrap(bytes).asReadOnlyBuffer();
        } catch (NoSuchFileException missing) {
            return ByteBuffer.allocate(0).asReadOnlyBuffer();
        }
    }

    static boolean containsOffset(ByteBuffer offsets, ChunkPos pos) {
        int index = (McWorld.x(pos) & 31) + ((McWorld.z(pos) & 31) << 5);
        return offsets != null && offsets.remaining() >= OFFSETS_BYTES && offsets.getInt(index * Integer.BYTES) != 0;
    }

    private static int distance(ChunkPos first, ChunkPos second) {
        return Math.max(Math.abs(McWorld.x(first) - McWorld.x(second)), Math.abs(McWorld.z(first) - McWorld.z(second)));
    }

    private void publishStats() {
        stats = new Stats(submitted, generated, skippedOnDisk, flights.size(), throttle);
    }

    private void reportFailure(String operation, Throwable failure) {
        long now = System.nanoTime();
        if (lastFailureLog == 0 || now - lastFailureLog >= WARMUP_NS) {
            LOGGER.warn("VoxGlint integrated chunk preload failed during {}", operation, failure);
            lastFailureLog = now;
        }
    }
}
