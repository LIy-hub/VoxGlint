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
    private final VoxyBasePages basePages;
    private final DirtyPages updates = new DirtyPages();
    private final VoxyResidency residency = new VoxyResidency(this::keep);
    private final LongLinkedOpenHashSet removals = residency.removals;
    private final LongLinkedOpenHashSet sent = residency.sent;
    private final VoxyVisiblePages visiblePages;
    private final VoxyVisiblePages midPages;
    private final VoxyCoveragePages coveragePages = new VoxyCoveragePages(QUEUE_LIMIT / 4);
    private ExternalLodRing.VoxyFlow flow = ExternalLodRing.VoxyFlow.CONFIGURING;
    private final VoxyStrictPages strictPages;
    private final LongOpenHashSet strictFallbackSent;
    private final Long2IntOpenHashMap extraSent = new Long2IntOpenHashMap();
    private final VoxyLodIndex index = new VoxyLodIndex();
    private final Thread indexWorker;
    private volatile VoxyLodIndex.Scope requestedIndex;
    private volatile IndexBatch readyIndex;
    private volatile Throwable indexFailure;
    private volatile boolean stopIndex;
    private VoxyLodProjection.Camera camera;
    private VoxyLodProjection projection;
    private long indexScans;
    private long cameraUpdates;
    private long extraPublished;
    private long extraWireBytes;
    private long visiblePublished;
    private long midPublished, midReads, midWalk;
    private int leavesBeforeMid;
    private long visibleWalk, coverageWalk, strictWalk;
    private long visibleReads, coverageReads, strictReads, baseReads, extraReads, prefetchReads;
    private int projectedDetails;
    private LongLinkedOpenHashSet transferred = new LongLinkedOpenHashSet();
    private int scanX;
    private int scanZ;
    private int consecutiveUpdates;
    private long prepareAt, missingAtStart;
    private boolean allowMissBurst;
    private int workSinceRemoval;
    private boolean deferredReindex;
    // Two hints, not queue ownership. Deferred bits survive replacement or a camera change.
    private long deferredLeaf = Long.MIN_VALUE, deferredMid = Long.MIN_VALUE;
    private int crowdedTiers;
    private boolean prioritizeMidSpill;
    private int baseBeforeExtra;
    private long activeReads;
    private long pendingKey;
    private int pendingKind;
    private int pendingFlags;
    private int pendingBytes;
    private boolean pendingExtra;
    private boolean pendingVisible;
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
        visiblePages = new VoxyVisiblePages(view, QUEUE_LIMIT * 3 / 16);
        midPages = new VoxyVisiblePages(view, QUEUE_LIMIT / 16, 1);
        strictPages = view.voxyStrictDetail() < 0 ? null : new VoxyStrictPages(view, QUEUE_LIMIT / 2, this::removeRegular);
        basePages = new VoxyBasePages(strictPages == null ? QUEUE_LIMIT : QUEUE_LIMIT / 2, QUEUE_LIMIT);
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
        if (next.x() != view.x() || next.z() != view.z()) {
            // The block-space origin can cross a chunk boundary before
            // either the projection or the retention scan needs to move.
            basePages.viewChanged();
            visiblePages.requestDiscovery();
            midPages.requestDiscovery();
            coveragePages.requestDiscovery();
            residency.viewChanged();
        }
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
            if (visiblePages.move(updated)) {
                basePages.changedFront();
                residency.requestScan();
            } else residency.viewChanged();
            midPages.move(updated);
            cameraUpdates++;
            if (previous != null && next.teleport() != previous.teleport()) {
                basePages.restart();
                coveragePages.restart();
                residency.requestScan();
                if (strictPages != null) strictPages.restart();
            }
            basePages.viewChanged();
        }
        trackMovement();
    }

    private void trackMovement() {
        int x = camera == null ? view.x() : (int) Math.floor(camera.x());
        int z = camera == null ? view.z() : (int) Math.floor(camera.z());
        requestIndex(false);
        residency.move(x, z);
        coveragePages.move(x, z);
        if (strictPages != null) strictPages.move(x, z);
        if (!movedFromScan(view, x - scanX, z - scanZ)) return;
        scanX = x;
        scanZ = z;
        basePages.requestDiscovery();
        coveragePages.requestDiscovery();
        if (strictPages != null) strictPages.restart();
        residency.requestScan();
    }

    static boolean movedFromScan(View view, int dx, int dz) {
        if (view.voxyStrictDetail() < 0) {
            return Math.abs(dx) >= View.MOVE_BLOCKS || Math.abs(dz) >= View.MOVE_BLOCKS;
        }
        return (long) dx * dx + (long) dz * dz >= (long) View.MOVE_BLOCKS * View.MOVE_BLOCKS;
    }

    void admission(ExternalLodRing ring, int epoch) {
        flow = ring.voxyFlow(epoch);
        residency.admission(flow, ring.rawFree(), ring.rawAvailable());
    }

    @Override
    public boolean prepare(ExternalLodEncoder encoder) throws Throwable {
        if (closed || stopped.getAsBoolean()) return false;
        if (indexFailure != null) throw indexFailure;
        if (flow == ExternalLodRing.VoxyFlow.CONFIGURING) return false;
        prepareAt = System.nanoTime();
        missingAtStart = missing;
        allowMissBurst = true;
        residency.scan(128, prepareAt);
        // Do not acquire or encode an upsert while no raw credit is available.
        // The normal removal path still runs, including its obsolescence check.
        if (flow == ExternalLodRing.VoxyFlow.RAW_LIMIT || flow == ExternalLodRing.VoxyFlow.DRAINING)
            return prepareRemoval(encoder);
        acceptIndex();
        collectDirty();
        if (models != null) retryModelPages();
        boolean dirtyOnly = flow == ExternalLodRing.VoxyFlow.DIRTY_ONLY;
        if (!dirtyOnly && (deferredLeaf != Long.MIN_VALUE || deferredMid != Long.MIN_VALUE)) {
            // A full old heap cannot discover the newest spill until its walk finishes.
            // Give both tiers a single ordinary opportunity when raw credit returns.
            // When several keys spilled, rebuild the affected priority order
            // once, using this prepare's normal walk allowance and live eye.
            if ((crowdedTiers & 1) != 0) visiblePages.restart(projection);
            if ((crowdedTiers & 2) != 0) midPages.restart(projection);
            crowdedTiers = 0;
            // One lease can be the entire READY window. Alternate the head
            // when both tiers spill instead of always overtaking d1 with d0.
            promoteDeferred(prioritizeMidSpill ? deferredLeaf : deferredMid);
            promoteDeferred(prioritizeMidSpill ? deferredMid : deferredLeaf);
            deferredMid = deferredLeaf = Long.MIN_VALUE;
        }
        int required = strictPages == null ? 0 : strictPages.discover(index, sent, WALK_BUDGET * 3 / 4);
        int remaining = WALK_BUDGET - required;
        int coarse = coveragePages.discover(view, projection, index, sent, remaining / 4);
        remaining -= coarse;
        int mid = midPages.discover(index, sent, remaining / 6);
        int visible = visiblePages.discover(index, sent, remaining / 2 - mid, basePages);
        mid += midPages.discover(index, sent, remaining / 2 - mid - visible);
        strictWalk += required;
        coverageWalk += coarse;
        midWalk += mid;
        visibleWalk += visible;
        basePages.discover(view, projection, index, sent, strictPages, remaining - visible - mid, extraRoom());
        if (!removals.isEmpty() && ++workSinceRemoval >= 8 && prepareRemoval(encoder)) {
            return true;
        }
        var admitted = updates.admitted(dirtyOnly, prefetchReady());
        for (int tried = 0; !admitted.isEmpty() && tried < 32; tried++) {
            // Imports issue dirty notifications for entire regions. Interleave
            // those reads with the near cut instead of draining them first.
            if (!dirtyOnly && consecutiveUpdates >= 1 && (!visiblePages.pending.isEmpty()
                    || !midPages.pending.isEmpty() || !coveragePages.pending.isEmpty())) break;
            if (!dirtyOnly && consecutiveUpdates >= 4 && (!basePages.initial.isEmpty() || !basePages.extra.isEmpty()
                    || !basePages.prefetch.isEmpty() && prefetchReady()
                    || strictPages != null && !strictPages.pending.isEmpty())) break;
            long key = admitted.firstLong();
            // A turn can cancel an eviction until it is actually published.
            // Leave the dirty key queued until then, without polling it.
            if (!updates.beginRead(key, sent.contains(key) && !keep(key))) {
                removals.remove(key);
                return remove(encoder, key, true);
            }
            if (!sent.contains(key) && !prefetchReady() && marginOnly(key)) {
                updates.offer(key, false, true);
                continue;
            }
            index.takeDirty(key);
            removeRegular(key);
            if (strictPages != null) strictPages.pending.remove(key);
            if (modelWait != null) modelWait.remove(key);
            if (!eligible(key, true)) continue;
            consecutiveUpdates = Math.min(4, consecutiveUpdates + 1);
            long before = missing;
            if (read(encoder, key, ExternalLodEncoder.DIRTY)) return true;
            if (missing == before || !mayReadAfterMiss()) return false;
        }
        if (dirtyOnly) return prepareRemoval(encoder);
        consecutiveUpdates = 0;
        boolean strictFirst = strictPages != null && strictPages.prefersRequired(!sent.isEmpty());
        if (strictFirst && readRequired(encoder)) return true;
        if (readRegular(encoder)) {
            if (strictPages != null) strictPages.choseRegular();
            return true;
        }
        if (strictPages != null && !strictFirst && readRequired(encoder)) return true;
        if (prefetchReady() && readCandidate(encoder, basePages.prefetch, false)) return true;
        return prepareRemoval(encoder);
    }

    private void promoteDeferred(long key) {
        if (key != Long.MIN_VALUE && !sent.contains(key) && index.presence(key) != 0
                && baseRange(key, 0) && (strictPages == null || !strictPages.requires(index, key)))
            basePages.promoteDeferred(key);
    }

    private boolean prefetchReady() {
        return residency.prefetch && basePages.prefetchReady() && visiblePages.pending.isEmpty()
                && midPages.pending.isEmpty() && coveragePages.pending.isEmpty()
                && (strictPages == null || strictPages.pending.isEmpty());
    }

    private void removeRegular(long key) {
        basePages.remove(key);
        visiblePages.pending.remove(key);
        midPages.pending.remove(key);
        coveragePages.pending.remove(key);
    }

    private boolean readRequired(ExternalLodEncoder encoder) throws Throwable {
        if (!readCandidate(encoder, strictPages.pending, true)) return false;
        strictPages.choseRequired();
        return true;
    }

    private boolean readRegular(ExternalLodEncoder encoder) throws Throwable {
        boolean coverFirst = coveragePages.prefersCoverage();
        if (coverFirst && readCoverage(encoder)) return true;
        if (readRefinement(encoder)) {
            coveragePages.choseRefinement();
            return true;
        }
        return !coverFirst && readCoverage(encoder);
    }

    private boolean readCoverage(ExternalLodEncoder encoder) throws Throwable {
        if (!readCandidate(encoder, coveragePages.pending, false)) return false;
        coveragePages.choseCoverage();
        return true;
    }

    private boolean readRefinement(ExternalLodEncoder encoder) throws Throwable {
        boolean visibleFirst = visiblePages.prefersVisible(!sent.isEmpty(), !midPages.pending.isEmpty());
        if (visibleFirst && readVisible(encoder)) return true;
        if (readBackground(encoder)) {
            visiblePages.choseRegular();
            return true;
        }
        return !visibleFirst && readVisible(encoder);
    }

    private boolean readVisible(ExternalLodEncoder encoder) throws Throwable {
        boolean midFirst = leavesBeforeMid >= 3;
        if (midFirst && readCandidate(encoder, midPages.pending, false)) leavesBeforeMid = 0;
        else if (readCandidate(encoder, visiblePages.pending, false)) leavesBeforeMid = Math.min(3, leavesBeforeMid + 1);
        else if (!midFirst && readCandidate(encoder, midPages.pending, false)) leavesBeforeMid = 0;
        else return false;
        visiblePages.choseVisible();
        pendingVisible = true;
        return true;
    }

    private boolean readBackground(ExternalLodEncoder encoder) throws Throwable {
        if (baseBeforeExtra >= 4 && readCandidate(encoder, basePages.extra, false)) {
            baseBeforeExtra = 0;
            return true;
        }
        if (readCandidate(encoder, basePages.initial, false)) {
            baseBeforeExtra++;
            return true;
        }
        if (readCandidate(encoder, basePages.extra, false)) {
            baseBeforeExtra = 0;
            return true;
        }
        return false;
    }

    // Only acquireIfExists == null increments missing, after which a published
    // key returns a REMOVE. Never retry a conflict or wait for a model here.
    private boolean mayReadAfterMiss() {
        return missing == missingAtStart || allowMissBurst && missing - missingAtStart < 8 && !closed
                && !stopped.getAsBoolean() && System.nanoTime() - prepareAt < 250_000L;
    }

    private boolean readCandidate(ExternalLodEncoder encoder, LongLinkedOpenHashSet queue, boolean required) throws Throwable {
        if (!mayReadAfterMiss()) return false;
        long entered = missing;
        for (int tried = 0; !queue.isEmpty() && tried < 32; tried++) {
            long key = queue.removeFirstLong();
            if (sent.contains(key) || !eligible(key, false) || modelWait != null && modelWait.containsKey(key)) continue;
            if (queue == visiblePages.pending && !visiblePages.visible(key)) continue;
            if (queue == midPages.pending && !midPages.visible(key)) continue;
            int presence = index.presence(key);
            if (presence == 0) continue;
            if (strictPages != null && strictPages.requires(index, key) != required) {
                if (required) basePages.requestDiscovery();
                else strictPages.offer(key);
                continue;
            }
            if (!required && queue != basePages.prefetch && marginOnly(key)) {
                basePages.retry(key, false, true);
                continue;
            }
            // The visible walk and fallback walk share ownership of a key.
            // Only take it out of the other queues at the actual read, since
            // a view change can restart the visible walk at any time.
            removeRegular(key);
            boolean deferred = index.takeDirty(key);
            int flags = updates.remove(key) || deferred ? ExternalLodEncoder.DIRTY : presence == ExternalLodEncoder.DB ? ExternalLodEncoder.DB : 0;
            if (required) strictReads++;
            else if (queue == coveragePages.pending) coverageReads++;
            else if (queue == visiblePages.pending) visibleReads++;
            else if (queue == midPages.pending) midReads++;
            else if (queue == basePages.initial) baseReads++;
            else if (queue == basePages.extra) extraReads++;
            else prefetchReads++;
            long before = missing;
            if (read(encoder, key, flags)) {
                // A stale hint or an intervening priority queue cannot consume a turn.
                if (deferred && queue == basePages.initial && detail(key) <= 1)
                    prioritizeMidSpill = detail(key) == 0;
                return true;
            }
            // Leave room for a different tier instead of exhausting the shared
            // miss allowance in the first stale visible queue.
            if (missing == before) {
                allowMissBurst = false;
                return false;
            }
            if (missing - entered >= 2 || !mayReadAfterMiss()) return false;
        }
        return false;
    }

    private boolean prepareRemoval(ExternalLodEncoder encoder) {
        workSinceRemoval = 0;
        for (int i = 0; i < 32 && !removals.isEmpty(); i++) {
            long key = removals.removeFirstLong();
            if (residency.valid(key)) {
                return remove(encoder, key, true);
            }
        }
        return false;
    }

    // The published subset is indexed separately so a full import cannot
    // force polling or rotating thousands of new keys to find one refresh.
    static final class DirtyPages {
        private final LongLinkedOpenHashSet pending = new LongLinkedOpenHashSet();
        private final LongLinkedOpenHashSet published = new LongLinkedOpenHashSet();
        private final LongLinkedOpenHashSet margin = new LongLinkedOpenHashSet();

        void offer(long key, boolean sent, boolean prefetch) {
            if (sent) published.add(key);
            if (!sent && prefetch) {
                if (!pending.contains(key)) margin.add(key);
            } else {
                margin.remove(key);
                pending.add(key);
            }
        }

        LongLinkedOpenHashSet admitted(boolean dirtyOnly, boolean prefetchReady) {
            if (dirtyOnly) return published;
            return prefetchReady && pending.isEmpty() ? margin : pending;
        }

        boolean beginRead(long key, boolean evicting) {
            if (evicting && published.contains(key)) return false;
            remove(key);
            return true;
        }

        void trim(VoxyLodIndex.Scope scope) {
            for (var it = pending.iterator(); it.hasNext();) {
                long key = it.nextLong();
                if (!published.contains(key) && !scope.accepts(key)) it.remove();
            }
            for (var it = margin.iterator(); it.hasNext();) {
                if (!scope.accepts(it.nextLong())) it.remove();
            }
        }

        boolean remove(long key) {
            published.remove(key);
            return pending.remove(key) || margin.remove(key);
        }

        int size() { return pending.size() + margin.size(); }
        int sentCount() { return published.size(); }

        boolean deferNew(long key) {
            return size() - sentCount() >= DirtyKeys.MAX_KEYS && !pending.contains(key) && !margin.contains(key);
        }
    }

    private boolean marginOnly(long key) {
        return !baseRange(key, 0) && baseRange(key, View.MOVE_BLOCKS)
                && (strictPages == null || !strictPages.requires(index, key));
    }

    private void offerUpdate(long key) {
        boolean sentPage = sent.contains(key);
        // Apply the same cap to failed snapshots and model retries. Published
        // pages keep their separate priority and never compete for this space.
        if (!sentPage && updates.deferNew(key) && requestedIndex.accepts(key)) {
            index.add(key, false);
            index.deferDirty(key);
            if (flow == ExternalLodRing.VoxyFlow.DIRTY_ONLY) {
                if (detail(key) == 0 && deferredLeaf != Long.MIN_VALUE && deferredLeaf != key) crowdedTiers |= 1;
                if (detail(key) == 1 && deferredMid != Long.MIN_VALUE && deferredMid != key) crowdedTiers |= 2;
                if (detail(key) == 0) deferredLeaf = key;
                if (detail(key) == 1) deferredMid = key;
            }
            if (modelWait != null) modelWait.remove(key);
            requestDiscovery(key);
            return;
        }
        updates.offer(key, sentPage, !sentPage && marginOnly(key));
    }

    private void requestDiscovery(long key) {
        basePages.requestDiscovery();
        if (detail(key) == 0) visiblePages.requestDiscovery();
        if (detail(key) == 1) midPages.requestDiscovery();
        if (detail(key) >= VoxyCoveragePages.MIN_DETAIL) coveragePages.requestDiscovery();
        if (strictPages != null && detail(key) <= view.voxyStrictDetail()) strictPages.requestDiscovery();
    }

    private void collectDirty() {
        transferred = dirty.drain(transferred);
        var scope = requestedIndex;
        while (!transferred.isEmpty()) {
            long key = transferred.removeFirstLong();
            if (scope.accepts(key) && index.add(key, false)) requestDiscovery(key);
            if (sent.contains(key) || eligible(key, true)) offerUpdate(key);
        }
        if (dirty.takeOverflow()) {
            deferredReindex = true;
            for (LongIterator it = sent.iterator(); it.hasNext();) {
                long key = it.nextLong();
                updates.offer(key, true, false);
            }
        }
        if (deferredReindex && flow != ExternalLodRing.VoxyFlow.DIRTY_ONLY) {
            deferredReindex = false;
            requestIndex(true);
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
        updates.trim(scope);
        basePages.requestDiscovery();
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
        if (batch.level <= 0) visiblePages.restart(projection);
        if (batch.level < 0 || batch.level == 1) midPages.restart(projection);
        if (batch.level < 0 || batch.level >= VoxyCoveragePages.MIN_DETAIL) coveragePages.restart();
        if (strictPages != null) strictPages.indexMerged(batch.level);
        basePages.requestDiscovery();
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
                    basePages.requestDiscovery();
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
                    basePages.extraDeferred++;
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
        if (detail(key) == 0 && !sent.contains(key)) visiblePages.requestDiscovery();
        if (detail(key) == 1 && !sent.contains(key)) midPages.requestDiscovery();
        if (detail(key) >= VoxyCoveragePages.MIN_DETAIL && !sent.contains(key)) coveragePages.requestDiscovery();
        if (flags == ExternalLodEncoder.DIRTY) {
            offerUpdate(key);
        } else if (strictPages != null && strictPages.requires(index, key)) {
            strictPages.offer(key);
        } else {
            basePages.retry(key, baseRange(key, 0), baseRange(key, View.MOVE_BLOCKS));
        }
    }

    private void retryModelPages() throws Throwable {
        for (int i = 0, n = Math.min(8, modelWait.size()); i < n; i++) {
            long key = modelWait.firstLongKey();
            long wait = modelWait.removeFirstLong();
            int flags = (int) (wait >>> 32);
            if (!eligible(key, flags == ExternalLodEncoder.DIRTY)) {
                if (flags == ExternalLodEncoder.DIRTY && sent.contains(key)) offerUpdate(key);
                continue;
            }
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
                if (pendingVisible) {
                    if (detail(pendingKey) == 0) visiblePublished++;
                    else midPublished++;
                }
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
                removals.remove(pendingKey);
                if (pendingEviction) residency.evicted++;
                updates.remove(pendingKey);
                if (modelWait != null) modelWait.remove(pendingKey);
                if (strictFallbackSent != null) strictFallbackSent.remove(pendingKey);
                if (extraSent.containsKey(pendingKey)) {
                    extraWireBytes -= extraSent.remove(pendingKey);
                    basePages.requestDiscovery();
                }
            }
        } else if (pendingEviction) {
            residency.cancelled++;
        } else if (pendingKind == ExternalLodEncoder.UPSERT && (eligible(pendingKey, pendingFlags == ExternalLodEncoder.DIRTY)
                || pendingFlags == ExternalLodEncoder.DIRTY && sent.contains(pendingKey))) {
            retry(pendingKey, pendingFlags);
        }
        pending = false;
        pendingVisible = false;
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

    static int legacyDistance(View view, long key) {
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

    static boolean projectedRange(View view, long key, VoxyLodProjection viewProjection, int margin) {
        var eye = viewProjection == null ? null : viewProjection.camera();
        return VoxyLodIndex.within(key, eye == null ? view.x() : eye.x(), eye == null ? view.z() : eye.z(), view.radius() * 16 + margin);
    }

    private boolean keep(long key) {
        // The receiver only acknowledges the epoch. Keep already published refinements in the
        // spatial window so a zoom or turn cannot evict a child before its parent reaches the GPU.
        boolean projected = extraSent.containsKey(key) || strictFallbackSent != null && strictFallbackSent.contains(key);
        return retain(view, projection, index, key, projected, residency.keepMargin());
    }

    static boolean retain(View view, VoxyLodProjection projection, VoxyLodIndex index, long key, boolean projected, int margin) {
        if (projected) return projectedRange(view, key, projection, margin);
        if (baseRange(view, projection, index, key, margin)) return true;
        // No per-page parent acknowledgement. Keep in-frustum children over
        // the tier boundary, but do not drag the entire native tier through
        // the far circle behind a moving camera.
        return projection != null && projectedRange(view, key, projection, EDGE) && projection.area(key) >= 0;
    }

    private boolean eligible(long key, boolean dirtyPage) {
        return (dirtyPage && sent.contains(key) && keep(key)) || baseRange(key, View.MOVE_BLOCKS)
                || (heightInWorld(view, key) && projection != null && extraRoom() && projection.wants(key, view.radius() * 16));
    }

    private boolean extraRoom() {
        // Even all-air Voxy pages contain a lit span in every column.
        long smallest = ExternalLodEncoder.RECORD_BYTES + (long) EDGE * EDGE * (2 + 16);
        return extraSent.size() < EXTRA_PAGE_LIMIT && extraWireBytes <= EXTRA_WIRE_LIMIT - smallest;
    }

    SelectionStats selectionStats() {
        return new SelectionStats(cameraUpdates, indexScans, index.size(), basePages.extra.size(), extraPublished,
                extraSent.size(), extraWireBytes, basePages.extraDeferred, projectedDetails, modelWait == null ? 0 : modelWait.size(),
                basePages.initial.size(), visiblePages.pending.size(), visiblePublished, updates.size(),
                strictPages == null ? 0 : strictPages.pending.size(), removals.size(), basePages.remaining(), coveragePages.pending.size(),
                basePages.prefetch.size(), updates.sentCount(), flow,
                strictReads, coverageReads, visibleReads, baseReads, extraReads, prefetchReads,
                strictWalk, coverageWalk, visibleWalk, basePages.walked, basePages.marginWalked, visiblePages.rebases,
                residency.checked, residency.evicted, residency.cancelled, residency.keepMargin(), residency.free, residency.prefetch,
                midPages.pending.size(), midPublished, midReads, midWalk);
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
                          int retained, long retainedWireBytes, long deferred, int publishedDetailMask, int waitingModels,
                          int baseQueued, int visibleQueued, long visiblePublished, int updatesQueued,
                          int requiredQueued, int removalsQueued, int walkRemaining, int coverageQueued,
                          int prefetchQueued, int sentUpdatesQueued, ExternalLodRing.VoxyFlow flow,
                          long strictReads, long coverageReads, long visibleReads, long baseReads, long extraReads, long prefetchReads,
                          long strictWalk, long coverageWalk, long visibleWalk, long baseWalk, long marginWalk, long visibleRebases,
                          long retentionChecks, long evicted, long evictionCancelled, int keepMargin, long rawFree, boolean prefetchCredit,
                          int midQueued, long midPublished, long midReads, long midWalk) {
        static final SelectionStats EMPTY = new SelectionStats(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                0, 0, ExternalLodRing.VoxyFlow.CONFIGURING, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, false, 0, 0, 0, 0);

        Map<String, Object> asMap() {
            return JsonWriter.object("cameraUpdates", cameraUpdates, "indexScans", indexScans,
                    "indexedRoots", indexedRoots, "queued", queued, "published", published, "retained", retained,
                    "retainedWireBytes", retainedWireBytes, "deferred", deferred,
                    "publishedDetailMask", publishedDetailMask, "waitingModels", waitingModels,
                    "baseQueued", baseQueued, "visibleQueued", visibleQueued, "visiblePublished", visiblePublished,
                    "updatesQueued", updatesQueued, "requiredQueued", requiredQueued,
                    "removalsQueued", removalsQueued, "walkRemaining", walkRemaining,
                    "coverageQueued", coverageQueued, "prefetchQueued", prefetchQueued,
                    "sentUpdatesQueued", sentUpdatesQueued, "rawFlow", flow.name(),
                    "strictReads", strictReads, "coverageReads", coverageReads, "visibleReads", visibleReads,
                    "baseReads", baseReads, "extraReads", extraReads, "prefetchReads", prefetchReads,
                    "strictWalk", strictWalk, "coverageWalk", coverageWalk, "visibleWalk", visibleWalk,
                    "baseWalk", baseWalk, "marginWalk", marginWalk, "visibleRebases", visibleRebases,
                    "retentionChecks", retentionChecks, "evicted", evicted, "evictionCancelled", evictionCancelled,
                    "keepMargin", keepMargin, "rawFree", rawFree, "prefetchCredit", prefetchCredit,
                    "midQueued", midQueued, "midPublished", midPublished, "midReads", midReads, "midWalk", midWalk);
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
