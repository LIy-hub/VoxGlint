package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import it.unimi.dsi.fastutil.bytes.ByteArrayList;
import it.unimi.dsi.fastutil.ints.IntArrays;
import it.unimi.dsi.fastutil.longs.Long2ByteOpenHashMap;
import it.unimi.dsi.fastutil.longs.Long2LongOpenHashMap;
import it.unimi.dsi.fastutil.longs.LongArrayList;
import it.unimi.dsi.fastutil.longs.LongIterator;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongList;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import org.slf4j.Logger;

import java.lang.reflect.Proxy;
import java.util.Arrays;
import java.util.Map;
import java.util.concurrent.CancellationException;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.function.BooleanSupplier;
import java.util.function.IntUnaryOperator;
import java.util.function.LongPredicate;

/** Reads the full columns before DH's render simplification. */
final class DhLodProvider extends ExternalLodProvider.Adapter {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int NATIVE_MIN = 6;
    private static final int MAX_DETAIL = 8;
    private static final int NATIVE_EDGE = 64;
    private static final int PAGE_EDGE = 8;
    private static final int PAGES_PER_AXIS = NATIVE_EDGE / PAGE_EDGE;
    private static final int PAGE_COUNT = PAGES_PER_AXIS * PAGES_PER_AXIS;
    private static final int READ_LIMIT = 4;
    // At 128 chunks a 64-sample D6 section spans the 4096-block view diameter.
    private static final int OVERVIEW_DETAIL = 6;
    private static final int INNER_DETAIL = 3;
    private static final int OVERVIEW_PAGE = PAGE_EDGE << OVERVIEW_DETAIL;
    private static final int LOCAL_DETAIL = 1;
    private static final int REMOTE_LIMIT = 2;
    private static final int STRICT_READS_BEFORE_PREVIEW = 8;
    // Cover diagonal scan drift, chunk rounding and the renderer's four-chunk recenter window.
    private static final int STRICT_CENTER_MARGIN = 2 * View.MOVE_BLOCKS + 4 * 16;
    private static final long READ_RETRY_NS = 100_000_000L;
    private static final long FIRST_SEAM_READ_NS = 50_000_000L;
    private static final long QUALITY_CHECK_NS = 1_000_000_000L;
    private static final long NO_KEY = -1;
    private static final long POS_MASK = (1L << 28) - 1;
    private static final long NATIVE_AIR_BIT = Long.MIN_VALUE;

    private final DhLodAccess api;
    private final Object provider;
    private final Object repo;
    private final Object listener;
    private final int strictDetail;
    private final Read[] reads = new Read[READ_LIMIT];
    private final RemoteRead[] remote = new RemoteRead[REMOTE_LIMIT];
    private final ReadQueue initial;
    private final LongLinkedOpenHashSet coverage = new LongLinkedOpenHashSet();
    private final LongLinkedOpenHashSet refinement = new LongLinkedOpenHashSet();
    private final LongLinkedOpenHashSet islands = new LongLinkedOpenHashSet();
    private final Overview overview = new Overview();
    private boolean pendingComplete;
    private final LongLinkedOpenHashSet updates = new LongLinkedOpenHashSet();
    private final LongLinkedOpenHashSet removals = new LongLinkedOpenHashSet();
    private final ReadQueue remoteCandidates;
    private final Long2LongOpenHashMap sentPages = new Long2LongOpenHashMap();
    private final PageProgress pageProgress = new PageProgress();
    private final Long2LongOpenHashMap readNotBefore = new Long2LongOpenHashMap();
    private final Long2ByteOpenHashMap readAttempts = new Long2ByteOpenHashMap();
    private final LongArrayList ordered = new LongArrayList();
    private final int[] scanOrder = new int[MAX_DETAIL + 1];
    private final int[] readReach = new int[MAX_DETAIL + 1];
    private final int[] pageOrder = new int[PAGE_COUNT];
    private final long[] readStartsByDetail = new long[MAX_DETAIL + 1];
    private final long[] readLeasesByDetail = new long[MAX_DETAIL + 1];
    private final long[] publishedPagesByDetail = new long[MAX_DETAIL + 1];
    private final LongPredicate seamRead = this::isSeam;
    private final ReadEligibility readEligibility = this::readAvailability;
    private final PaletteLookup statePalette = this::appearance;
    private final IntUnaryOperator biomePalette = id -> this.biomeIds[id];
    private LongLinkedOpenHashSet transferred = new LongLinkedOpenHashSet();
    private long[] stateIds = new long[64];
    private int[] biomeIds = new int[64];
    private int paletteSize;
    private int scanIndex;
    private int seamDetail = -1;
    private HorizontalQuality quality;
    private int scanX;
    private int scanZ;
    private int consecutiveUpdates;
    private int consecutiveSeamReads;
    private int workSinceRemoval;
    private boolean publishedPage;
    private long firstSeamReadUntil;
    private long nextQualityCheck;
    private volatile boolean listening = true;
    private Object full;
    private Object mapping;
    private ByteArrayList generation;
    private long fullKey;
    private int fullFlags;
    private int pageCursor;
    private long pendingKey;
    private int pendingPage;
    private int pendingKind;
    private boolean pendingFromRead;
    private boolean pending;
    private long nextReadSubmission;
    private ReadStats readStats = ReadStats.EMPTY;
    private boolean readStatsChanged;
    private long remoteRequests;
    private long nextRemoteCheck;

    static Object find(DhLodAccess api, View view) throws Throwable {
        Object proxy = (Object) api.worldProxy.invokeExact();
        if (proxy == null || !(boolean) api.worldLoaded.invokeExact(proxy)) return null;
        Object wrappedLevel;
        try {
            wrappedLevel = (Object) api.clientLevel.invokeExact(proxy);
        } catch (IllegalStateException unloading) {
            return null;
        }
        if (wrappedLevel == null || (Object) api.unwrap.invokeExact(wrappedLevel) != view.level()) return null;
        Object level = (Object) api.getDhLevel.invokeExact(wrappedLevel);
        return level == null ? null : (Object) api.getProvider.invokeExact(level);
    }

