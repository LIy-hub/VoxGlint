package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.LevelChunk;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.attribute.BasicFileAttributes;
import java.nio.file.attribute.FileTime;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.Locale;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.function.Supplier;
import java.util.regex.Pattern;

final class RemoteChunkCache {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final boolean ENABLED = Boolean.parseBoolean(System.getProperty("minecraftue.farcache.enabled", "true"));
    private static final long MAX_BYTES = Math.max(0, Long.getLong("minecraftue.farcache.maxBytes", 2L << 30));
    private static final long SNAPSHOT_QUIET_NS = 2_500_000_000L;
    private static final long NOTIFY_QUIET_NS = 750_000_000L;
    private static final long NOTIFY_MAX_WAIT_NS = 1_000_000_000L;
    private static final long QUOTA_RECHECK_NS = TimeUnit.SECONDS.toNanos(2);
    private static final long QUOTA_LOG_NS = TimeUnit.SECONDS.toNanos(30);
    private static final Pattern REGION_NAME = Pattern.compile("r\\.(-?\\d+)\\.(-?\\d+)\\.mca");
    private static final Pattern EXTERNAL_NAME = Pattern.compile("c\\.(-?\\d+)\\.(-?\\d+)\\.mcc");
    private static final int MAX_SNAPSHOTS_PER_TICK = 2;
    private static final int QUEUE_CAPACITY = 512;
    private static final int MAX_DIRTY = 16_384;
    private static final int MAX_NOTICES = 8_192;

    enum Access {
        OFF, READ_ONLY, RECORD;

        static Access forSession(boolean authorized, boolean mayWrite) {
            return !authorized ? OFF : mayWrite ? RECORD : READ_ONLY;
        }
    }

    record Stats(long writtenChunks, int queueDepth, long estimatedDiskBytes, long dropped, Path activePath,
                 boolean recording, long snapshots) {}

    private record Dirty(LevelChunk chunk, long changedAt) {}
    private record WriteKey(Session session, ChunkPos pos) {}
    private record Write(Session session, RemoteChunkNbtWriter.Snapshot snapshot) {}
    private record Clear(Session session, CompletableFuture<Long> result) {}
    record ActiveRegion(Path saveRoot, int x, int z) {
        boolean protects(RegionKey region) {
            return region.directory.startsWith(saveRoot)
                    && Math.abs((long) region.x - x) <= 1 && Math.abs((long) region.z - z) <= 1;
        }
    }
    private record RegionKey(Path directory, int x, int z) {}
    private record DiskFile(Path path, long size, FileTime modified, RegionKey key) {}

    private static final class Session {
        final ClientLevel level;
        final Path base;
        final Path serverRoot;
        final Path saveRoot;
        final Path region;
        final McRegionFiles files;
        final McPalettes palettes;
        final byte[] dimension;
        final int dataVersion;
        // Client thread only. The existing drop hook can still snapshot the removed column through this reference.
        final LinkedHashMap<ChunkPos, Dirty> dirty = new LinkedHashMap<>();
        boolean initialized;
        // Positions only, never snapshots or retained references to new background chunks.
        final LinkedHashSet<ChunkPos> changedWhilePaused = new LinkedHashSet<>();
        // Guarded by the cache monitor.
        final LinkedHashSet<ChunkPos> notices = new LinkedHashSet<>();
        long firstSaved;
        long lastSaved;
        boolean bound;
        boolean refreshWorld;
        // Guarded by directoryLock.
        ActiveRegion activeRegion;

        Session(ClientLevel level, Path base, Path serverRoot, String worldKey, ChunkPos initialPos) {
            this.level = level;
            this.base = base;
            this.serverRoot = serverRoot;
            saveRoot = serverRoot.resolve("world-" + worldKey + "-"
                    + McWorld.minY(level) + "x" + level.getHeight());
            activeRegion = new ActiveRegion(saveRoot, McWorld.x(initialPos) >> 5, McWorld.z(initialPos) >> 5);
            var dimensionId = McWorld.id(level.dimension());
            region = RemoteChunkNbtWriter.regionDirectory(saveRoot, dimensionId);
            dimension = dimensionId.toString().getBytes(StandardCharsets.UTF_8);
            files = new McRegionFiles(saveRoot.getFileName().toString(), level.dimension());
            palettes = McPalettes.of(level);
            dataVersion = McWorld.dataVersion();
        }
    }

