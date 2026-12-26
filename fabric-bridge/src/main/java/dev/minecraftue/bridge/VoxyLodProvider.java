package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import it.unimi.dsi.fastutil.ints.Int2IntOpenHashMap;
import it.unimi.dsi.fastutil.ints.Int2LongOpenHashMap;
import it.unimi.dsi.fastutil.ints.Int2ObjectOpenHashMap;
import it.unimi.dsi.fastutil.longs.Long2IntOpenHashMap;
import it.unimi.dsi.fastutil.longs.Long2LongLinkedOpenHashMap;
import it.unimi.dsi.fastutil.longs.Long2ObjectOpenHashMap;
import it.unimi.dsi.fastutil.longs.LongArrayList;
import it.unimi.dsi.fastutil.longs.LongIterator;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.state.BlockState;
import org.slf4j.Logger;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.invoke.VarHandle;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.locks.LockSupport;
import java.util.concurrent.locks.StampedLock;
import java.util.function.BooleanSupplier;
import java.util.function.LongConsumer;

/** Reads Voxy's live world and its configured section backend on the same bridge worker. */
final class VoxyLodProvider extends ExternalLodProvider.Adapter {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int MAX_DETAIL = VoxyLodIndex.ROOT_DETAIL;
    static final int EDGE = 32;
    private static final int VOLUME = EDGE * EDGE * EDGE;
    private static final int INDEX_MARGIN = VoxyLodIndex.ROOT_EDGE;
    private static final int WALK_BUDGET = 256;
    private static final int QUEUE_LIMIT = 512;
    private static final int EXTRA_PAGE_LIMIT = 512;
    private static final int MODEL_WAIT_LIMIT = 128;
    private static final long EXTRA_WIRE_LIMIT = 24L * 1024 * 1024;
    private static final long REFINING = 1L; // Low bit is only used by the in-memory walk, never a storage key.
    private static final ScanCancelled SCAN_CANCELLED = new ScanCancelled();

    private final Api api;
    private final NativeWorld nativeWorld;
    private final Object mapper;
    private final VoxyLodModels models;
    private final Long2LongLinkedOpenHashMap modelWait;
    private final Int2ObjectOpenHashMap<Biome> modelBiomes;
    private final Object storage;
    private final Object tracker;
    private final StampedLock worldLock;
    private final HashMap<?, ?> activeWorlds;
    private final long[] snapshot = new long[VOLUME];
    private final Int2LongOpenHashMap stateIds = new Int2LongOpenHashMap();
    private final Int2IntOpenHashMap biomeIds = new Int2IntOpenHashMap();
    private final PaletteLookup statePalette = this::state;
    private final PaletteLookup biomePalette = this::biome;
    private final LongLinkedOpenHashSet initial = new LongLinkedOpenHashSet();
    private final LongLinkedOpenHashSet extra = new LongLinkedOpenHashSet();
    private final LongLinkedOpenHashSet updates = new LongLinkedOpenHashSet();
    private final LongLinkedOpenHashSet removals = new LongLinkedOpenHashSet();
    private final LongOpenHashSet sent = new LongOpenHashSet();
    private final VoxyStrictPages strictPages;
    private final LongOpenHashSet strictFallbackSent;
    private final Long2IntOpenHashMap extraSent = new Long2IntOpenHashMap();
    private final VoxyLodIndex index = new VoxyLodIndex();
    private final LongArrayList walk = new LongArrayList();
    private final Thread indexWorker;
    private volatile VoxyLodIndex.Scope requestedIndex;
    private volatile IndexBatch readyIndex;
    private volatile Throwable indexFailure;
    private volatile boolean stopIndex;
    private VoxyLodProjection.Camera camera;
    private VoxyLodProjection projection;
    private VoxyLodProjection walkProjection;
    private boolean discover = true;
    private long indexScans;
    private long cameraUpdates;
    private long extraPublished;
    private long extraWireBytes;
    private long extraDeferred;
    private int projectedDetails;
    private LongLinkedOpenHashSet transferred = new LongLinkedOpenHashSet();
    private int scanX;
    private int scanZ;
    private int consecutiveUpdates;
    private int workSinceRemoval;
    private int baseBeforeExtra;
    private long activeReads;
    private long pendingKey;
    private int pendingKind;
    private int pendingFlags;
    private int pendingBytes;
    private boolean pendingExtra;
    private boolean pendingEviction;
    private boolean pending;

    static NativeWorld find(Api api, View view) throws Throwable {
        Object instance = (Object) api.instance.invokeExact();
        if (instance == null) return null;
        Object id = (Object) api.worldId.invokeExact((Level) view.level());
        if (id == null) return null;
        Object engine = (Object) api.findWorld.invokeExact(instance, id);
        return engine == null ? null : new NativeWorld(instance, id, engine);
    }

