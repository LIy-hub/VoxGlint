package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import it.unimi.dsi.fastutil.longs.Long2LongLinkedOpenHashMap;
import it.unimi.dsi.fastutil.longs.Long2ObjectOpenHashMap;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import org.slf4j.Logger;

import java.lang.invoke.MethodHandle;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.locks.StampedLock;

import static dev.minecraftue.bridge.ExternalLodProvider.Access.field;
import static dev.minecraftue.bridge.ExternalLodProvider.Access.method;
import static dev.minecraftue.bridge.ExternalLodProvider.Access.type;
import static dev.minecraftue.bridge.ExternalLodProvider.Access.virtual;
import static dev.minecraftue.bridge.VoxyIngestTickEvent.Phase.*;

/** Supplies the normal Voxy ingest worker while the client level render is suspended. */
public final class VoxyClientIngest {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int MAX_SECTIONS_PER_TICK = 6;
    private static final int MAX_NATIVE_BACKLOG = 64;
    private static final int MAX_IN_FLIGHT = 48;
    private static final int MAX_PENDING_COLUMNS = 8192;
    private static final int SEED_SLOTS_PER_TICK = 256;
    private static final int MAX_QUEUE_CHECKS_PER_TICK = 24;
    private static final long TICK_BUDGET_NS = 250_000L;

    private static final ConcurrentHashMap<LevelChunkSection, Ticket> OWNED = new ConcurrentHashMap<>();
    private static final ThreadLocal<Ticket> EXECUTING = new ThreadLocal<>();
    private final PendingSections pending = new PendingSections(MAX_PENDING_COLUMNS);
    private final Long2ObjectOpenHashMap<Ticket> submitted = new Long2ObjectOpenHashMap<>();
    private ClientLevel level;
    private Object worldId;
    private Object instance;
    private Object engine;
    private int seedSlot;
    private long sectionMask;
    private boolean active;
    private boolean bindingFailed;
    private long snapshotsSubmitted;
    private long snapshotsFinished;
    private long nativeBackpressure;
    private long noLight;
    private long maximumTickNs;
    private long maximumTickUnixMs;
    private int maximumTickScene;
    private long rejected;

    void tick(ClientLevel current, SectionPos focus, int scene) {
        if (bindingFailed) return;
        var sample = VoxyIngestTickEvent.start(scene);
        try {
            tickWithService(current, focus, scene, sample);
        } finally {
            if (sample != null) {
                sample.pendingColumns = pending.size();
                sample.finish();
            }
        }
    }

    private void tickWithService(ClientLevel current, SectionPos focus, int scene, VoxyIngestTickEvent sample) {
        Api api = Api.INSTANCE;
        if (api == null) return;
        long start = System.nanoTime();
        if (sample != null) sample.enter(WORLD);
        try {
            Object currentInstance = (Object) api.instance.invokeExact();
            retireCompleted(currentInstance);
            if (level != current || instance != currentInstance) {
                if (sample != null) sample.worldInitialized = true;
                clear();
                level = current;
                instance = currentInstance;
                worldId = (Object) api.worldId.invokeExact((Level) current);
                sectionMask = PendingSections.mask(current.getSectionsCount());
                pending.offer(McWorld.pack(focus.chunk()), sectionMask);
            }
            if (instance == null || worldId == null || !(boolean) api.enabled.invokeExact(instance, worldId)) {
                if (active) clear();
                return;
            }
            active = true;
            if (sample != null) sample.enter(SEED);
            seed(current, start);
            if (pending.isEmpty()) return;
            if (sample != null) sample.enter(NATIVE_GATE);
            Object service = (Object) api.service.invokeExact(instance);
            int nativeJobs = (int) api.taskCount.invokeExact(service);
            if (sample != null) sample.nativeJobs = nativeJobs;
            int slots = Math.min(MAX_SECTIONS_PER_TICK, Math.min(MAX_NATIVE_BACKLOG - nativeJobs, MAX_IN_FLIGHT - submitted.size()));
            if (slots <= 0) {
                nativeBackpressure++;
                return;
            }
            StampedLock lock = (StampedLock) api.worldLock.invokeExact(instance);
            var worlds = (HashMap<?, ?>) api.worlds.invokeExact(instance);
            long lockStamp = lock.tryReadLock();
            if (lockStamp == 0) {
                if (sample != null) sample.worldBusy = true;
                return;
            }
            try {
                if (!(boolean) api.running.invokeExact(instance)) return;
                Object currentEngine = worlds.get(worldId);
                if (currentEngine == null) return;
                if (engine != null && currentEngine != engine) {
                    clear();
                    return;
                }
                engine = currentEngine;
                if (sample != null) sample.enter(SEARCH);
                dispatch(api, current, focus.y(), start, slots, sample);
            } finally {
                lock.unlockRead(lockStamp);
            }
        } catch (Exception | LinkageError failure) {
            bindingFailed = true;
            rejected++;
            clear();
            LOGGER.error("VoxGlint could not feed the Voxy client ingest service", failure);
        } catch (Throwable failure) {
            if (failure instanceof Error error) throw error;
            bindingFailed = true;
            rejected++;
            clear();
            LOGGER.error("VoxGlint could not feed the Voxy client ingest service", failure);
        } finally {
            long elapsed = System.nanoTime() - start;
            if (elapsed > maximumTickNs) {
                maximumTickNs = elapsed;
                maximumTickUnixMs = System.currentTimeMillis();
                maximumTickScene = scene;
            }
        }
    }