    private final ExecutorService worker = Executors.newSingleThreadExecutor(task -> {
        Thread thread = new Thread(task, "VoxGlint-RemoteChunkCache");
        thread.setDaemon(true);
        thread.setPriority(Thread.MIN_PRIORITY + 1);
        return thread;
    });
    private final Object directoryLock = new Object();
    private final LinkedHashMap<WriteKey, Write> queue = new LinkedHashMap<>();
    // Accessed only by the single worker.
    private final RemoteChunkNbtWriter writer = new RemoteChunkNbtWriter();
    private Session writerOwner;
    private volatile Session active;
    private ClientLevel attemptedLevel;
    private boolean attemptedWrite;
    private boolean recording;
    private long snapshots;
    private boolean draining;
    private boolean stopping;
    private Clear clearing;
    private Path quotaScan;
    private long written;
    private long dropped;
    private long diskBytes;
    private volatile boolean quotaExceeded;
    // Accessed only by the worker.
    private long lastQuotaCheck;
    private long lastQuotaLog;

    static boolean permitted() {
        return ENABLED && MAX_BYTES > 0;
    }

    void tick(Minecraft minecraft, Access access) {
        if (access == Access.OFF || !permitted()) {
            suspend();
            return;
        }
        boolean record = access == Access.RECORD;
        if (!record) pause();
        var server = minecraft.getCurrentServer();
        ClientLevel current = server != null && minecraft.getSingleplayerServer() == null
                && minecraft.player != null ? minecraft.level : null;
        if (current != attemptedLevel || (record && active == null && !attemptedWrite)) {
            suspend();
            if (current != null) {
                Path base = minecraft.gameDirectory.toPath().toAbsolutePath().normalize().resolve("voxglint-farcache");
                Path serverRoot = base.resolve(serverKey(server.ip, McRegionFiles.serverType(server)));
                synchronized (this) {
                    if (clearing != null && clearing.session.serverRoot.equals(serverRoot)) return;
                }
                attemptedLevel = current;
                attemptedWrite = record;
                try {
                    Session session = new Session(current, base, serverRoot, McBiomes.worldKey(current), minecraft.player.chunkPosition());
                    synchronized (directoryLock) {
                        if (!regionDirectory(session.base, session.region, record)) return;
                        active = session;
                    }
                } catch (IOException | IllegalArgumentException failure) {
                    LOGGER.warn("VoxGlint could not open the remote far cache at {}", serverRoot, failure);
                }
            }
        }
        Session session = active;
        if (!record || session == null) return;
        recording = true;
        if (!session.initialized) {
            // Quota enforcement can remove files. Do not schedule it during read-only warm-up.
            synchronized (this) {
                quotaExceeded = false;
                quotaScan = session.base;
                startDrain();
            }
            session.initialized = true;
            var chunks = current.getChunkSource().storage.chunks;
            long now = System.nanoTime();
            for (int index = 0; index < chunks.length(); index++) {
                LevelChunk chunk = chunks.get(index);
                if (chunk != null) mark(session, chunk, now);
            }
        }
        for (int i = 0; i < MAX_SNAPSHOTS_PER_TICK * 4 && !session.changedWhilePaused.isEmpty(); i++) {
            changed(current, OrderedEntries.removeFirst(session.changedWhilePaused));
        }
        snapshotDirty(session, MAX_SNAPSHOTS_PER_TICK);
    }

    private void defer(Session session, ChunkPos pos) {
        if (!session.initialized) return; // Initial scan will see the current loaded set.
        session.dirty.remove(pos);
        if (session.changedWhilePaused.add(pos) && session.changedWhilePaused.size() > MAX_DIRTY) {
            OrderedEntries.removeFirst(session.changedWhilePaused);
            synchronized (this) { dropped++; }
        }
    }

    void changed(ClientLevel level, ChunkPos pos) {
        Session session = active;
        if (session == null || session.level != level) return;
        if (!recording) {
            defer(session, pos);
            return;
        }
        LevelChunk chunk = McChunks.loaded(level.getChunkSource(), pos);
        if (chunk != null) mark(session, chunk, System.nanoTime());
    }

    void changed(LevelChunk chunk) {
        Session session = active;
        if (session != null && session.level == chunk.getLevel()) mark(session, chunk, System.nanoTime());
    }