    VoxyLodProvider(Api api, NativeWorld nativeWorld, View view, BooleanSupplier stopped,
                    VoxyModelSnapshots.Catalog modelCatalog) throws Throwable {
        super(view, stopped);
        this.api = api;
        this.nativeWorld = nativeWorld;
        mapper = (Object) api.mapper.invokeExact(nativeWorld.engine);
        models = modelCatalog == null ? null : new VoxyLodModels(modelCatalog);
        modelWait = models == null ? null : new Long2LongLinkedOpenHashMap();
        modelBiomes = models == null ? null : new Int2ObjectOpenHashMap<>();
        strictPages = view.voxyStrictDetail() < 0 ? null : new VoxyStrictPages(view, QUEUE_LIMIT / 2, this::removeRegular);
        strictFallbackSent = strictPages == null ? null : new LongOpenHashSet();
        storage = (Object) api.storage.invokeExact(nativeWorld.engine);
        tracker = (Object) api.tracker.invokeExact(nativeWorld.engine);
        worldLock = (StampedLock) api.worldLock.invokeExact(nativeWorld.instance);
        activeWorlds = (HashMap<?, ?>) api.worlds.invokeExact(nativeWorld.instance);
        scanX = view.x();
        scanZ = view.z();
        stateIds.defaultReturnValue(-1L);
        biomeIds.defaultReturnValue(-1);
        indexWorker = BridgeThreads.daemon("VoxGlint Voxy key index", this::indexLoop);
        requestIndex(false);
        ExternalLodHooks.subscribeVoxy(this);
        indexWorker.start();
    }

    @Override public int source() { return ExternalLodEncoder.VOXY; }
    @Override public Object identity() { return nativeWorld.engine; }
    @Override public long activeReads() { return activeReads; }

    VoxyModelSnapshots.Catalog modelCatalog() { return models == null ? null : models.catalog; }

    boolean modelCatalogCurrent() {
        return models == null || VoxyModelSnapshots.current(mapper) == models.catalog;
    }

    void activateModels() {
        VoxyModelSnapshots.useUploads(this, modelCatalog());
    }

    boolean publishModels(ExternalLodEncoder encoder, ExternalLodRing ring) throws Throwable {
        return models == null || pendingKind != ExternalLodEncoder.UPSERT
                || (modelCatalogCurrent() && models.publish(encoder, ring, this::modelBiome));
    }

    @Override
    public void move(View next) {
        super.move(next);
        trackMovement();
    }

    void camera(VoxyLodProjection.Camera next) throws Throwable {
        if (next == null || next.scene() != view.scene() || next == camera) return;
        Object configuration = (Object) api.configuration.invokeExact();
        float size = (float) api.subdivisionSize.invokeExact(configuration);
        if (!(size > 0) || !Float.isFinite(size)) throw new IllegalStateException("Invalid Voxy subdivision size: " + size);
        var previous = camera;
        camera = next;
        var updated = VoxyLodProjection.update(projection, next, size);
        if (updated != projection) {
            projection = updated;
            cameraUpdates++;
            if (previous != null && next.teleport() != previous.teleport()) {
                initial.clear();
                extra.clear();
                walk.clear();
                if (strictPages != null) strictPages.restart();
            }
            discover = true;
        }
        trackMovement();
    }

    private void trackMovement() {
        int x = camera == null ? view.x() : (int) Math.floor(camera.x());
        int z = camera == null ? view.z() : (int) Math.floor(camera.z());
        requestIndex(false);
        if (strictPages != null) strictPages.move(x, z);
        if (!movedFromScan(view, x - scanX, z - scanZ)) return;
        scanX = x;
        scanZ = z;
        discover = true;
        if (strictPages != null) strictPages.restart();
        for (LongIterator it = sent.iterator(); it.hasNext();) {
            long key = it.nextLong();
            if (!keep(key)) removals.add(key);
        }
    }

    static boolean movedFromScan(View view, int dx, int dz) {
        if (view.voxyStrictDetail() < 0) {
            return Math.abs(dx) >= View.MOVE_BLOCKS || Math.abs(dz) >= View.MOVE_BLOCKS;
        }
        return (long) dx * dx + (long) dz * dz >= (long) View.MOVE_BLOCKS * View.MOVE_BLOCKS;
    }

    @Override
    public boolean prepare(ExternalLodEncoder encoder) throws Throwable {
        if (closed || stopped.getAsBoolean()) return false;
        if (indexFailure != null) throw indexFailure;
        acceptIndex();
        collectDirty();
        if (models != null) retryModelPages();
        int strictWork = strictPages == null ? 0 : strictPages.discover(index, sent, WALK_BUDGET * 3 / 4);
        discover(WALK_BUDGET - strictWork);
        if (!removals.isEmpty() && ++workSinceRemoval >= 8 && prepareRemoval(encoder)) {
            return true;
        }
        for (int tried = 0; !updates.isEmpty() && tried < 32; tried++) {
            if (consecutiveUpdates >= 4 && (!initial.isEmpty() || !extra.isEmpty()
                    || strictPages != null && !strictPages.pending.isEmpty())) break;
            long key = updates.removeFirstLong();
            removeRegular(key);
            if (strictPages != null) strictPages.pending.remove(key);
            if (modelWait != null) modelWait.remove(key);
            if (!eligible(key, true)) continue;
            consecutiveUpdates++;
            return read(encoder, key, ExternalLodEncoder.DIRTY);
        }
        consecutiveUpdates = 0;
        boolean strictFirst = strictPages != null && strictPages.prefersRequired(!sent.isEmpty());
        if (strictFirst && readRequired(encoder)) return true;
        if (readRegular(encoder)) {
            if (strictPages != null) strictPages.choseRegular();
            return true;
        }
        if (strictPages != null && !strictFirst && readRequired(encoder)) return true;
        return prepareRemoval(encoder);
    }