    DhLodProvider(DhLodAccess api, Object provider, View view, BooleanSupplier stopped) throws Throwable {
        super(view, stopped);
        this.api = api;
        this.provider = provider;
        strictDetail = view.strictMaxVoxel() == 0 ? -1 : Integer.numberOfTrailingZeros(view.strictMaxVoxel());
        initial = new ReadQueue(strictDetail);
        remoteCandidates = new ReadQueue(strictDetail);
        repo = (Object) api.repo.invokeExact(provider);
        scanX = view.x();
        scanZ = view.z();
        listener = Proxy.newProxyInstance(api.updateListener.getClassLoader(), new Class<?>[]{api.updateListener},
                (proxy, method, args) -> switch (method.getName()) {
                    case "OnDataSourceUpdated" -> {
                        if (listening) dirty.add((long) api.position.invokeExact(args[0]));
                        yield null;
                    }
                    case "hashCode" -> System.identityHashCode(proxy);
                    case "equals" -> proxy == args[0];
                    case "toString" -> "VoxGlint DH update listener";
                    default -> throw new UnsupportedOperationException(method.getName());
                });
        api.addListener.invokeExact(provider, listener);
        if (strictDetail >= 0) {
            LOGGER.info("VoxGlint DH strict source request radius={} chunks maxVoxel={} detail={}",
                    view.radius(), view.strictMaxVoxel(), strictDetail);
        }
    }

    @Override public int source() { return ExternalLodEncoder.DH; }
    @Override public Object identity() { return provider; }
    @Override public long remoteRequests() { return remoteRequests; }

    ReadStats readStats() {
        if (readStatsChanged) {
            readStats = new ReadStats(LongList.of(readStartsByDetail.clone()), LongList.of(readLeasesByDetail.clone()),
                    LongList.of(publishedPagesByDetail.clone()));
            readStatsChanged = false;
        }
        return readStats;
    }

    @Override
    public void move(View next) {
        super.move(next);
        if (Math.abs(next.x() - scanX) < View.MOVE_BLOCKS && Math.abs(next.z() - scanZ) < View.MOVE_BLOCKS) return;
        scanX = next.x();
        scanZ = next.z();
        readNotBefore.clear();
        readAttempts.clear();
        resetScan();
        queueOutOfRangeRemovals();
    }

    @Override
    public boolean prepare(ExternalLodEncoder encoder) throws Throwable {
        if (closed || stopped.getAsBoolean()) return false;
        long now = System.nanoTime();
        if (now >= nextQualityCheck) {
            nextQualityCheck = now + QUALITY_CHECK_NS;
            HorizontalQuality currentQuality = api.horizontalQuality();
            if (!currentQuality.equals(quality)) {
                quality = currentQuality;
                seamDetail = quality.detailAtDistance(nearBlocks());
                if (strictDetail >= 0) seamDetail = Math.min(seamDetail, strictDetail);
                fillScanOrder(scanOrder, seamDetail, strictDetail);
                if (seedCoverage(view)) prioritizeCoverage(scanOrder);
                for (int detail = 0; detail <= MAX_DETAIL; detail++) readReach[detail] = quality.readReach(view, detail);
                resetScan();
                queueOutOfRangeRemovals();
            }
        }
        collectDirty();
        if (!removals.isEmpty() && ++workSinceRemoval >= 8 && prepareRemoval(encoder)) return true;
        if (full != null && (!inRange(fullKey, View.KEEP_BLOCKS) || updates.contains(fullKey))) closeFull();
        // Index one level at a time while the DB readers and remote retrieval run in parallel.
        if (scanIndex < scanOrder.length) scan(scanOrder[scanIndex++]);
        scheduleReads();
        scheduleRemote();
        if (full != null || takeRead()) return page(encoder);
        return prepareRemoval(encoder);
    }

    private void resetScan() {
        scanIndex = 0;
        initial.clear();
        coverage.clear();
        // A rescan excludes keys already being read. Retain coverage priority if their
        // in-flight snapshot will be rejected because a newer update is pending.
        if (seedCoverage(view)) {
            for (var read : reads) {
                if (read != null && updates.contains(read.key)) prioritizeMissing(read.key);
            }
        }
        refinement.clear();
        islands.removeIf((long key) -> sentPages.containsKey(key) || !inRange(key, View.KEEP_BLOCKS));
        remoteCandidates.clear();
    }

    private void queueOutOfRangeRemovals() {
        pageProgress.retain(key -> inRange(key, View.KEEP_BLOCKS));
        for (LongIterator it = sentPages.keySet().iterator(); it.hasNext();) {
            long key = it.nextLong();
            if (!inRange(key, View.KEEP_BLOCKS)) removals.add(key);
        }
    }

    private boolean prepareRemoval(ExternalLodEncoder encoder) {
        workSinceRemoval = 0;
        while (!removals.isEmpty()) {
            long key = removals.firstLong();
            long mask = sentPages.get(key);
            if (mask != 0 && !inRange(key, View.KEEP_BLOCKS)) {
                return startRemove(encoder, key, Long.numberOfTrailingZeros(mask), false);
            }
            removals.removeFirstLong();
        }
        return false;
    }

    private void scan(int detail) throws Throwable {
        int stride = NATIVE_EDGE << detail;
        int centerX = strictDetail < 0 ? view.x() : scanX;
        int centerZ = strictDetail < 0 ? view.z() : scanZ;
        int range = strictDetail < 0 ? readReach[detail] + scanMargin(detail, View.MOVE_BLOCKS)
                : strictIndexRadius(view, detail, readReach[detail], View.MOVE_BLOCKS);
        int minX = Math.floorDiv(centerX - range, stride);
        int minZ = Math.floorDiv(centerZ - range, stride);
        int maxX = 1 + Math.floorDiv(centerX + range, stride);
        int maxZ = 1 + Math.floorDiv(centerZ + range, stride);
        @SuppressWarnings("unchecked")
        Map<Long, Long> available = (Map<Long, Long>) api.range.invokeExact(
                repo, (byte) (detail + NATIVE_MIN), minX, minZ, maxX, maxZ);
        ordered.clear();
        for (long key : available.keySet()) {
            if (seedCoverage(view) && detail == OVERVIEW_DETAIL
                    && !needsCoverage(view, key, pageProgress.visited.get(key))) continue;
            if (pageProgress.hasUnread(key) && !alreadyReading(key)
                    && (strictDetail < 0 || inRange(key, View.MOVE_BLOCKS))) ordered.add(key);
        }
        orderSections(detail, stride);
        addOrdered(initial);
        if (seedCoverage(view) && (detail == OVERVIEW_DETAIL || detail == INNER_DETAIL)) {
            for (int i = 0; i < ordered.size(); i++) {
                long key = ordered.getLong(i);
                if (needsCoverage(view, key, sentPages.get(key))) coverage.add(key);
            }
        }

        if (seedCoverage(view) && (detail == LOCAL_DETAIL || detail == 4 || detail == 5)) {
            for (int i = 0; i < ordered.size(); i++) prioritize(ordered.getLong(i));
        }

        if (api.remoteProvider.isInstance(provider)) {
            ordered.clear();
            for (int z = minZ; z < maxZ; z++) {
                for (int x = minX; x < maxX; x++) {
                    long key = position(detail, x, z);
                    if (!available.containsKey(key) && (strictDetail < 0 || inRange(key, 0))) ordered.add(key);
                }
            }
            orderSections(detail, stride);
            addOrdered(remoteCandidates);
        }
    }