    private void mark(Session session, LevelChunk chunk, long now) {
        if (!recording) {
            defer(session, chunk.getPos());
            return;
        }
        ChunkPos pos = chunk.getPos();
        session.changedWhilePaused.remove(pos);
        if (Math.abs((long) McWorld.x(pos)) > BridgeWire.MAX_DIRTY_CHUNK_COORD
                || Math.abs((long) McWorld.z(pos)) > BridgeWire.MAX_DIRTY_CHUNK_COORD) return;
        session.dirty.remove(pos);
        if (session.dirty.size() == MAX_DIRTY) {
            OrderedEntries.removeFirst(session.dirty);
            synchronized (this) { dropped++; }
        }
        session.dirty.put(pos, new Dirty(chunk, now));
    }

    void dropped(ClientLevel level, ChunkPos pos) {
        Session session = active;
        if (session == null || session.level != level) return;
        session.changedWhilePaused.remove(pos);
        if (!recording) {
            session.dirty.remove(pos);
            return;
        }
        Dirty dirty = session.dirty.get(pos);
        if (dirty != null && snapshot(session, dirty.chunk)) session.dirty.remove(pos);
    }

    private void snapshotDirty(Session session, int budget) {
        long now = System.nanoTime();
        var dirty = session.dirty.values().iterator();
        while (budget-- > 0 && dirty.hasNext()) {
            Dirty entry = dirty.next();
            if (now - entry.changedAt < SNAPSHOT_QUIET_NS) break;
            if (snapshot(session, entry.chunk)) dirty.remove();
            else break;
        }
    }

    private boolean snapshot(Session session, LevelChunk chunk) {
        if (!recording || active != session) return false;
        synchronized (this) {
            if (clearing != null && clearing.session.serverRoot.equals(session.serverRoot)) return false;
        }
        ChunkPos pos = chunk.getPos();
        var sections = chunk.getSections();
        var copies = new ArrayList<RemoteChunkNbtWriter.Section>(sections.length);
        var light = session.level.getLightEngine();
        int minSectionY = McWorld.minSection(chunk);
        try {
            for (int index = 0; index < sections.length; index++) {
                var section = SectionPos.of(pos, minSectionY + index);
                copies.add(new RemoteChunkNbtWriter.Section(sections[index],
                        light.getLayerListener(LightLayer.SKY).getDataLayerData(section),
                        light.getLayerListener(LightLayer.BLOCK).getDataLayerData(section)));
            }
            var snapshot = new RemoteChunkNbtWriter.Snapshot(pos, minSectionY, session.dataVersion, copies);
            synchronized (this) {
                WriteKey key = new WriteKey(session, pos);
                queue.remove(key);
                if (queue.size() == QUEUE_CAPACITY) {
                    OrderedEntries.removeFirst(queue);
                    dropped++;
                }
                queue.put(key, new Write(session, snapshot));
                snapshots++;
                startDrain();
            }
        } catch (RuntimeException failure) {
            synchronized (this) { dropped++; }
            LOGGER.warn("VoxGlint could not snapshot remote chunk {}", pos, failure);
        }
        return true;
    }

    void pause() {
        // Keep the advertised root stable through focus changes. The worker owns queued snapshots.
        recording = false;
    }

    void suspend() {
        pause();
        attemptedWrite = false;
        Session session = active;
        if (session != null) {
            synchronized (directoryLock) { active = null; }
            synchronized (this) {
                dropped += session.dirty.size();
                session.dirty.clear();
                session.notices.clear();
                startDrain();
            }
        }
        attemptedLevel = null;
    }