    private void removeRegular(long key) {
        initial.remove(key);
        extra.remove(key);
    }

    private boolean readRequired(ExternalLodEncoder encoder) throws Throwable {
        if (!readCandidate(encoder, strictPages.pending, true)) return false;
        strictPages.choseRequired();
        return true;
    }

    private boolean readRegular(ExternalLodEncoder encoder) throws Throwable {
        if (baseBeforeExtra >= 4 && readCandidate(encoder, extra, false)) {
            baseBeforeExtra = 0;
            return true;
        }
        if (readCandidate(encoder, initial, false)) {
            baseBeforeExtra++;
            return true;
        }
        if (readCandidate(encoder, extra, false)) {
            baseBeforeExtra = 0;
            return true;
        }
        return false;
    }

    private boolean readCandidate(ExternalLodEncoder encoder, LongLinkedOpenHashSet queue, boolean required) throws Throwable {
        for (int tried = 0; !queue.isEmpty() && tried < 32; tried++) {
            long key = queue.removeFirstLong();
            if (sent.contains(key) || !eligible(key, false) || modelWait != null && modelWait.containsKey(key)) continue;
            int presence = index.presence(key);
            if (presence == 0) continue;
            if (strictPages != null && strictPages.requires(index, key) != required) {
                if (required) discover = true;
                else strictPages.offer(key);
                continue;
            }
            return read(encoder, key, presence == ExternalLodEncoder.DB ? ExternalLodEncoder.DB : 0);
        }
        return false;
    }

    private boolean prepareRemoval(ExternalLodEncoder encoder) {
        workSinceRemoval = 0;
        while (!removals.isEmpty()) {
            long key = removals.removeFirstLong();
            if (!keep(key) && sent.contains(key)) {
                return remove(encoder, key, true);
            }
        }
        return false;
    }

    private void collectDirty() {
        transferred = dirty.drain(transferred);
        var scope = requestedIndex;
        while (!transferred.isEmpty()) {
            long key = transferred.removeFirstLong();
            if (scope.accepts(key) && index.add(key, false)) {
                discover = true;
                if (strictPages != null && detail(key) <= view.voxyStrictDetail()) strictPages.requestDiscovery();
            }
            if (eligible(key, true)) updates.add(key);
        }
        if (dirty.takeOverflow()) {
            requestIndex(true);
            for (LongIterator it = sent.iterator(); it.hasNext();) {
                long key = it.nextLong();
                if (keep(key)) updates.add(key);
            }
        }
    }

    private void requestIndex(boolean refresh) {
        int x = camera == null ? view.x() : (int) Math.floor(camera.x());
        int z = camera == null ? view.z() : (int) Math.floor(camera.z());
        var previous = requestedIndex;
        if (!refresh && previous != null && Math.abs(previous.x() - x) < INDEX_MARGIN
                && Math.abs(previous.z() - z) < INDEX_MARGIN) return;
        var scope = new VoxyLodIndex.Scope(x, z, view.radius() * 16 + 2 * INDEX_MARGIN, view.minY(), view.minY() + view.height());
        requestedIndex = scope;
        index.trim(scope);
        discover = true;
        LockSupport.unpark(indexWorker);
    }

    private void acceptIndex() {
        IndexBatch batch = readyIndex;
        if (batch == null) return;
        readyIndex = null;
        LockSupport.unpark(indexWorker);
        if (batch.scope != requestedIndex) return;
        index.merge(batch.keys);
        if (batch.level >= 0) indexScans++;
        if (strictPages != null) strictPages.indexMerged(batch.level);
        discover = true;
    }

    private boolean scanStopped(VoxyLodIndex.Scope scope) {
        return stopIndex || requestedIndex != scope || stopped.getAsBoolean();
    }

    private void indexLoop() {
        VoxyLodIndex.Scope seen = null;
        try {
            while (!stopIndex && !stopped.getAsBoolean()) {
                var scope = requestedIndex;
                if (scope == seen) {
                    LockSupport.park();
                    continue;
                }
                seen = scope;
                try {
                    offerIndex(scope, scanIndex(scope, -1), -1);
                    for (int level = MAX_DETAIL; level >= 0; level--) {
                        if (scanStopped(scope)) break;
                        offerIndex(scope, scanIndex(scope, level), level);
                    }
                } catch (ScanCancelled cancelled) {
                    // A newer spatial scope took precedence; a camera turn never cancels a scan.
                }
            }
        } catch (Throwable failure) {
            if (!stopIndex && !stopped.getAsBoolean()) indexFailure = failure;
        }
    }