    private void addOrdered(ReadQueue queue) {
        for (int i = 0; i < ordered.size(); i++) {
            long key = ordered.getLong(i);
            queue.add(key, isSeam(key));
        }
    }

    private void orderSections(int detail, int stride) {
        ordered.unstableSort((a, b) -> Long.compare(sectionDistance(a, detail, stride), sectionDistance(b, detail, stride)));
    }

    private long sectionDistance(long key, int detail, int stride) {
        int originX = x(key) * stride;
        int originZ = z(key) * stride;
        return detail == seamDetail ? seamScore(view.x(), view.z(), nearBlocks(), originX, originZ, stride)
                : view.distance(originX, originZ, stride);
    }

    private int nearBlocks() {
        return Math.min(view.near(), view.radius()) * 16;
    }

    private boolean isSeam(long key) {
        if (detail(key) != seamDetail) return false;
        int stride = NATIVE_EDGE << seamDetail;
        int radius = nearBlocks();
        return sectionDistance(key, seamDetail, stride) <= (2L * radius + stride) * stride;
    }

    private void collectDirty() {
        transferred = dirty.drain(transferred);
        while (!transferred.isEmpty()) {
            queueUpdate(transferred.removeFirstLong());
        }
        if (dirty.takeOverflow()) {
            pageProgress.clear();
            resetScan();
            for (LongIterator it = sentPages.keySet().iterator(); it.hasNext();) {
                queueUpdate(it.nextLong());
            }
            if (full != null) queueUpdate(fullKey);
            for (var read : reads) {
                if (read != null) queueUpdate(read.key);
            }
        }
    }

    private void queueUpdate(long key) {
        pageProgress.invalidate(key);
        if (requestsRead(key, true)) {
            updates.add(key);
            prioritizeMissing(key);
        }
    }

    private void prioritizeMissing(long key) {
        promoteOverview(view, key, sentPages.get(key), coverage);
    }

    static void promoteOverview(View view, long key, long sent, LongLinkedOpenHashSet queue) {
        if (seedCoverage(view) && detail(key) == OVERVIEW_DETAIL && needsCoverage(view, key, sent)) {
            queue.addAndMoveToFirst(key);
        }
    }

    private boolean requestsRead(long key, boolean dirtyRead) {
        return inRange(key, dirtyRead && sentPages.containsKey(key) ? View.KEEP_BLOCKS : View.MOVE_BLOCKS);
    }

    private ReadAvailability readAvailability(long key, boolean dirtyRead, long now) {
        if (!requestsRead(key, dirtyRead) || (!dirtyRead && seedCoverage(view)
                && detail(key) > OVERVIEW_DETAIL && !overview.hasWork(view, key))) {
            readNotBefore.remove(key);
            readAttempts.remove(key);
            return ReadAvailability.DISCARD;
        }
        long notBefore = readNotBefore.get(key);
        if (notBefore != 0 && now < notBefore) return ReadAvailability.WAIT;
        if (alreadyReading(key)) return dirtyRead ? ReadAvailability.WAIT : ReadAvailability.DISCARD;
        return ReadAvailability.READY;
    }

    private void prioritize(long key) {
        if (sentPages.get(key) != 0) return;
        int level = detail(key);
        if (level == LOCAL_DETAIL && islands.contains(key)) {
            refinement.addAndMoveToFirst(key);
        } else if (level == 4 || level == 5) {
            int width = NATIVE_EDGE << level;
            int range = width / 2;
            if (view.distance(x(key) * width, z(key) * width, width) <= range) refinement.add(key);
        }
    }

    private void refineIsland(int blockX, int blockZ) {
        int size = NATIVE_EDGE << LOCAL_DETAIL;
        long key = position(LOCAL_DETAIL, Math.floorDiv(blockX, size), Math.floorDiv(blockZ, size));
        // Promote only indexed sections. Do not generate missing terrain or queue a second read.
        if (islands.size() < READ_LIMIT && inRange(key, View.MOVE_BLOCKS) && !sentPages.containsKey(key)
                && islands.add(key) && initial.contains(key)) prioritize(key);
    }

    private long pollPriority(LongLinkedOpenHashSet queue, long now) {
        for (int count = queue.size(); count > 0; count--) {
            long key = queue.removeFirstLong();
            switch (readAvailability(key, updates.contains(key), now)) {
                case READY -> {
                    initial.remove(key);
                    return key;
                }
                case WAIT -> queue.add(key);
                case DISCARD -> { }
            }
        }
        return NO_KEY;
    }

    private void scheduleReads() throws Throwable {
        long now = System.nanoTime();
        for (int i = 0; i < reads.length; i++) {
            if (reads[i] != null) continue;
            long key = pollPriority(coverage, now);
            // Keep one channel for live changes and the original seam/regular rotation.
            if (key == NO_KEY && i != READ_LIMIT - 1) key = pollPriority(refinement, now);
            if (key == NO_KEY) key = initial.pollReady(scanOrder, updates, i, consecutiveUpdates, now, readEligibility, seamRead);
            if (key == NO_KEY) continue;
            boolean dirtyRead = updates.remove(key);
            if (dirtyRead) initial.remove(key);
            consecutiveUpdates = dirtyRead ? Math.min(READ_LIMIT, consecutiveUpdates + 1) : 0;
            CompletableFuture<?> future = (CompletableFuture<?>) api.read.invokeExact(provider, key);
            int flags = dirtyRead ? ExternalLodEncoder.DIRTY : ExternalLodEncoder.DB;
            if (future == null) {
                retryRead(key, flags);
                continue;
            }
            reads[i] = new Read(key, flags, future, ++nextReadSubmission);
            readStartsByDetail[detail(key)]++;
            readStatsChanged = true;
            if (!publishedPage && firstSeamReadUntil == 0 && isSeam(key)) firstSeamReadUntil = now + FIRST_SEAM_READ_NS;
        }
    }