    void close() {
        suspend();
        synchronized (this) {
            stopping = true;
            startDrain();
        }
        worker.shutdown();
        try {
            if (!worker.awaitTermination(1500, TimeUnit.MILLISECONDS)) {
                LOGGER.warn("VoxGlint remote far cache is still draining at client shutdown");
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        }
    }

    Path saveRoot(ClientLevel level) {
        Session session = active;
        return session != null && session.level == level ? session.saveRoot : null;
    }

    synchronized Stats stats() {
        Session session = active;
        return new Stats(written, queue.size(), diskBytes, dropped, session == null ? null : session.saveRoot,
                recording, snapshots);
    }

    synchronized void unbind() {
        if (active != null) {
            active.bound = false;
            active.notices.clear();
        }
    }

    synchronized boolean needsWorldRefresh() {
        return active != null && active.refreshWorld;
    }

    // Called under the cache monitor with the WORLD enqueue to order it against flushed writes.
    synchronized void bind(boolean notify) {
        if (active == null) return;
        active.bound = notify;
        active.refreshWorld = false;
        active.notices.clear();
    }

    synchronized void publish(LocalTransport.Connection connection, int epoch) {
        Session session = active;
        if (session == null || !session.bound || session.notices.isEmpty()) return;
        long now = System.nanoTime();
        if (now - session.lastSaved < NOTIFY_QUIET_NS && now - session.firstSaved < NOTIFY_MAX_WAIT_NS) return;
        var batch = session.notices.stream().limit(BridgeWire.MAX_DIRTY_CHUNK_BATCH).toList();
        if (connection.sendTerrain(DirtyChunkSaves.encode(epoch, session.dimension, batch))) {
            session.notices.removeAll(batch);
        }
    }

    synchronized CompletableFuture<Long> clearCurrentCache() {
        Session session = active;
        if (session == null || !recording) return CompletableFuture.failedFuture(new IllegalStateException("No active remote far cache"));
        if (clearing != null) return CompletableFuture.failedFuture(new IllegalStateException("Far cache clear is already running"));
        clearing = new Clear(session, new CompletableFuture<>());
        session.changedWhilePaused.clear();
        session.dirty.clear();
        session.notices.clear();
        queue.values().removeIf(write -> write.session.serverRoot.equals(session.serverRoot));
        startDrain();
        return clearing.result;
    }

    private void startDrain() {
        if (!draining) {
            draining = true;
            worker.execute(this::drain);
        }
    }

    private void drain() {
        while (true) {
            Clear clear;
            Write write = null;
            Path scan = null;
            synchronized (this) {
                clear = clearing;
                if (clear == null && quotaScan != null) {
                    scan = quotaScan;
                    quotaScan = null;
                } else if (clear == null && !queue.isEmpty()) {
                    write = OrderedEntries.removeFirst(queue);
                } else if (clear == null && (writerOwner == null || writerOwner == active && !stopping)) {
                    draining = false;
                    return;
                }
            }
            if (clear != null || (scan == null && (write == null || write.session != writerOwner))) closeWriter();
            if (clear != null) runClear(clear);
            else if (scan != null) runQuota(scan);
            else if (write != null) {
                writerOwner = write.session;
                runWrite(write);
            }
        }
    }

    private void closeWriter() {
        writerOwner = null;
        try {
            writer.close();
        } catch (IOException failure) {
            LOGGER.warn("VoxGlint could not close a remote far cache region", failure);
        }
    }

    private void runWrite(Write item) {
        Session session = item.session;
        ChunkPos pos = item.snapshot.pos();
        long now = System.nanoTime();
        if (quotaExceeded && now - lastQuotaCheck >= QUOTA_RECHECK_NS) runQuota(session.base);
        if (!admitWrite()) {
            if (lastQuotaLog == 0 || now - lastQuotaLog >= QUOTA_LOG_NS) {
                LOGGER.warn("VoxGlint remote far cache writes paused: disk quota could not be met at {}", session.base);
                lastQuotaLog = now;
            }
            return;
        }

        Path regionPath = RemoteChunkNbtWriter.regionPath(session.region, pos);
        Path externalPath = RemoteChunkNbtWriter.externalChunkPath(session.region, pos);
        try {
            long before = fileSize(regionPath) + fileSize(externalPath);
            writer.write(session.region, session.files, session.palettes, item.snapshot);
            long after = fileSize(regionPath) + fileSize(externalPath);
            synchronized (directoryLock) {
                session.activeRegion = new ActiveRegion(session.saveRoot, McWorld.x(pos) >> 5, McWorld.z(pos) >> 5);
                if (active != null && active.region.equals(session.region)) active.activeRegion = session.activeRegion;
            }
            updateQuota(diskBytes + after - before, MAX_BYTES);
            if (quotaExceeded) runQuota(session.base);
            synchronized (this) {
                if (++written % 128 == 0) quotaScan = session.base;
                // A rejoined session may point to the same dimension while its previous writes drain.
                Session visible = active;
                if (visible == null || !visible.bound || !visible.region.equals(session.region)) return;
                now = System.nanoTime();
                if (visible.notices.isEmpty()) visible.firstSaved = now;
                visible.notices.add(pos);
                visible.lastSaved = now;
                if (visible.notices.size() > MAX_NOTICES) {
                    visible.notices.clear();
                    visible.refreshWorld = true;
                }
            }
        } catch (IOException | RuntimeException failure) {
            synchronized (this) { dropped++; }
            LOGGER.warn("VoxGlint could not write remote chunk {} to {}", pos, session.region, failure);
            runQuota(session.base);
        }
    }

    private static long fileSize(Path file) throws IOException {
        try {
            return Files.readAttributes(file, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS).size();
        } catch (NoSuchFileException missing) {
            return 0;
        }
    }

    synchronized boolean admitWrite() {
        if (!quotaExceeded) return true;
        dropped++;
        return false;
    }

    synchronized void updateQuota(long remaining, long limit) {
        diskBytes = remaining;
        quotaExceeded = remaining > limit;
    }

    private void runClear(Clear clear) {
        Session session = clear.session;
        long released = 0;
        Exception error = null;
        try {
            released = deleteServerCache(session.base, session.serverRoot);
        } catch (IOException | RuntimeException failure) {
            error = failure;
        }
        try {
            regionDirectory(session.base, session.region, true);
        } catch (IOException | RuntimeException failure) {
            if (error == null) error = failure;
            else error.addSuppressed(failure);
        }
        synchronized (this) {
            if (active != null && active.serverRoot.equals(session.serverRoot)) active.refreshWorld = true;
            quotaExceeded = false;
            clearing = null;
            quotaScan = session.base;
        }
        if (error == null) clear.result.complete(released);
        else clear.result.completeExceptionally(error);
    }

    private void runQuota(Path base) {
        lastQuotaCheck = System.nanoTime();
        try {
            long remaining = enforceQuota(base, MAX_BYTES, directoryLock, () -> active == null ? null : active.activeRegion, writer);
            updateQuota(remaining, MAX_BYTES);
        } catch (IOException | RuntimeException failure) {
            synchronized (this) { quotaExceeded = true; }
            LOGGER.warn("VoxGlint could not finish remote far cache quota enforcement at {}", base, failure);
        }
    }

    static long enforceQuota(Path base, long limit, Object directoryLock, Supplier<ActiveRegion> protection,
                             RemoteChunkNbtWriter writer) throws IOException {
        var regions = new ArrayList<DiskFile>();
        var external = new HashMap<RegionKey, List<DiskFile>>();
        long[] bytes = {0};
        Path realBase = base.toRealPath();
        Files.walkFileTree(base, new SimpleFileVisitor<>() {
            @Override
            public FileVisitResult preVisitDirectory(Path dir, BasicFileAttributes attributes) throws IOException {
                return dir.toRealPath().equals(realBase.resolve(base.relativize(dir)))
                        ? FileVisitResult.CONTINUE : FileVisitResult.SKIP_SUBTREE;
            }

            @Override
            public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) {
                if (attributes.isRegularFile()) {
                    bytes[0] += attributes.size();
                    if (file.getParent().getFileName().toString().equals("region")) {
                        RegionKey region = regionKey(file, REGION_NAME, 0);
                        if (region != null) {
                            regions.add(new DiskFile(file, attributes.size(), attributes.lastModifiedTime(), region));
                        } else {
                            region = regionKey(file, EXTERNAL_NAME, 5);
                            if (region != null) external.computeIfAbsent(region, ignored -> new ArrayList<>())
                                    .add(new DiskFile(file, attributes.size(), attributes.lastModifiedTime(), region));
                        }
                    }
                }
                return FileVisitResult.CONTINUE;
            }
        });
        regions.sort(Comparator.comparing(DiskFile::modified).thenComparing(DiskFile::path));
        synchronized (directoryLock) {
            ActiveRegion current = protection.get();
            for (DiskFile region : regions) {
                if (bytes[0] <= limit) break;
                if (current == null || !region.path.startsWith(current.saveRoot)) {
                    bytes[0] -= evictRegion(region, external.getOrDefault(region.key, List.of()), writer);
                }
            }
            if (current != null) {
                for (DiskFile region : regions) {
                    if (bytes[0] <= limit) break;
                    if (region.path.startsWith(current.saveRoot) && !current.protects(region.key)) {
                        bytes[0] -= evictRegion(region, external.getOrDefault(region.key, List.of()), writer);
                    }
                }
            }
        }
        return bytes[0];
    }