    private VoxyLodIndex scanIndex(VoxyLodIndex.Scope scope, int level) throws Throwable {
        Object world = retainWorld();
        if (world == null) throw SCAN_CANCELLED;
        try {
            if (level < 0) return scanActive(scope);
            var stored = new VoxyLodIndex();
            api.iterate.invokeExact(storage, level, (LongConsumer) key -> {
                if (scanStopped(scope)) throw SCAN_CANCELLED;
                if (scope.accepts(key)) stored.add(key, true);
            });
            return stored;
        } finally {
            api.releaseWorld.invokeExact(world);
        }
    }

    private void offerIndex(VoxyLodIndex.Scope scope, VoxyLodIndex keys, int level) {
        while (!scanStopped(scope) && readyIndex != null) LockSupport.parkNanos(4_000_000L);
        if (!scanStopped(scope)) readyIndex = new IndexBatch(scope, keys, level);
    }

    private VoxyLodIndex scanActive(VoxyLodIndex.Scope scope) throws Throwable {
        var result = new VoxyLodIndex();
        var keys = new LongArrayList();
        var buckets = (Long2ObjectOpenHashMap<?>[]) api.buckets.invokeExact(tracker);
        StampedLock[] locks = (StampedLock[]) api.trackerLocks.invokeExact(tracker);
        for (int i = 0; i < buckets.length && !scanStopped(scope); i++) {
            long lock = locks[i].tryReadLock();
            if (lock == 0) continue;
            try {
                var entries = buckets[i].long2ObjectEntrySet().fastIterator();
                while (entries.hasNext()) {
                    var entry = entries.next();
                    long key = entry.getLongKey();
                    if (!scope.accepts(key)) continue;
                    Object section = (Object) api.activeSection.invokeExact((Object) entry.getValue());
                    if (section instanceof ExternalLodHooks.VoxySection tracked && tracked.voxGlint$present()) keys.add(key);
                }
            } finally {
                locks[i].unlockRead(lock);
            }
            for (int j = 0; j < keys.size(); j++) result.add(keys.getLong(j), false);
            keys.clear();
        }
        return result;
    }

    private void discover(int budget) {
        if (!extraRoom() && !extra.isEmpty()) {
            extraDeferred += extra.size();
            extra.clear();
        }
        if (walk.isEmpty() && discover) {
            discover = false;
            walkProjection = projection;
            index.roots(walk);
            walk.unstableSort((a, b) -> Integer.compare(legacyDistance(b), legacyDistance(a)));
            if (walkProjection != null) {
                for (int i = 0; i < walk.size(); i++) walk.set(i, walk.getLong(i) | REFINING);
            }
        }
        boolean strict = strictPages != null;
        for (int tested = 0; tested < budget && !walk.isEmpty(); tested++) {
            if (initial.size() >= regularLimit() || !strict && extra.size() >= QUEUE_LIMIT) break;
            long entry = walk.removeLong(walk.size() - 1);
            long key = entry & ~REFINING;
            int detail = detail(key);
            int distance = legacyDistance(key);
            boolean base = baseRange(key, View.MOVE_BLOCKS);
            boolean published = sent.contains(key);
            boolean present = published || index.presence(key) != 0;
            double area = (entry & REFINING) != 0 && projectedRange(key, walkProjection, 0) ? walkProjection.area(key) : -1;
            if (!published && present && (!strict || !strictPages.requires(index, key))) {
                if (base) initial.add(key);
                else if (area >= 0) {
                    if (extraRoom() && extra.size() < QUEUE_LIMIT) extra.add(key);
                    else extraDeferred++;
                }
            }
            boolean split = area >= 0 && walkProjection.splits(area);
            if (detail == 0 || !split && distance > view.reach(detail - 1, MAX_DETAIL) + View.MOVE_BLOCKS
                    && !strictDescend(view, projection, index, key, present)) continue;
            int children = index.children(key);
            for (int i = 7; i >= 0; i--) {
                if ((children & (1 << i)) != 0) walk.add(VoxyLodIndex.child(key, i) | (split ? REFINING : 0));
            }
        }
    }

    private Object retainWorld() throws Throwable {
        // Voxy's shutdown checks references and frees engines under its world write lock.
        // Acquire the reference under the matching read lock, then release it before any I/O.
        long stamp = worldLock.readLock();
        try {
            if (stopped.getAsBoolean() || !(boolean) api.running.invokeExact(nativeWorld.instance)
                    || activeWorlds.get(nativeWorld.id) != nativeWorld.engine) return null;
            api.retainWorld.invokeExact(nativeWorld.engine);
            return nativeWorld.engine;
        } finally {
            worldLock.unlockRead(stamp);
        }
    }