    private boolean alreadyReading(long key) {
        if (full != null && fullKey == key) return true;
        for (var read : reads) {
            if (read != null && read.key == key) return true;
        }
        return false;
    }

    private boolean takeRead() throws Throwable {
        for (int n = 0; n < reads.length; n++) {
            int i = readyRead();
            if (i < 0) return false;
            var read = reads[i];
            reads[i] = null;
            Object data;
            try {
                data = read.future.join();
            } catch (CancellationException | CompletionException failure) {
                if (rejected++ == 0) LOGGER.warn("VoxGlint could not read DH section {}", read.key, failure);
                retryRead(read.key, read.flags);
                continue;
            }
            if (data == null) {
                retryRead(read.key, read.flags);
                continue;
            }
            readNotBefore.remove(read.key);
            readAttempts.remove(read.key);
            if (!inRange(read.key, View.KEEP_BLOCKS) || updates.contains(read.key)) {
                closeLease(data);
                if (updates.contains(read.key)) prioritizeMissing(read.key);
                continue;
            }
            full = data;
            fullKey = read.key;
            fullFlags = read.flags;
            pageCursor = 0;
            boolean seam = isSeam(fullKey);
            consecutiveSeamReads = seam ? consecutiveSeamReads + 1 : 0;
            orderPages(pageOrder, view, fullKey, seamDetail, seam);
            if (fullFlags == ExternalLodEncoder.DIRTY) dirtyReads++;
            else dbReads++;
            readLeasesByDetail[detail(fullKey)]++;
            readStatsChanged = true;
            mapping = (Object) api.mapping.invokeExact(full);
            generation = (ByteArrayList) api.generation.invokeExact(full);
            paletteSize = (int) api.maxId.invokeExact(mapping) + 1;
            if (paletteSize > stateIds.length) {
                stateIds = new long[paletteSize];
                biomeIds = new int[paletteSize];
            }
            Arrays.fill(stateIds, 0, paletteSize, -1);
            return true;
        }
        return false;
    }

    private int readyRead() {
        if (seedCoverage(view)) {
            int first = -1;
            for (int i = 0; i < reads.length; i++) {
                var read = reads[i];
                if (read != null && detail(read.key) == OVERVIEW_DETAIL && read.future.isDone()
                        && needsCoverage(view, read.key, sentPages.get(read.key))
                        && (first < 0 || read.submission < reads[first].submission)) first = i;
            }
            if (first >= 0) return first;
        }
        boolean firstSeamWindow = !publishedPage && firstSeamReadUntil != 0 && System.nanoTime() < firstSeamReadUntil;
        return oldestReadyRead(reads, seamRead, consecutiveSeamReads, firstSeamWindow);
    }

    static int oldestReadyRead(Read[] reads, LongPredicate isSeam, int consecutiveSeamReads, boolean firstSeamWindow) {
        // Slot order changes as scheduleReads backfills, so it cannot order completed requests.
        int seam = -1;
        int regular = -1;
        boolean seamRunning = false;
        for (int i = 0; i < reads.length; i++) {
            var read = reads[i];
            if (read == null) continue;
            boolean nearSeam = isSeam.test(read.key);
            if (!read.future.isDone()) {
                seamRunning |= nearSeam;
            } else if (nearSeam) {
                if (seam < 0 || read.submission < reads[seam].submission) seam = i;
            } else if (regular < 0 || read.submission < reads[regular].submission) {
                regular = i;
            }
        }
        return chooseReadyRead(seam, regular, consecutiveSeamReads, firstSeamWindow && seamRunning);
    }

    static int chooseReadyRead(int seam, int regular, int consecutiveSeamReads, boolean waitForKnownSeam) {
        if (seam >= 0 && (regular < 0 || consecutiveSeamReads < READ_LIMIT - 1)) return seam;
        if (seam < 0 && waitForKnownSeam) return -1;
        return regular;
    }

    private void retryRead(long key, int flags) {
        byte attempts = readAttempts.get(key);
        boolean dirtyRead = flags == ExternalLodEncoder.DIRTY || updates.contains(key);
        if (attempts >= 2 || !requestsRead(key, dirtyRead)) {
            readNotBefore.remove(key);
            readAttempts.remove(key);
            missing++;
            return;
        }
        retries++;
        readAttempts.put(key, (byte) (attempts + 1));
        readNotBefore.put(key, System.nanoTime() + READ_RETRY_NS);
        if (dirtyRead) updates.add(key);
        else initial.add(key, isSeam(key));
        prioritizeMissing(key);
    }

    private void scheduleRemote() throws Throwable {
        long now = System.nanoTime();
        if (remoteCandidates.isEmpty() || now < nextRemoteCheck) return;
        nextRemoteCheck = now + 100_000_000L;
        for (int i = 0; i < remote.length; i++) {
            if (remote[i] != null && !remote[i].future.isDone()) continue;
            if (!(boolean) api.canQueue.invokeExact(provider, false)) return;
            for (int j = 0; j < 32; j++) {
                long key = remoteCandidates.poll(scanOrder, i == 0);
                if (key == NO_KEY) return;
                if (!inRange(key, 0) || sentPages.containsKey(key) || updates.contains(key)
                        || alreadyReading(key) || alreadyRetrieving(key) || !(boolean) api.allowed.invokeExact(provider, key)) continue;
                var future = (CompletableFuture<?>) api.retrieve.invokeExact(provider, Long.valueOf(key));
                if (future == null) {
                    remoteCandidates.add(key, isSeam(key));
                    return;
                }
                remote[i] = new RemoteRead(key, future);
                remoteRequests++;
                break;
            }
        }
    }

    private boolean alreadyRetrieving(long key) {
        for (var read : remote) {
            if (read != null && read.key == key && !read.future.isDone()) return true;
        }
        return false;
    }