    private static RegionKey regionKey(Path file, Pattern pattern, int coordinateShift) {
        var match = pattern.matcher(file.getFileName().toString());
        if (!match.matches()) return null;
        try {
            return new RegionKey(file.getParent(), Integer.parseInt(match.group(1)) >> coordinateShift,
                    Integer.parseInt(match.group(2)) >> coordinateShift);
        } catch (NumberFormatException invalid) {
            return null;
        }
    }

    private static long evictRegion(DiskFile region, List<DiskFile> external, RemoteChunkNbtWriter writer) {
        try {
            writer.closeRegion(region.path);
            Files.deleteIfExists(region.path);
        } catch (IOException failure) {
            LOGGER.warn("VoxGlint could not evict remote region {}", region.path, failure);
            return 0;
        }
        long freed = region.size;
        for (DiskFile chunk : external) {
            try {
                Files.deleteIfExists(chunk.path);
                freed += chunk.size;
            } catch (IOException failure) {
                LOGGER.warn("VoxGlint could not evict external remote chunk {}", chunk.path, failure);
            }
        }
        return freed;
    }

    static boolean regionDirectory(Path base, Path region, boolean create) throws IOException {
        if (!region.normalize().startsWith(base) || !region.normalize().equals(region)) {
            throw new IOException("Invalid far cache region path: " + region);
        }
        if (create) Files.createDirectories(base);
        else if (Files.notExists(base, LinkOption.NOFOLLOW_LINKS)) return false;
        Path realBase = base.getParent().toRealPath().resolve(base.getFileName());
        if (!base.toRealPath().equals(realBase)) throw new IOException("Unexpected linked far cache root: " + base);
        Path dir = base;
        for (Path part : base.relativize(region)) {
            dir = dir.resolve(part);
            if (Files.notExists(dir, LinkOption.NOFOLLOW_LINKS)) {
                if (!create) return false;
                Files.createDirectory(dir);
            }
            if (!Files.isDirectory(dir, LinkOption.NOFOLLOW_LINKS)
                    || !dir.toRealPath().equals(realBase.resolve(base.relativize(dir)))) {
                throw new IOException("Invalid far cache directory: " + dir);
            }
        }
        return true;
    }