    private void seed(ClientLevel level, long start) {
        var chunks = level.getChunkSource().storage.chunks;
        if (seedSlot >= chunks.length() && pending.size() < MAX_PENDING_COLUMNS / 2 && pending.wasSaturated()) {
            seedSlot = 0;
        }
        // Guarantee that preloading the cache never consumes the section submission budget.
        long deadline = start + TICK_BUDGET_NS / 3;
        int end = Math.min(seedSlot + SEED_SLOTS_PER_TICK, chunks.length());
        while (seedSlot < end && pending.size() < MAX_PENDING_COLUMNS) {
            var chunk = chunks.get(seedSlot++);
            if (chunk != null && chunk.getLevel() == level) pending.offer(McWorld.pack(chunk.getPos()), sectionMask);
            if ((seedSlot & 15) == 0 && System.nanoTime() >= deadline) break;
        }
    }

    private void dispatch(Api api, ClientLevel level, int focusY, long start, int slots,
                          VoxyIngestTickEvent sample) throws Throwable {
        var chunks = level.getChunkSource();
        var light = chunks.getLightEngine();
        var block = light.getLayerListener(LightLayer.BLOCK);
        var sky = light.getLayerListener(LightLayer.SKY);
        int remaining = Math.min(pending.size(), MAX_QUEUE_CHECKS_PER_TICK);
        int produced = 0, checked = 0;
        while (remaining-- > 0 && !pending.isEmpty() && produced < slots) {
            if ((produced > 0 || checked >= 4) && System.nanoTime() - start >= TICK_BUDGET_NS) break;
            checked++;
            long key = pending.firstColumn();
            ChunkPos position = McWorld.unpack(key);
            LevelChunk chunk = McChunks.loaded(chunks, position);
            if (chunk == null || chunk.getLevel() != level) {
                pending.remove(key);
                continue;
            }
            if (!McWorld.lightReady(light, position, BridgeMath.clamp(focusY, McWorld.minSection(level), McWorld.maxSection(level)))) {
                noLight++;
                pending.defer(key);
                continue;
            }
            int preferred = BridgeMath.clamp(focusY - McWorld.minSection(level), 0, chunk.getSections().length - 1);
            int index = pending.nearestSection(key, preferred);
            int sectionY = McWorld.minSection(level) + index;
            var section = SectionPos.of(position, sectionY);
            long sectionKey = section.asLong();
            if (submitted.containsKey(sectionKey)) {
                pending.defer(key);
                continue;
            }
            if (sample != null) sample.enter(SNAPSHOT);
            LevelChunkSection snapshot = McWorld.snapshot(chunk.getSection(index));
            if (sample != null) sample.copiedSections++;
            DataLayer blockLight = block.getDataLayerData(section);
            DataLayer skyLight = sky.getDataLayerData(section);
            var ticket = watch(snapshot, instance);
            boolean accepted = false;
            try {
                accepted = submitRaw(api.raw, engine, snapshot, McWorld.x(position), sectionY, McWorld.z(position), blockLight, skyLight, sample);
            } finally {
                if (!accepted) OWNED.remove(snapshot);
                if (sample != null) sample.enter(SEARCH);
            }
            if (!accepted) {
                nativeBackpressure++;
                pending.defer(key);
                break;
            }
            submitted.put(sectionKey, ticket);
            pending.complete(key, index);
            snapshotsSubmitted++;
            if (sample != null) sample.submittedSections++;
            produced++;
        }
    }