    private boolean page(ExternalLodEncoder encoder) throws Throwable {
        while (pageCursor < PAGE_COUNT) {
            int pageIndex = pageOrder[pageCursor];
            if (pageProgress.visited(fullKey, pageIndex)
                    || (seedCoverage(view) && (sentPages.get(fullKey) & (1L << pageIndex)) == 0
                    && !overview.needed(view, fullKey, pageIndex))) {
                // Unpublished pages outside the guard band remain unread for the next recenter.
                pageCursor++;
                continue;
            }
            int detail = detail(fullKey);
            int relX = (pageIndex & (PAGES_PER_AXIS - 1)) * PAGE_EDGE;
            int relZ = (pageIndex / PAGES_PER_AXIS) * PAGE_EDGE;
            try {
                encoder.startPage(ExternalLodEncoder.UPSERT, detail, fullFlags, pageX(fullKey, pageIndex),
                        view.minY(), pageZ(fullKey, pageIndex), PAGE_EDGE, PAGE_EDGE, view.height(), 0);
                boolean covered = false;
                pendingComplete = true;
                for (int columnZ = relZ; columnZ < relZ + PAGE_EDGE; columnZ++) {
                    for (int columnX = relX; columnX < relX + PAGE_EDGE; columnX++) {
                        LongArrayList column = (LongArrayList) api.column.invokeExact(full, columnX, columnZ);
                        byte generationStep = generation.getByte(columnX * NATIVE_EDGE + columnZ);
                        boolean present = encodeColumn(encoder, column, generationStep, view.minY(), view.height(),
                                statePalette, biomePalette);
                        covered |= present;
                        pendingComplete &= present;
                        if (detail == OVERVIEW_DETAIL && seedCoverage(view) && detachedTop(column, stateIds)) {
                            refineIsland((x(fullKey) * NATIVE_EDGE + columnX) << detail,
                                    (z(fullKey) * NATIVE_EDGE + columnZ) << detail);
                        }
                    }
                }
                encoder.finishPage();
                if (covered) {
                    pending = true;
                    pendingKey = fullKey;
                    pendingPage = pageIndex;
                    pendingKind = ExternalLodEncoder.UPSERT;
                    pendingFromRead = true;
                    return true;
                }
                encoder.discardPage();
                if ((sentPages.get(fullKey) & (1L << pageIndex)) != 0) return startRemove(encoder, fullKey, pageIndex, true);
                missing++;
                pageProgress.visit(fullKey, pageIndex);
            } catch (IllegalArgumentException | IndexOutOfBoundsException malformed) {
                encoder.discardPage();
                if (rejected++ == 0) LOGGER.warn("VoxGlint rejected DH data for section {} page {}", fullKey, pageIndex, malformed);
            }
            pageCursor++;
        }
        closeFull();
        return false;
    }

    private boolean startRemove(ExternalLodEncoder encoder, long key, int page, boolean fromRead) {
        int detail = detail(key);
        encoder.startPage(ExternalLodEncoder.REMOVE, detail, 0, pageX(key, page),
                view.minY(), pageZ(key, page), PAGE_EDGE, PAGE_EDGE, view.height(), 0);
        encoder.finishPage();
        pending = true;
        pendingKey = key;
        pendingPage = page;
        pendingKind = ExternalLodEncoder.REMOVE;
        pendingFromRead = fromRead;
        return true;
    }

    @Override
    public boolean obsolete() {
        if (!pending) return false;
        if (!pendingFromRead) return inRange(pendingKey, View.KEEP_BLOCKS);
        return dirty.pending(pendingKey) || !inRange(pendingKey, View.KEEP_BLOCKS);
    }

    @Override
    public void finish(boolean published) {
        if (!pending) return;
        if (published) {
            if (pendingKind == ExternalLodEncoder.UPSERT) {
                publishedPagesByDetail[detail(pendingKey)]++;
                readStatsChanged = true;
            }
            if (!publishedPage && pendingKind == ExternalLodEncoder.UPSERT) {
                publishedPage = true;
                LOGGER.info("VoxGlint DH first native page detail {} (seam detail {})", detail(pendingKey), seamDetail);
            }
            long bit = 1L << pendingPage;
            long old = sentPages.get(pendingKey);
            long updated = pendingKind == ExternalLodEncoder.UPSERT ? old | bit : old & ~bit;
            if (updated == 0) sentPages.remove(pendingKey);
            else sentPages.put(pendingKey, updated);
            if (pendingFromRead) pageProgress.visit(pendingKey, pendingPage);
            if (seedCoverage(view) && detail(pendingKey) == OVERVIEW_DETAIL
                    && overview.record(pendingKey, pendingPage,
                    pendingKind == ExternalLodEncoder.UPSERT && pendingComplete)
                    && inRange(pendingKey, View.MOVE_BLOCKS)) {
                // A partial update or removal may expose a previously hidden parent.
                resetScan();
            }
        }
        if (pendingFromRead) {
            if (published) pageCursor++;
            else closeFull();
        }
        pending = false;
    }

    private void closeFull() {
        closeLease(full);
        full = null;
        generation = null;
        mapping = null;
    }

    private static void closeLease(Object data) {
        if (data == null) return;
        try {
            ((AutoCloseable) data).close();
        } catch (Exception failure) {
            LOGGER.warn("VoxGlint could not return DH full data to its pool", failure);
        }
    }

    private long appearance(ExternalLodEncoder encoder, int id) throws Throwable {
        if (id < 0 || id >= paletteSize) throw new IllegalArgumentException("Invalid DH mapping ID " + id);
        long value = stateIds[id];
        if (value != -1) return value;
        Object block = (Object) api.block.invokeExact(mapping, id);
        Object unwrapped = (Object) api.unwrap.invokeExact(block);
        BlockState state;
        if (unwrapped instanceof BlockState blockState) state = blockState;
        else if (unwrapped == null && (boolean) api.isAir.invokeExact(block)) state = Blocks.AIR.defaultBlockState();
        else throw new IllegalArgumentException("Unknown DH block state wrapper " + block);
        Object biome = (Object) api.biome.invokeExact(mapping, id);
        String key = (String) api.biomeKey.invokeExact(biome);
        biomeIds[id] = encoder.biome("EMPTY".equals(key) ? null : key);
        value = paletteAppearance(encoder, state);
        stateIds[id] = value;
        return value;
    }

    private int scanMargin(int detail, int extra) {
        return seedCoverage(view) && detail >= OVERVIEW_DETAIL ? Math.max(extra, OVERVIEW_PAGE) : extra;
    }

    private boolean inRange(long key, int extra) {
        int detail = detail(key);
        if (detail < 0 || detail > MAX_DETAIL) return false;
        int stride = NATIVE_EDGE << detail;
        int originX = x(key) * stride;
        int originZ = z(key) * stride;
        if (strictDetail < 0) return view.distance(originX, originZ, stride) <= readReach[detail] + scanMargin(detail, extra);
        return inStrictRange(view, scanX, scanZ, originX, originZ, detail, readReach[detail], extra);
    }