    private static long deleteServerCache(Path base, Path serverRoot) throws IOException {
        if (!serverRoot.getParent().equals(base) || Files.isSymbolicLink(serverRoot)
                || !serverRoot.toRealPath().equals(base.toRealPath().resolve(serverRoot.getFileName()))) {
            throw new IOException("Unexpected remote far cache directory: " + serverRoot);
        }
        Path realRoot = serverRoot.toRealPath();
        long[] released = {0};
        Files.walkFileTree(serverRoot, new SimpleFileVisitor<>() {
            @Override
            public FileVisitResult preVisitDirectory(Path dir, BasicFileAttributes attributes) throws IOException {
                if (!dir.toRealPath().equals(realRoot.resolve(serverRoot.relativize(dir)))) {
                    throw new IOException("Unexpected linked far cache directory: " + dir);
                }
                return FileVisitResult.CONTINUE;
            }

            @Override
            public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file);
                if (attributes.isRegularFile()) released[0] += attributes.size();
                return FileVisitResult.CONTINUE;
            }

            @Override
            public FileVisitResult postVisitDirectory(Path directory, IOException error) throws IOException {
                if (error != null) throw error;
                Files.delete(directory);
                return FileVisitResult.CONTINUE;
            }
        });
        return released[0];
    }

    static String serverKey(String address, String type) {
        String normalizedAddress = address.strip().toLowerCase(Locale.ROOT);
        String normalized = type.strip().toLowerCase(Locale.ROOT) + ":" + normalizedAddress;
        String prefix = normalizedAddress.replaceAll("[^a-zA-Z0-9._-]", "_");
        if (prefix.isEmpty() || prefix.matches("(?:con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\\..*)?")) prefix = "_" + prefix;
        try {
            byte[] hash = MessageDigest.getInstance("SHA-256").digest(normalized.getBytes(StandardCharsets.UTF_8));
            return prefix.substring(0, Math.min(prefix.length(), 32)) + "_" + HexFormat.of().formatHex(hash, 0, 8);
        } catch (NoSuchAlgorithmException impossible) {
            throw new IllegalStateException("Missing SHA-256", impossible);
        }
    }
}