    private boolean read(ExternalLodEncoder encoder, long key, int flags) throws Throwable {
        if (!eligible(key, flags == ExternalLodEncoder.DIRTY)) return false;
        boolean admission = !sent.contains(key) && !baseRange(key, View.MOVE_BLOCKS);
        Object world = retainWorld();
        if (world == null) return false;
        int children;
        try {
            Object section = (Object) api.acquire.invokeExact(world, key);
            if (section == null) {
                missing++;
                index.forget(key);
                if (strictPages != null) {
                    discover = true;
                    strictPages.requestDiscovery();
                }
                return sent.contains(key) && remove(encoder, key, false);
            }
            try {
                var tracked = (ExternalLodHooks.VoxySection) section;
                long before = tracked.voxGlint$stamp();
                if ((int) before == 0) {
                    api.copy.invokeExact(section, snapshot);
                    children = Byte.toUnsignedInt((byte) api.children.invokeExact(section));
                    VarHandle.loadLoadFence();
                    if (ExternalLodHooks.stable(before, tracked.voxGlint$stamp())) {
                        if (flags == ExternalLodEncoder.DIRTY) dirtyReads++;
                        else if (flags == ExternalLodEncoder.DB) dbReads++;
                        else activeReads++;
                    } else {
                        retry(key, flags);
                        return false;
                    }
                } else {
                    retry(key, flags);
                    return false;
                }
            } finally {
                int ignored = (int) api.releaseSection.invokeExact(section);
            }
            int detail = detail(key);
            int widthBlocks = EDGE << detail;
            encoder.startPage(ExternalLodEncoder.UPSERT, detail, flags, x(key) * widthBlocks, y(key) * widthBlocks,
                    z(key) * widthBlocks, EDGE, EDGE, widthBlocks, children);
            try {
                if (models != null) models.beginPage();
                encodeColumns(encoder, snapshot, detail, statePalette, biomePalette, models);
                encoder.finishPage();
                if (models != null) {
                    int missingModel = models.requestMissing();
                    if (missingModel >= 0) {
                        if (modelWait.size() < MODEL_WAIT_LIMIT) {
                            modelWait.put(key, (long) flags << 32 | Integer.toUnsignedLong(missingModel));
                        } else {
                            retry(key, flags);
                        }
                        encoder.discardPage();
                        return false;
                    }
                }
                int bytes = encoder.pendingPageBytes();
                if (admission && extraWireBytes + bytes > EXTRA_WIRE_LIMIT) {
                    extraDeferred++;
                    encoder.discardPage();
                    return false;
                }
                pendingKey = key;
                pendingKind = ExternalLodEncoder.UPSERT;
                pendingFlags = flags;
                pendingBytes = bytes;
                pendingExtra = admission;
                pendingEviction = false;
                pending = true;
                return true;
            } catch (IllegalArgumentException | IndexOutOfBoundsException malformed) {
                encoder.discardPage();
                if (rejected++ == 0) LOGGER.warn("VoxGlint rejected Voxy data for section {}", key, malformed);
                return false;
            }
        } finally {
            api.releaseWorld.invokeExact(world);
        }
    }

    private void retry(long key, int flags) {
        retries++;
        if (flags == ExternalLodEncoder.DIRTY) {
            updates.add(key);
        } else if (strictPages != null && strictPages.requires(index, key)) {
            strictPages.offer(key);
        } else if (baseRange(key, View.MOVE_BLOCKS)) {
            if (strictPages == null || initial.size() < regularLimit()) initial.add(key);
            else discover = true;
        } else if (strictPages == null || extra.size() < QUEUE_LIMIT) {
            extra.add(key);
        } else discover = true;
    }

    private int regularLimit() { return strictPages == null ? QUEUE_LIMIT : QUEUE_LIMIT / 2; }

    private void retryModelPages() throws Throwable {
        for (int i = 0, n = Math.min(8, modelWait.size()); i < n; i++) {
            long key = modelWait.firstLongKey();
            long wait = modelWait.removeFirstLong();
            int flags = (int) (wait >>> 32);
            if (!eligible(key, flags == ExternalLodEncoder.DIRTY)) continue;
            int state = (int) wait;
            if (models.catalog.find(state) != null) {
                retry(key, flags);
            } else {
                models.catalog.request(state);
                modelWait.put(key, wait);
            }
        }
    }

    private boolean remove(ExternalLodEncoder encoder, long key, boolean eviction) {
        int detail = detail(key);
        int widthBlocks = EDGE << detail;
        encoder.startPage(ExternalLodEncoder.REMOVE, detail, 0, x(key) * widthBlocks, y(key) * widthBlocks,
                z(key) * widthBlocks, EDGE, EDGE, widthBlocks, 0);
        encoder.finishPage();
        pendingKey = key;
        pendingKind = ExternalLodEncoder.REMOVE;
        pendingFlags = 0;
        pendingBytes = 0;
        pendingExtra = false;
        pendingEviction = eviction;
        pending = true;
        return true;
    }

    @Override
    public boolean obsolete() {
        if (!pending) return false;
        if (pendingEviction) return keep(pendingKey);
        return dirty.pending(pendingKey)
                || (pendingKind == ExternalLodEncoder.UPSERT && (!eligible(pendingKey, pendingFlags == ExternalLodEncoder.DIRTY)
                || (!pendingExtra && !sent.contains(pendingKey) && !baseRange(pendingKey, View.MOVE_BLOCKS))));
    }