    static boolean inStrictRange(View view, int centerX, int centerZ, int originX, int originZ,
                                 int detail, int reach, int extra) {
        // Keep every page in a section that intersects the window. A section already marked sent
        // will then still cover all of its original pages after a later recenter.
        int extent = (NATIVE_EDGE << detail) - 1;
        int dx = Math.max(0, Math.max(originX - centerX, centerX - (originX + extent)));
        int dz = Math.max(0, Math.max(originZ - centerZ, centerZ - (originZ + extent)));
        long outer = strictOuterRadius(view, detail, extra);
        return Math.max(dx, dz) <= strictIndexRadius(view, detail, reach, extra)
                && (long) dx * dx + (long) dz * dz <= outer * outer;
    }

    private static int strictIndexRadius(View view, int detail, int reach, int extra) {
        int outer = strictOuterRadius(view, detail, extra);
        return reach == view.radius() * 16 ? outer : Math.min(reach + extra, outer);
    }

    private static int strictOuterRadius(View view, int detail, int extra) {
        return view.radius() * 16 + STRICT_CENTER_MARGIN + (1 << detail) + Math.max(0, extra - View.MOVE_BLOCKS);
    }

    @Override
    public void close() {
        closed = true;
        listening = false;
        try {
            api.removeListener.invokeExact(provider, listener);
        } catch (Throwable failure) {
            LOGGER.warn("VoxGlint could not remove its DH notification listener", failure);
        }
        closeFull();
        for (int i = 0; i < reads.length; i++) {
            var read = reads[i];
            if (read == null) continue;
            read.future.whenComplete((data, failure) -> closeLease(data));
            reads[i] = null;
        }
    }

    @FunctionalInterface
    interface PaletteLookup {
        long get(ExternalLodEncoder encoder, int id) throws Throwable;
    }

    static long paletteAppearance(ExternalLodEncoder encoder, BlockState state) {
        long appearance = encoder.appearance(state);
        return state.isAir() ? appearance | NATIVE_AIR_BIT : appearance;
    }

    static boolean encodeColumn(ExternalLodEncoder encoder, LongArrayList column, byte generationStep,
                                int minY, int height, PaletteLookup state, IntUnaryOperator biome) throws Throwable {
        encoder.startColumn();
        // DOWN_SAMPLED (-1) can be set before the parent column is copied. An empty inherited
        // column cannot establish known air and suppress coverage from its coarser parent.
        boolean covered = generationStep > 0;
        int previousNativeEnd = 0;
        for (int i = column.size() - 1; i >= 0; i--) {
            long packed = column.getLong(i);
            if (packed == 0) continue;
            int id = (int) (packed & Integer.MAX_VALUE);
            int length = (int) (packed >>> 32) & 4095;
            int bottom = (int) (packed >>> 44) & 4095;
            int end = bottom + length;
            if (length == 0 || bottom < previousNativeEnd) {
                throw new IllegalArgumentException("Invalid native DH span " + bottom + ".." + end);
            }
            previousNativeEnd = end;
            long appearance = state.get(encoder, id);
            if (end > height) {
                // Full chunk conversion and rough surface generation use different DH air
                // ceilings. Downsampling can leave separate spans above both boundaries.
                boolean nativeAir = (appearance & NATIVE_AIR_BIT) != 0;
                if (!nativeAir || (end != height + 1 && end != height - minY) || bottom > height + 1) {
                    throw new IllegalArgumentException("DH span outside the dimension: " + bottom + ".." + end
                            + "/" + height + ", air=" + nativeAir);
                }
                if (bottom >= height) continue;
                end = height;
            }
            encoder.span(bottom, end, appearance & Long.MAX_VALUE, biome.applyAsInt(id), (int) (packed >>> 56));
            covered = true;
        }
        encoder.endColumn(covered);
        return covered;
    }

    static long position(int detail, int x, int z) {
        return ((long) z & POS_MASK) << 36 | ((long) x & POS_MASK) << 8 | (detail + NATIVE_MIN);
    }

    static int detail(long key) { return ((int) key & 127) - NATIVE_MIN; }
    static int x(long key) { return (int) ((key << 28) >> 36); }
    static int z(long key) { return (int) (key >> 36); }

    static int detailForDistance(int blocks, int finest, int distanceUnit, double quadraticBase) {
        int detail = (int) (Math.log(blocks / (16.0 * distanceUnit)) / Math.log(quadraticBase));
        return BridgeMath.clamp(detail, finest, MAX_DETAIL);
    }

    record HorizontalQuality(int finestDetail, int distanceUnit, double quadraticBase) {
        int detailAtDistance(int blocks) {
            return detailForDistance(blocks, finestDetail, distanceUnit, quadraticBase);
        }

        int readReach(View view, int detail) {
            if (view.strictMaxVoxel() == (1 << detail)) return view.radius() * 16;
            int existingReach = view.reach(detail, MAX_DETAIL);
            if (detail < finestDetail || detail == MAX_DETAIL) return existingReach;
            // Invert the DH distance curve at the first block belonging to the next coarser detail.
            double boundary = 16.0 * distanceUnit * Math.pow(quadraticBase, detail + 1);
            int nativeReach = (int) Math.min(view.radius() * 16, Math.ceil(boundary) - 1);
            return Math.max(existingReach, nativeReach);
        }
    }

    // DH stores runs from the top down. A thin cap over a tall air gap is a reason
    // to request native children, never a reason to erase a run or infer solid ground.
    static boolean detachedTop(LongArrayList column, long[] palette) {
        int top = -1;
        for (int i = 0; i < column.size(); i++) {
            long packed = column.getLong(i);
            if (packed == 0) continue;
            int bottom = (int) (packed >>> 44) & 4095;
            int height = (int) (packed >>> 32) & 4095;
            if ((palette[(int) (packed & Integer.MAX_VALUE)] & NATIVE_AIR_BIT) != 0) {
                if (top >= 0) return height >= 16 && top - bottom - height <= 32;
            } else if (top < 0) top = bottom + height;
        }
        return false;
    }

    static final class Overview {
        private final Long2LongOpenHashMap complete = new Long2LongOpenHashMap();