    static boolean submitRaw(MethodHandle raw, Object engine, LevelChunkSection snapshot, int x, int y, int z,
                             DataLayer blockLight, DataLayer skyLight, VoxyIngestTickEvent sample) throws Throwable {
        // invokeExact needs DataLayer in its call-site descriptor for both nullable arguments.
        DataLayer blockSnapshot = blockLight == null ? null : blockLight.copy();
        DataLayer skySnapshot = skyLight == null ? null : skyLight.copy();
        if (sample != null) sample.enter(ENQUEUE);
        return (boolean) raw.invokeExact(engine, snapshot, x, y, z, blockSnapshot, skySnapshot);
    }

    private void retireCompleted(Object currentInstance) {
        var iterator = submitted.values().iterator();
        while (iterator.hasNext()) {
            Ticket ticket = iterator.next();
            if (ticket.done) {
                iterator.remove();
                snapshotsFinished++;
            } else if (ticket.instance != currentInstance) {
                // A retiring Voxy instance can abandon queued jobs on shutdown.
                // Its captured chunks can never be submitted to the new instance.
                OWNED.remove(ticket.snapshot);
                iterator.remove();
            }
        }
    }

    void chunkChanged(ClientLevel level, ChunkPos position) {
        Minecraft mc = Minecraft.getInstance();
        if (!mc.isSameThread()) {
            mc.execute(() -> chunkChanged(level, position));
            return;
        }
        if (active && this.level == level) pending.offer(McWorld.pack(position), sectionMask);
    }

    void sectionChanged(ClientLevel level, long sectionKey) {
        Minecraft mc = Minecraft.getInstance();
        if (!mc.isSameThread()) {
            mc.execute(() -> sectionChanged(level, sectionKey));
            return;
        }
        if (!active || this.level != level) return;
        int index = SectionPos.y(sectionKey) - McWorld.minSection(level);
        if (index < 0 || index >= level.getSectionsCount()) return;
        pending.offer(McWorld.pack(SectionPos.x(sectionKey), SectionPos.z(sectionKey)), 1L << index);
    }

    void chunkDropped(ClientLevel level, ChunkPos position) {
        Minecraft mc = Minecraft.getInstance();
        if (!mc.isSameThread()) {
            mc.execute(() -> chunkDropped(level, position));
            return;
        }
        if (active && this.level == level) pending.remove(McWorld.pack(position));
    }

    void clear() {
        if (level == null) return;
        active = false;
        level = null;
        worldId = instance = engine = null;
        pending.clear();
        seedSlot = 0;
        // Upstream already owns the captured sections. Keep their completion tickets
        // until the next tick so switching back promptly cannot queue an older duplicate.
    }

    Map<String, Object> diagnostics() {
        return JsonWriter.object("active", active, "pendingColumns", pending.size(), "inFlight", submitted.size(),
                "submittedSections", snapshotsSubmitted, "finishedSections", snapshotsFinished,
                "nativeBackpressure", nativeBackpressure, "waitingForLight", noLight,
                "overflow", pending.overflow, "maxTickMicros", maximumTickNs / 1000.0,
                "maxTickUnixMs", maximumTickUnixMs, "maxTickScene", maximumTickScene, "errors", rejected);
    }

    public static void started(LevelChunkSection section) {
        if (OWNED.isEmpty()) return;
        var ticket = OWNED.remove(section);
        if (ticket != null) EXECUTING.set(ticket);
    }

    static Ticket watch(LevelChunkSection section, Object instance) {
        var ticket = new Ticket(section, instance);
        OWNED.put(section, ticket);
        return ticket;
    }