    @Override
    public void finish(boolean published) {
        if (!pending) return;
        if (published) {
            if (pendingKind == ExternalLodEncoder.UPSERT) {
                sent.add(pendingKey);
                if (strictFallbackSent != null && detail(pendingKey) < view.voxyStrictDetail()
                        && requiredNativeDetail(index, view.voxyStrictDetail(), pendingKey)) {
                    strictFallbackSent.add(pendingKey);
                }
                if (pendingExtra || extraSent.containsKey(pendingKey)) {
                    extraWireBytes += pendingBytes - extraSent.put(pendingKey, pendingBytes);
                    if (pendingExtra) {
                        extraPublished++;
                        int detail = detail(pendingKey);
                        if ((projectedDetails & (1 << detail)) == 0) {
                            projectedDetails |= 1 << detail;
                            int edge = EDGE << detail;
                            LOGGER.info("VoxGlint Voxy first projected detail {} at ({},{},{}) in scene {}",
                                    detail, x(pendingKey) * edge, y(pendingKey) * edge, z(pendingKey) * edge, view.scene());
                        }
                    }
                }
            } else {
                sent.remove(pendingKey);
                if (strictFallbackSent != null) strictFallbackSent.remove(pendingKey);
                if (extraSent.containsKey(pendingKey)) {
                    extraWireBytes -= extraSent.remove(pendingKey);
                    discover = true;
                }
            }
        } else if (pendingKind == ExternalLodEncoder.UPSERT && eligible(pendingKey, pendingFlags == ExternalLodEncoder.DIRTY)) {
            retry(pendingKey, pendingFlags);
        }
        pending = false;
    }

    VoxyModelSnapshots.Model nativeModel(int stateId) {
        return models == null ? VoxyModelSnapshots.find(mapper, stateId) : models.catalog.find(stateId);
    }

    private long state(ExternalLodEncoder encoder, int stateId) throws Throwable {
        long cached = stateIds.get(stateId);
        if (cached != -1) return cached;
        BlockState blockState = (BlockState) api.state.invokeExact(mapper, stateId);
        if (blockState == null) throw new IllegalArgumentException("Missing Voxy state " + stateId);
        long appearance = encoder.appearance(blockState);
        stateIds.put(stateId, appearance);
        return appearance;
    }

    private long biome(ExternalLodEncoder encoder, int biomeId) throws Throwable {
        int cached = biomeIds.get(biomeId);
        if (cached != -1) return cached;
        Object[] entries = (Object[]) api.biomes.invokeExact(mapper);
        if (biomeId >= entries.length || entries[biomeId] == null) {
            if (biomeId == 0) return 0;
            throw new IllegalArgumentException("Missing Voxy biome " + biomeId);
        }
        String key = (String) api.biomeKey.invokeExact((Object) entries[biomeId]);
        int id = encoder.biome(key);
        biomeIds.put(biomeId, id);
        return id;
    }

    private Biome modelBiome(int rawBiome) throws Throwable {
        var cached = modelBiomes.get(rawBiome);
        if (cached != null) return cached;
        Object[] entries = (Object[]) api.biomes.invokeExact(mapper);
        if (rawBiome >= entries.length || entries[rawBiome] == null) {
            throw new IllegalStateException("Missing Voxy model biome " + rawBiome);
        }
        String key = (String) api.biomeKey.invokeExact((Object) entries[rawBiome]);
        // Match the fallback used by Voxy in ModelFactory.processAllThings.
        Biome resolved = McWorld.biome(view.level(), McResources.parse(key));
        modelBiomes.put(rawBiome, resolved);
        return resolved;
    }

    private int legacyDistance(long key) {
        return legacyDistance(view, key);
    }

    private static int legacyDistance(View view, long key) {
        int detail = detail(key);
        int width = EDGE << detail;
        return view.distance(x(key) * width, z(key) * width, width);
    }

    private static boolean heightInWorld(View view, long key) {
        int detail = detail(key);
        if (detail > MAX_DETAIL) return false;
        int width = EDGE << detail;
        int baseY = y(key) * width;
        return baseY < view.minY() + view.height() && baseY + width > view.minY();
    }

    private boolean baseRange(long key, int margin) {
        return baseRange(view, projection, index, key, margin);
    }

    static boolean baseRange(View view, VoxyLodProjection projection, VoxyLodIndex index, long key, int margin) {
        return heightInWorld(view, key)
                && (legacyDistance(view, key) <= view.reach(detail(key), MAX_DETAIL) + margin
                    || requiredNativeDetail(index, view.voxyStrictDetail(), key))
                && projectedRange(view, key, projection, margin);
    }

    static boolean strictDescend(View view, VoxyLodProjection projection, VoxyLodIndex index, long key, boolean present) {
        int strictDetail = view.voxyStrictDetail();
        return strictDetail >= 0 && detail(key) > 0 && heightInWorld(view, key)
                && (detail(key) > strictDetail || (!present && requiredNativeDetail(index, strictDetail, key)))
                && projectedRange(view, key, projection, View.MOVE_BLOCKS);
    }

    static boolean requiredNativeDetail(VoxyLodIndex index, int strictDetail, long key) {
        if (strictDetail < 0 || detail(key) > strictDetail) return false;
        // A missing page can be covered by its closest available native descendants.
        while (detail(key) < strictDetail) {
            key = VoxyLodIndex.parent(key);
            if (index.presence(key) != 0) return false;
        }
        return true;
    }