        boolean record(long key, int page, boolean valid) {
            long old = complete.get(key);
            long bit = 1L << page;
            long next = valid ? old | bit : old & ~bit;
            if (next == 0) complete.remove(key);
            else complete.put(key, next);
            return !valid && (old & bit) != 0;
        }

        boolean hasWork(View view, long key) {
            for (int page = 0; page < PAGE_COUNT; page++) if (needed(view, key, page)) return true;
            return false;
        }

        // Publishing an extra coarse parent dirties all overlapping finer pages in UE.
        // Skip a new parent only where every in-window child is already fully published.
        boolean needed(View view, long key, int page) {
            int level = detail(key);
            if (level < OVERVIEW_DETAIL) return true;
            if (level == OVERVIEW_DETAIL) return overviewPage(view, key, page);
            int width = PAGE_EDGE << level;
            int x0 = pageX(key, page), z0 = pageZ(key, page);
            for (int z = z0; z < z0 + width; z += OVERVIEW_PAGE) {
                for (int x = x0; x < x0 + width; x += OVERVIEW_PAGE) {
                    if (view.distance(x, z, OVERVIEW_PAGE) > view.radius() * 16 + OVERVIEW_PAGE) continue;
                    int px = Math.floorDiv(x, OVERVIEW_PAGE), pz = Math.floorDiv(z, OVERVIEW_PAGE);
                    long section = position(OVERVIEW_DETAIL, px >> 3, pz >> 3);
                    int child = (pz & 7) * PAGES_PER_AXIS + (px & 7);
                    if ((complete.get(section) & (1L << child)) == 0) return true;
                }
            }
            return false;
        }
    }

    static boolean seedCoverage(View view) {
        return view.strictMaxVoxel() == 0 && view.radius() == 128;
    }

    static void prioritizeCoverage(int[] order) {
        int next = order.length;
        for (int i = order.length - 1; i >= 0; i--) {
            int detail = order[i];
            if (detail != OVERVIEW_DETAIL && detail != INNER_DETAIL && detail != 4 && detail != 5) order[--next] = detail;
        }
        order[0] = OVERVIEW_DETAIL;
        order[1] = INNER_DETAIL;
        order[2] = 4;
        order[3] = 5;
    }

    static boolean overviewPage(View view, long key, int page) {
        // A scan can still be in flight when the next recenter occurs. Keep one native page
        // beyond the square, including the far edge on transitions across a page boundary.
        return view.distance(pageX(key, page), pageZ(key, page), OVERVIEW_PAGE) <= view.radius() * 16 + OVERVIEW_PAGE;
    }

    static boolean needsCoverage(View view, long key, long sent) {
        if (detail(key) == INNER_DETAIL) {
            int stride = NATIVE_EDGE << INNER_DETAIL;
            return sent == 0 && view.distance(x(key) * stride, z(key) * stride, stride) <= view.near() * 16 + 16;
        }
        if (detail(key) != OVERVIEW_DETAIL) return false;
        for (long unread = ~sent; unread != 0; unread &= unread - 1) {
            if (overviewPage(view, key, Long.numberOfTrailingZeros(unread))) return true;
        }
        return false;
    }

    static void fillScanOrder(int[] order, int seam, int strictDetail) {
        order[0] = seam;
        int index = 1;
        if (strictDetail >= 0) {
            if (strictDetail != seam) order[index++] = strictDetail;
            if (seam + 1 < strictDetail) order[index++] = seam + 1;
            for (int detail = strictDetail - 1; detail >= 0; detail--) {
                if (detail != seam && detail != seam + 1) order[index++] = detail;
            }
            for (int detail = strictDetail + 1; detail <= MAX_DETAIL; detail++) order[index++] = detail;
            return;
        }
        if (seam < MAX_DETAIL) order[index++] = seam + 1;
        for (int detail = MAX_DETAIL; detail >= 0; detail--) {
            if (detail != seam && detail != seam + 1) order[index++] = detail;
        }
    }

    static void orderPages(int[] order, View view, long key, int seamDetail, boolean seam) {
        int near = Math.min(view.near(), view.radius()) * 16;
        int detail = detail(key);
        if (seedCoverage(view) && detail >= INNER_DETAIL && detail <= OVERVIEW_DETAIL) {
            int width = PAGE_EDGE << detail;
            for (int page = 0; page < PAGE_COUNT; page++) order[page] = page;
            IntArrays.quickSort(order, (a, b) -> Integer.compare(
                    view.distance(pageX(key, a), pageZ(key, a), width),
                    view.distance(pageX(key, b), pageZ(key, b), width)));
        } else if (detail > seamDetail + 1) {
            // Broad pages that can reach the seam follow the other pages from this lease.
            long nearby = 0;
            int count = 0;
            int width = PAGE_EDGE << detail;
            int margin = near + (1 << detail);
            for (int page = 0; page < PAGE_COUNT; page++) {
                if (view.distance(pageX(key, page), pageZ(key, page), width) <= margin) nearby |= 1L << page;
                else order[count++] = page;
            }
            while (nearby != 0) {
                order[count++] = Long.numberOfTrailingZeros(nearby);
                nearby &= nearby - 1;
            }
        } else {
            for (int page = 0; page < PAGE_COUNT; page++) order[page] = page;
            if (seam) IntArrays.quickSort(order, (a, b) -> Long.compare(pageSeamScore(view, key, near, a),
                    pageSeamScore(view, key, near, b)));
        }
    }

    private static long pageSeamScore(View view, long key, int near, int page) {
        return seamScore(view.x(), view.z(), near, pageX(key, page), pageZ(key, page), PAGE_EDGE << detail(key));
    }

    private static int pageX(long key, int page) {
        return (x(key) * NATIVE_EDGE + (page % PAGES_PER_AXIS) * PAGE_EDGE) << detail(key);
    }

    private static int pageZ(long key, int page) {
        return (z(key) * NATIVE_EDGE + (page / PAGES_PER_AXIS) * PAGE_EDGE) << detail(key);
    }

    static long seamScore(int viewerX, int viewerZ, int near, int x, int z, int width) {
        int maxX = x + width - 1;
        int maxZ = z + width - 1;
        int minDx = Math.max(0, Math.max(x - viewerX, viewerX - maxX));
        int minDz = Math.max(0, Math.max(z - viewerZ, viewerZ - maxZ));
        int maxDx = Math.max(Math.abs(x - viewerX), Math.abs(maxX - viewerX));
        int maxDz = Math.max(Math.abs(z - viewerZ), Math.abs(maxZ - viewerZ));
        long nearSq = (long) near * near;
        long minSq = (long) minDx * minDx + (long) minDz * minDz;
        long maxSq = (long) maxDx * maxDx + (long) maxDz * maxDz;
        return Math.max(0, Math.max(minSq - nearSq, nearSq - maxSq));
    }