    public static void finished() {
        var ticket = EXECUTING.get();
        if (ticket == null) return;
        EXECUTING.remove();
        ticket.done = true;
    }

    static final class Ticket {
        final LevelChunkSection snapshot;
        final Object instance;
        volatile boolean done;
        Ticket(LevelChunkSection snapshot, Object instance) {
            this.snapshot = snapshot;
            this.instance = instance;
        }
    }

    static final class PendingSections {
        private final Long2LongLinkedOpenHashMap masks = new Long2LongLinkedOpenHashMap();
        private final int limit;
        private boolean saturated;
        private long overflow;

        PendingSections(int limit) { this.limit = limit; }
        int size() { return masks.size(); }
        boolean isEmpty() { return masks.isEmpty(); }
        long firstColumn() { return masks.firstLongKey(); }
        void defer(long column) { masks.getAndMoveToLast(column); }
        void remove(long column) { masks.remove(column); }
        void clear() { masks.clear(); saturated = false; }

        static long mask(int sections) {
            return sections >= Long.SIZE ? -1L : (1L << sections) - 1;
        }

        void offer(long column, long dirtySections) {
            if (dirtySections == 0) return;
            long previous = masks.get(column);
            if (previous == 0 && masks.size() >= limit) {
                saturated = true;
                overflow++;
                return;
            }
            masks.put(column, previous | dirtySections);
        }

        boolean wasSaturated() {
            if (!saturated) return false;
            saturated = false;
            return true;
        }

        int nearestSection(long column, int preferred) {
            long dirty = masks.get(column);
            int lower = 63 - Long.numberOfLeadingZeros(dirty & (-1L >>> (63 - preferred)));
            int higher = Long.numberOfTrailingZeros(dirty & (-1L << preferred));
            if (lower < 0) return higher;
            if (higher == 64) return lower;
            return preferred - lower <= higher - preferred ? lower : higher;
        }

        void complete(long column, int section) {
            long remaining = masks.get(column) & ~(1L << section);
            if (remaining == 0) masks.remove(column);
            else masks.putAndMoveToLast(column, remaining);
        }
    }

    private static final class Api {
        private static final Api INSTANCE = bind();
        private static final String VOXY = "me.cortex.voxy.";
        final MethodHandle instance;
        final MethodHandle worldId;
        final MethodHandle worldLock;
        final MethodHandle worlds;
        final MethodHandle running;
        final MethodHandle enabled;
        final MethodHandle service;
        final MethodHandle taskCount;
        final MethodHandle raw;

        private Api() throws ReflectiveOperationException {
            var common = type(VOXY + "commonImpl.VoxyCommon");
            var instances = type(VOXY + "commonImpl.VoxyInstance");
            var identifiers = type(VOXY + "commonImpl.WorldIdentifier");
            var engine = type(VOXY + "common.world.WorldEngine");
            var ingest = type(VOXY + "common.world.service.VoxelIngestService");
            instance = method(common, "getInstance", Object.class, new Class<?>[0]);
            worldId = method(identifiers, "of", Object.class, new Class<?>[]{Level.class}, Level.class);
            worldLock = field(instances, "activeWorldLock", StampedLock.class, Object.class);
            worlds = field(instances, "activeWorlds", HashMap.class, Object.class);
            running = virtual(instances, "isRunning", boolean.class);
            enabled = method(instances, "isIngestEnabled", boolean.class, new Class<?>[]{identifiers}, Object.class, Object.class);
            service = virtual(instances, "getIngestService", Object.class);
            taskCount = virtual(ingest, "getTaskCount", int.class);
            raw = method(ingest, "rawIngest", boolean.class,
                    new Class<?>[]{engine, LevelChunkSection.class, int.class, int.class, int.class, DataLayer.class, DataLayer.class},
                    Object.class, LevelChunkSection.class, int.class, int.class, int.class, DataLayer.class, DataLayer.class);
        }

        private static Api bind() {
            try {
                return new Api();
            } catch (ReflectiveOperationException | LinkageError failure) {
                LOGGER.error("VoxGlint could not bind Voxy cold-world ingestion", failure);
                return null;
            }
        }
    }
}