    private boolean projectedRange(long key, VoxyLodProjection viewProjection, int margin) {
        return projectedRange(view, key, viewProjection, margin);
    }

    private static boolean projectedRange(View view, long key, VoxyLodProjection viewProjection, int margin) {
        var eye = viewProjection == null ? null : viewProjection.camera();
        return VoxyLodIndex.within(key, eye == null ? view.x() : eye.x(), eye == null ? view.z() : eye.z(), view.radius() * 16 + margin);
    }

    private boolean keep(long key) {
        // The receiver only acknowledges the epoch. Keep already published refinements in the
        // spatial window so a zoom or turn cannot evict a child before its parent reaches the GPU.
        if (extraSent.containsKey(key) || strictFallbackSent != null && strictFallbackSent.contains(key)) {
            return projectedRange(key, projection, View.KEEP_BLOCKS);
        }
        return baseRange(key, View.KEEP_BLOCKS);
    }

    private boolean eligible(long key, boolean dirtyPage) {
        return (dirtyPage && sent.contains(key) && keep(key)) || baseRange(key, View.MOVE_BLOCKS)
                || (heightInWorld(view, key) && projection != null && extraRoom() && projection.wants(key, view.radius() * 16));
    }

    private boolean extraRoom() { return extraSent.size() < EXTRA_PAGE_LIMIT && extraWireBytes < EXTRA_WIRE_LIMIT; }

    SelectionStats selectionStats() {
        return new SelectionStats(cameraUpdates, indexScans, index.size(), extra.size(), extraPublished,
                extraSent.size(), extraWireBytes, extraDeferred, projectedDetails, modelWait == null ? 0 : modelWait.size());
    }

    @Override
    public void close() {
        VoxyModelSnapshots.releaseUploads(this);
        closed = true;
        stopIndex = true;
        LockSupport.unpark(indexWorker);
        ExternalLodHooks.unsubscribeVoxy(this);
    }

    static int detail(long key) { return (int) (key >>> 60); }
    static int x(long key) { return (int) ((key << 36) >> 40); }
    static int y(long key) { return (int) ((key << 4) >> 56); }
    static int z(long key) { return (int) ((key << 12) >> 40); }
    static long position(int detail, int x, int y, int z) {
        return ((long) detail << 60) | ((long) (y & 255) << 52) | ((long) (z & 0xffffff) << 28) | ((long) (x & 0xffffff) << 4);
    }

    record SelectionStats(long cameraUpdates, long indexScans, int indexedRoots, int queued, long published,
                          int retained, long retainedWireBytes, long deferred, int publishedDetailMask, int waitingModels) {
        static final SelectionStats EMPTY = new SelectionStats(0, 0, 0, 0, 0, 0, 0, 0, 0, 0);

        Map<String, Object> asMap() {
            return JsonWriter.object("cameraUpdates", cameraUpdates, "indexScans", indexScans,
                    "indexedRoots", indexedRoots, "queued", queued, "published", published, "retained", retained,
                    "retainedWireBytes", retainedWireBytes, "deferred", deferred,
                    "publishedDetailMask", publishedDetailMask, "waitingModels", waitingModels);
        }
    }

    private record IndexBatch(VoxyLodIndex.Scope scope, VoxyLodIndex keys, int level) {}

    @FunctionalInterface
    interface PaletteLookup {
        long get(ExternalLodEncoder encoder, int id) throws Throwable;
    }

    static void encodeColumns(ExternalLodEncoder encoder, long[] voxels, int detail,
                              PaletteLookup state, PaletteLookup biome) throws Throwable {
        encodeColumns(encoder, voxels, detail, state, biome, null);
    }

    private static void encodeColumns(ExternalLodEncoder encoder, long[] voxels, int detail,
                                      PaletteLookup state, PaletteLookup biome, VoxyLodModels models) throws Throwable {
        for (int column = 0; column < EDGE * EDGE; column++) {
            encoder.startColumn();
            long packed = voxels[column] >>> 27;
            int lo = 0;
            for (int y = 1; y <= EDGE; y++) {
                long next = y == EDGE ? -1 : voxels[(y << 10) | column] >>> 27;
                if (next == packed) continue;
                int rawState = (int) packed & 0xfffff;
                int rawBiome = (int) (packed >>> 20) & 511;
                long appearance = state.get(encoder, rawState);
                int biomeKey = (int) biome.get(encoder, rawBiome);
                encoder.span(lo << detail, y << detail, appearance, biomeKey, (int) (packed >>> 29));
                if (models != null) models.require(rawState, rawBiome, appearance, biomeKey);
                packed = next;
                lo = y;
            }
            encoder.endColumn(true);
        }
    }

    static void drainUploads() {
        if (Upload.FAILED) return;
        try {
            Upload.TICK.invokeExact();
        } catch (Throwable failure) {
            Upload.FAILED = true;
            LOGGER.warn("VoxGlint could not run Voxy's deferred upload maintenance", failure);
        }
    }