    /** Tracks examined pages separately from resident pages, including pages with no native coverage. */
    static final class PageProgress {
        private final Long2LongOpenHashMap visited = new Long2LongOpenHashMap();

        boolean hasUnread(long key) { return visited.get(key) != -1L; }

        boolean visited(long key, int page) { return (visited.get(key) & (1L << page)) != 0; }

        void visit(long key, int page) { visited.put(key, visited.get(key) | (1L << page)); }

        void invalidate(long key) { visited.remove(key); }

        void clear() { visited.clear(); }

        void retain(LongPredicate keep) {
            for (LongIterator it = visited.keySet().iterator(); it.hasNext();) {
                if (!keep.test(it.nextLong())) it.remove();
            }
        }
    }

    enum ReadAvailability { READY, WAIT, DISCARD }

    @FunctionalInterface
    interface ReadEligibility {
        ReadAvailability check(long key, boolean dirty, long now);
    }

    /** The preferred sections get the first working slots. The other levels rotate independently. */
    static final class ReadQueue {
        private final LongLinkedOpenHashSet seam = new LongLinkedOpenHashSet();
        private final LongLinkedOpenHashSet[] regular = new LongLinkedOpenHashSet[MAX_DETAIL + 1];
        private final int strictDetail;
        private int next = 1;
        private int nextPreview;
        private int strictReads;

        ReadQueue(int strictDetail) {
            this.strictDetail = strictDetail;
            Arrays.setAll(regular, ignored -> new LongLinkedOpenHashSet());
        }

        void add(long key, boolean preferred) {
            var level = regular[detail(key)];
            if (preferred) {
                level.remove(key);
                seam.add(key);
            } else {
                seam.remove(key);
                level.add(key);
            }
        }

        boolean contains(long key) {
            return regular[detail(key)].contains(key) || seam.contains(key);
        }

        void remove(long key) {
            seam.remove(key);
            regular[detail(key)].remove(key);
        }

        long pollReady(int[] order, LongLinkedOpenHashSet updates, int slot, int consecutiveUpdates, long now,
                       ReadEligibility eligibility, LongPredicate isSeam) {
            boolean updatesFirst = (slot != 0 || !hasSeam()) && consecutiveUpdates < READ_LIMIT;
            if (updatesFirst) {
                long key = pollReadyUpdate(updates, now, eligibility);
                if (key != NO_KEY) return key;
            }
            // A blocked key does not use a native read slot. Rotate it and try another level.
            for (int candidate = 0; candidate < READ_LIMIT; candidate++) {
                long key = poll(order, slot < READ_LIMIT - 1);
                if (key == NO_KEY) break;
                boolean dirty = updates.contains(key);
                switch (eligibility.check(key, dirty, now)) {
                    case READY -> { return key; }
                    case WAIT -> { if (!dirty) add(key, isSeam.test(key)); }
                    case DISCARD -> updates.remove(key);
                }
            }
            return updatesFirst ? NO_KEY : pollReadyUpdate(updates, now, eligibility);
        }

        private static long pollReadyUpdate(LongLinkedOpenHashSet updates, long now, ReadEligibility eligibility) {
            for (int i = Math.min(READ_LIMIT, updates.size()); i > 0; i--) {
                long key = updates.firstLong();
                switch (eligibility.check(key, true, now)) {
                    case READY -> { return key; }
                    case WAIT -> updates.addAndMoveToLast(key);
                    case DISCARD -> updates.removeFirstLong();
                }
            }
            return NO_KEY;
        }

        long poll(int[] order, boolean preferSeam) {
            if (strictDetail >= 0) return pollStrict(order, preferSeam);
            if (preferSeam && !seam.isEmpty()) return seam.removeFirstLong();
            long key = pollRegular(order, regular.length);
            return key != NO_KEY || seam.isEmpty() ? key : seam.removeFirstLong();
        }

        private long pollStrict(int[] order, boolean preferSeam) {
            if (strictReads >= STRICT_READS_BEFORE_PREVIEW) {
                long preview = pollPreview(order);
                if (preview != NO_KEY) return preview;
            }
            long key = preferSeam && !seam.isEmpty() ? seam.removeFirstLong() : pollRegular(order, strictDetail + 1);
            if (key == NO_KEY && !seam.isEmpty()) key = seam.removeFirstLong();
            if (key == NO_KEY) return pollPreview(order);
            strictReads = Math.min(STRICT_READS_BEFORE_PREVIEW, strictReads + 1);
            return key;
        }

        private long pollRegular(int[] order, int levels) {
            if (next >= levels) next = 0;
            for (int i = 0; i < levels; i++) {
                var level = regular[order[next]];
                next = (next + 1) % levels;
                if (!level.isEmpty()) return level.removeFirstLong();
            }
            return NO_KEY;
        }

        private long pollPreview(int[] order) {
            int first = strictDetail + 1;
            int levels = order.length - first;
            for (int i = 0; i < levels; i++) {
                var level = regular[order[first + nextPreview]];
                nextPreview = (nextPreview + 1) % levels;
                if (!level.isEmpty()) {
                    strictReads = 0;
                    return level.removeFirstLong();
                }
            }
            return NO_KEY;
        }

        void clear() {
            seam.clear();
            for (var level : regular) level.clear();
            next = 1;
            nextPreview = 0;
            strictReads = 0;
        }

        boolean isEmpty() {
            if (hasSeam()) return false;
            for (var level : regular) {
                if (!level.isEmpty()) return false;
            }
            return true;
        }

        boolean hasSeam() { return !seam.isEmpty(); }
    }

    record ReadStats(LongList startedByDetail, LongList leasedByDetail, LongList publishedPagesByDetail) {
        static final ReadStats EMPTY = new ReadStats(LongList.of(), LongList.of(), LongList.of());

        Map<String, Object> asMap() {
            return JsonWriter.object("startedByDetail", startedByDetail, "leasedByDetail", leasedByDetail,
                    "publishedPagesByDetail", publishedPagesByDetail);
        }
    }

    record Read(long key, int flags, CompletableFuture<?> future, long submission) {}
    private record RemoteRead(long key, CompletableFuture<?> future) {}
}