    private static final class Upload {
        private static final MethodHandle TICK = bind();
        private static boolean FAILED = TICK == null;

        private static MethodHandle bind() {
            try {
                Class<?> type = ExternalLodProvider.Access.type("me.cortex.voxy.client.core.rendering.util.UploadStream");
                return ExternalLodProvider.Access.virtual(type, "tick", void.class).bindTo(type.getField("INSTANCE").get(null));
            } catch (ReflectiveOperationException failure) {
                LOGGER.warn("VoxGlint could not bind Voxy's deferred upload maintenance", failure);
                return null;
            }
        }
    }

    private static final class ScanCancelled extends RuntimeException {
        ScanCancelled() { super(null, null, false, false); }
    }

    record NativeWorld(Object instance, Object id, Object engine) {}

    static final class Api {
        private static final String PREFIX = "me.cortex.voxy.";
        final MethodHandle instance;
        final MethodHandle worldId;
        final MethodHandle findWorld;
        final MethodHandle running;
        final MethodHandle worldLock;
        final MethodHandle worlds;
        final MethodHandle retainWorld;
        final MethodHandle releaseWorld;
        final MethodHandle mapper;
        final MethodHandle storage;
        final MethodHandle tracker;
        final MethodHandle buckets;
        final MethodHandle trackerLocks;
        final MethodHandle activeSection;
        final MethodHandle acquire;
        final MethodHandle releaseSection;
        final MethodHandle copy;
        final MethodHandle children;
        final MethodHandle iterate;
        final MethodHandle state;
        final MethodHandle biomes;
        final MethodHandle biomeKey;
        final MethodHandle configuration;
        final MethodHandle subdivisionSize;

        Api() throws ReflectiveOperationException {
            var common = Access.type(PREFIX + "commonImpl.VoxyCommon");
            var instances = Access.type(PREFIX + "commonImpl.VoxyInstance");
            var ids = Access.type(PREFIX + "commonImpl.WorldIdentifier");
            var worlds = Access.type(PREFIX + "common.world.WorldEngine");
            var sections = Access.type(PREFIX + "common.world.WorldSection");
            var trackers = Access.type(PREFIX + "common.world.ActiveSectionTracker");
            var holder = Access.type(PREFIX + "common.world.ActiveSectionTracker\u0024VolatileHolder");
            var stores = Access.type(PREFIX + "common.config.section.SectionStorage");
            var mappers = Access.type(PREFIX + "common.world.other.Mapper");
            var biomeEntry = Access.type(PREFIX + "common.world.other.Mapper\u0024BiomeEntry");
            var config = Access.type(PREFIX + "client.config.VoxyConfig");
            Access.type(PREFIX + "common.world.WorldUpdater");
            Access.type(PREFIX + "client.core.VoxyRenderSystem");
            instance = Access.method(common, "getInstance", Object.class, new Class<?>[0]);
            worldId = Access.method(ids, "of", Object.class, new Class<?>[]{Level.class}, Level.class);
            findWorld = Access.method(instances, "getNullable", Object.class, new Class<?>[]{ids}, Object.class, Object.class);
            running = Access.virtual(instances, "isRunning", boolean.class);
            worldLock = Access.field(instances, "activeWorldLock", StampedLock.class, Object.class);
            this.worlds = Access.field(instances, "activeWorlds", HashMap.class, Object.class);
            retainWorld = Access.virtual(worlds, "acquireRef", void.class);
            releaseWorld = Access.virtual(worlds, "releaseRef", void.class);
            mapper = Access.virtual(worlds, "getMapper", Object.class);
            storage = Access.field(worlds, "storage", Object.class, Object.class);
            tracker = Access.field(worlds, "sectionTracker", Object.class, Object.class);
            buckets = Access.field(trackers, "loadedSectionCache", Long2ObjectOpenHashMap[].class, Object.class);
            trackerLocks = Access.field(trackers, "locks", StampedLock[].class, Object.class);
            activeSection = Access.field(holder, "obj", Object.class, Object.class);
            acquire = Access.method(worlds, "acquireIfExists", Object.class, new Class<?>[]{long.class}, Object.class, long.class);
            releaseSection = Access.virtual(sections, "release", int.class);
            copy = Access.method(sections, "copyDataTo", void.class, new Class<?>[]{long[].class}, Object.class, long[].class);
            children = Access.virtual(sections, "getNonEmptyChildren", byte.class);
            iterate = Access.method(stores, "iteratePositions", void.class, new Class<?>[]{int.class, LongConsumer.class},
                    Object.class, int.class, LongConsumer.class);
            state = Access.method(mappers, "getBlockStateFromBlockId", BlockState.class, new Class<?>[]{int.class},
                    Object.class, int.class);
            biomes = Access.virtual(mappers, "getBiomeEntries", Object[].class);
            biomeKey = Access.field(biomeEntry, "biome", String.class, Object.class);
            configuration = MethodHandles.publicLookup().unreflectGetter(config.getField("CONFIG"))
                    .asType(MethodType.methodType(Object.class));
            subdivisionSize = Access.field(config, "subDivisionSize", float.class, Object.class);
        }
    }
}
