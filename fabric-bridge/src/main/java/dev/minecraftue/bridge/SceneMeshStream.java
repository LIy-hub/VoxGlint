package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.chunk.RenderRegionCache;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.resources.Identifier;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.phys.Vec3;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.NavigableSet;
import java.util.Set;
import java.util.TreeSet;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

final class SceneMeshStream {
    private final WaterGridStream waterGrid;

    SceneMeshStream(WaterGridStream waterGrid) {
        this.waterGrid = waterGrid;
    }

    private static final int WORKER_THREADS = BridgeMath.clamp(Runtime.getRuntime().availableProcessors() / 2, 2, 8);
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final boolean TIME_SECTIONS = Boolean.getBoolean("minecraftue.fluidTimings");
    private static final com.sun.management.ThreadMXBean ALLOCATIONS =
            TIME_SECTIONS && java.lang.management.ManagementFactory.getThreadMXBean() instanceof com.sun.management.ThreadMXBean bean
                    && bean.isThreadAllocatedMemorySupported() && bean.isThreadAllocatedMemoryEnabled() ? bean : null;

    private static final boolean TRACE = Boolean.getBoolean("minecraftue.terrainTrace");
    private static final boolean EARLY_EDITS = BridgeLatencyCapture.EARLY_EDITS;
    private static final int BULK_WORKERS = WORKER_THREADS - 1;
    private final AtomicInteger workerIds = new AtomicInteger();
    private final ThreadPoolExecutor worker = compilerPool(BULK_WORKERS, BULK_WORKERS, "bulk");
    private final ThreadPoolExecutor priorityWorker = compilerPool(1, WORKER_THREADS, "near");
    private final List<McSectionCompiler.Buffers> allocatedBuffers = new CopyOnWriteArrayList<>();
    private final ThreadLocal<McSectionCompiler.Buffers> workerBuffers = ThreadLocal.withInitial(() -> {
        McSectionCompiler.Buffers pack = new McSectionCompiler.Buffers();
        allocatedBuffers.add(pack);
        return pack;
    });
    private final Map<ChunkPos, LevelChunk> neighborhood = new HashMap<>();
    private final Set<ChunkPos> tracked = new HashSet<>();
    private final Set<ChunkPos> replacements = new HashSet<>();
    private final NavigableSet<SectionPos> dirty = new TreeSet<>(this::compareSections);
    private final NavigableSet<SectionPos> urgentDirty = new TreeSet<>(this::compareSections);
    private final Map<SectionPos, EditGroup> editedThisTick = new HashMap<>();
    private final Map<SectionPos, Long> sectionBatches = new HashMap<>();
    private final Map<SectionPos, Long> editTimes = new HashMap<>();
    private final Map<SectionPos, EditSample> timedEdits = new HashMap<>();
    private final Set<SectionPos> blockDirty = new HashSet<>();
    private int timingRequest;

    void timeEdits(int request) {
        timedEdits.clear();
        timingRequest = request;
    }
    private final Set<SectionPos> published = new HashSet<>();
    private final Map<SectionPos, byte[]> publishedGlass = new HashMap<>();
    private final LinkedHashMap<SectionPos, CompileJob> jobs = new LinkedHashMap<>();
    private ClientLevel level;
    private McSectionCompiler compiler;
    private TerrainAtlasTransfer atlas;
    private HeightTransfer heightTransfer;
    private ByteBuffer clipmapBlockTextures;
    private Map<Identifier, TerrainEmission.Color> emissionColors = Map.of();
    private GlassFilterMaterials glassFilters = GlassFilterMaterials.EMPTY;
    private boolean atlasSent;
    private SectionPos focus;
    private int trackedRadius;
    private boolean notifiedReady;
    private boolean editBatchesEnabled;
    private boolean voxelLighting;
    private long nextEditBatch;
    private LocalTransport.Connection streamPeer;
    private int streamScene;
    private Vec3 lastEye;
    private static final boolean INCREMENTAL = Boolean.parseBoolean(System.getProperty("voxglint.near.incremental", "true"));
    private static final boolean PREDICT = Boolean.parseBoolean(System.getProperty("voxglint.near.predict", "true"));
    private static final boolean BULK_REFILL = INCREMENTAL &&
            Boolean.parseBoolean(System.getProperty("voxglint.near.bulkRefill", "true"));
    private final NearColumnWindow window = new NearColumnWindow();
    private boolean forceRescan;
    private ChunkPos lead;
    private final Map<SectionPos, CompileJob> speculative = new HashMap<>();
    private static final int PREFETCH_LIMIT = 8;

    private void invalidatePredictions(ChunkPos column) {
        if (speculative.isEmpty()) return;
        speculative.entrySet().removeIf(entry -> {
            if (entry.getKey().chunk().getChessboardDistance(column) > 1) return false;
            cancel(entry.getValue());
            return true;
        });
    }

    private void clearPredictions() {
        speculative.values().forEach(this::cancel);
        speculative.clear();
    }

    void storageChanged(ClientLevel world, ChunkPos serverCenter) {
        if (world != level || focus == null || !INCREMENTAL) return;
        // A normal one-column move stays inside the client's extra storage margin.
        // A server correction or resized ring can silently discard packets.
        if (serverCenter == null || serverCenter.getChessboardDistance(focus.chunk()) > 1) forceRescan = true;
    }

    private ThreadPoolExecutor compilerPool(int threads, int queued, String name) {
        return new ThreadPoolExecutor(threads, threads, 0L, TimeUnit.NANOSECONDS, new ArrayBlockingQueue<>(queued),
                task -> BridgeThreads.daemon(
                        "Minecraft UE Section Compiler-" + name + "-" + workerIds.incrementAndGet(), task));
    }

    private FluidProfiles fluidProfiles = FluidProfiles.EMPTY;

    FluidProfiles fluids() { return fluidProfiles; }

    void start(Minecraft minecraft, ClientLevel level, TextureAtlas blocks, boolean stainedGlass, boolean editBatches,
               boolean extendedAtlas, FluidProfiles profiles) {
        this.level = level;
        editBatchesEnabled = editBatches;
        atlas = new TerrainAtlasTransfer(blocks, minecraft.getResourceManager(), extendedAtlas);
        fluidProfiles = profiles;
        emissionColors = atlas.emissionColors();
        glassFilters = stainedGlass ? GlassFilterMaterials.load(minecraft.getResourceManager()) : GlassFilterMaterials.EMPTY;
        atlasSent = false;
        clipmapBlockTextures = ClipmapBlockTextures.encode(McTerrain.models(minecraft), blocks, atlas.layout());
        compiler = new McSectionCompiler(minecraft);
    }

    TerrainAtlasCache.Layout blockAtlasLayout() {
        return atlas == null ? null : atlas.layout();
    }

    Map<String, Object> sectionStatus(SectionPos section) {
        return Map.of("queuedToRenderer", published.contains(section),
                "compileJob", jobs.containsKey(section), "glassPublished", publishedGlass.containsKey(section));
    }

    void reset() {
        timedEdits.values().forEach(sample -> sample.event("editSceneReset", 0, 0));
        jobs.values().forEach(this::cancel);
        jobs.clear();
        clearPredictions();
        level = null;
        compiler = null;
        fluidProfiles = FluidProfiles.EMPTY;
        emissionColors = Map.of();
        glassFilters = GlassFilterMaterials.EMPTY;
        clipmapBlockTextures = null;
        closeAtlas();
        if (heightTransfer != null) { heightTransfer.close(); heightTransfer = null; }
        notifiedReady = false;
        editBatchesEnabled = false;
        neighborhood.clear();
        tracked.clear();
        replacements.clear();
        dirty.clear();
        urgentDirty.clear();
        blockDirty.clear();
        editedThisTick.clear();
        sectionBatches.clear();
        nextEditBatch = 0;
        editTimes.clear();
        timedEdits.clear();
        published.clear();
        publishedGlass.clear();
        focus = null;
        trackedRadius = 0;
        streamPeer = null;
        voxelLighting = false;
        streamScene = 0;
        lastEye = null;
        lead = null;
        forceRescan = false;
    }

    private void closeAtlas() {
        if (atlas != null) {
            atlas.close();
            atlas = null;
        }
    }

    void close() {
        reset();
        worker.shutdownNow();
        priorityWorker.shutdownNow();
        try {
            worker.awaitTermination(2, TimeUnit.SECONDS);
            priorityWorker.awaitTermination(2, TimeUnit.SECONDS);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
        for (McSectionCompiler.Buffers pack : allocatedBuffers) {
            pack.close();
        }
        allocatedBuffers.clear();
    }

    void blockChanged(ClientLevel changedLevel, BlockPos pos) {
        if (level == changedLevel) {
            if (!speculative.isEmpty()) invalidatePredictions(SectionPos.of(pos).chunk());
            var affected = editBatchesEnabled ? new ArrayList<SectionPos>(8) : null;
            var capture = timingRequest == 0 ? null : BridgeLatencyCapture.current(streamPeer);
            long action = capture == null ? 0 : capture.nextId();
            if (capture != null) capture.event("editMutation", streamScene, action, pos.asLong(), 0);
            SectionPos.aroundAndAtBlockPos(pos.asLong(), packed -> {
                SectionPos section = SectionPos.of(packed);
                if (markDirty(section, true, true, capture, action) && affected != null) {
                    affected.add(section);
                }
            });
            if (affected != null && affected.size() > 1) {
                groupEdit(affected);
            }
        }
    }

    private void groupEdit(List<SectionPos> affected) {
        // Only edits sharing an affected section depend on each other.
        EditGroup group = null;
        for (SectionPos section : affected) {
            EditGroup previous = editedThisTick.get(section);
            if (previous == null || previous == group) continue;
            if (group == null) {
                group = previous;
                continue;
            }
            if (previous.sections.size() > group.sections.size()) {
                EditGroup smaller = group;
                group = previous;
                previous = smaller;
            }
            group.sections.addAll(previous.sections);
            for (SectionPos member : previous.sections) editedThisTick.put(member, group);
        }
        if (group == null) group = new EditGroup();
        for (SectionPos section : affected) {
            group.sections.add(section);
            editedThisTick.put(section, group);
        }
    }

    void lightChanged(ClientLevel changedLevel, SectionPos section) {
        if (level == changedLevel) {
            invalidatePredictions(section.chunk());
            markDirty(section, true, false, timingRequest == 0 ? null : BridgeLatencyCapture.current(streamPeer), 0);
        }
    }

    void chunkReplaced(LevelChunk chunk) {
        if (level == chunk.getLevel()) {
            invalidatePredictions(chunk.getPos());
            replacements.add(chunk.getPos());
        }
    }

    void chunkDropped(ChunkPos pos) {
        invalidatePredictions(pos);
        if (neighborhood.containsKey(pos)) {
            replacements.add(pos);
        }
    }

    private boolean markDirty(SectionPos pos, boolean fromEdit, boolean fromBlock,
                              BridgeLatencyCapture.Session capture, long action) {
        if (pos.y() < McWorld.minSection(level) || pos.y() > McWorld.maxSection(level) || !tracked.contains(pos.chunk())) {
            return false;
        }
        LevelChunk chunk = neighborhood.get(pos.chunk());
        if (published.contains(pos) || jobs.containsKey(pos) || sectionBatches.containsKey(pos)
                || !chunk.getSection(chunk.getSectionIndexFromSectionY(pos.y())).hasOnlyAir()
                || (voxelLighting && SectionVoxels.hasAirLight(pos, level))) {
            waterGrid.sectionChanged(pos, 0);
            dirty.add(pos);
            CompileJob running = jobs.get(pos);
            boolean nearEdit = fromEdit && columnDistance(pos) <= 4 && Math.abs(pos.y() - focus.y()) <= 2;
            if (EARLY_EDITS && nearEdit && fromBlock) {
                blockDirty.add(pos);
                if (running != null && (running.urgent ? priorityWorker : worker).remove(running.task)) {
                    running.task.cancel(false);
                    jobs.remove(pos);
                    running.record("editCompileObsolete");
                }
            }
            if ((running != null && running.urgent) ||
                    nearEdit) {
                urgentDirty.add(pos);
                if (TRACE) {
                    editTimes.putIfAbsent(pos, System.nanoTime());
                }
            }
            if (capture != null && (action != 0 || nearEdit)) {
                EditSample previous = timedEdits.get(pos);
                if (action != 0 || previous == null) {
                    EditSample sample = new EditSample(capture, streamScene, capture.nextId(), capture.stamp());
                    timedEdits.put(pos, sample);
                    if (previous != null) previous.event("editSuperseded", sample.id, 0);
                    capture.eventAt(sample.stamp.counter(), action != 0 ? "editDirty" : "lightDirty",
                            streamScene, sample.id, pos.asLong(), 0);
                    if (action != 0) capture.event("editMember", streamScene, action, sample.id, 0);
                } else {
                    previous.event("editLightMerged", 0, 0);
                }
            }
            return true;
        }
        return false;
    }

    void tick(LocalTransport.Connection connection, int scene, SectionPos player, Vec3 eye, int radius) {
        streamPeer = connection;
        voxelLighting = connection.controlShm.supports(ControlSharedMemory.CAP_VOXEL_LIGHTING);
        streamScene = scene;
        ChunkPos center = player.chunk();
        ChunkPos nextLead = PREDICT && notifiedReady ? NearColumnWindow.predict(center, lastEye, eye, radius) : center;
        lastEye = eye;
        if (atlas != null) {
            if (!atlasSent) {
                atlasSent = atlas.flush(connection, scene);
            }
            if (!atlasSent) {
                return;
            }
            if (!connection.terrainDrained()) {
                return;
            }
            if (clipmapBlockTextures != null) {
                if (!connection.sendTerrain(clipmapBlockTextures)) {
                    return;
                }
                clipmapBlockTextures = null;
            }
            heightTransfer = atlas.takeHeightTransfer(scene, connection.controlShm.peerCapabilities());
            closeAtlas();
        }
        ChunkPos previousCenter = focus == null ? null : focus.chunk();
        boolean moved = !center.equals(previousCenter);
        boolean turn = !nextLead.equals(lead);
        if (!player.equals(focus) || turn) {
            List<SectionPos> queued = new ArrayList<>(dirty);
            List<SectionPos> urgent = new ArrayList<>(urgentDirty);
            dirty.clear();
            urgentDirty.clear();
            focus = player;
            lead = nextLead;
            dirty.addAll(queued);
            urgentDirty.addAll(urgent);
        }
        if (moved || forceRescan || radius != trackedRadius || !replacements.isEmpty()) {
            if (forceRescan || radius != trackedRadius || previousCenter == null
                    || center.getChessboardDistance(previousCenter) > 1) clearPredictions();
            updateColumns(connection, center, radius, previousCenter);
            trackedRadius = radius;
        }
        if (!speculative.isEmpty()) reconcilePredictions(center, radius);
        if (!announceEdits(connection, scene)) {
            return;
        }
        collectJobs(connection, scene, true, WORKER_THREADS);
        collectJobs(connection, scene, false, BULK_WORKERS);
        if (!notifiedReady && tracked.contains(center)
                && jobs.keySet().stream().noneMatch(section -> section.chunk().equals(center))
                && (dirty.isEmpty() || !dirty.first().chunk().equals(center))) {
            notifiedReady = connection.sendTerrain(BridgeWire.frame(BridgeWire.SCENE_READY, 4).putInt(scene).flip());
        }
        // Height is never part of SCENE_READY, and does not compete with
        // dirty/urgent sections or queued baseline traffic.
        if (heightTransfer != null && connection.readyScene == scene && dirty.isEmpty() && jobs.isEmpty()) {
            if (heightTransfer.flush(scene, HeightTransfer.allowed(connection.controlShm.peerCapabilities()),
                    connection::terrainDrained, connection::sendOptionalTerrain)) heightTransfer = null;
        }
        boolean canPredict = notifiedReady && PREDICT && !lead.equals(center) && speculative.size() < PREFETCH_LIMIT;
        if ((notifiedReady && connection.readyScene != scene) || (dirty.isEmpty() && !canPredict)) {
            return;
        }

        RenderRegionCache regions = new RenderRegionCache();
        long stopAt = System.nanoTime() + 2_000_000;
        scheduleJobs(connection, scene, center, eye, regions, true, stopAt, false);
        scheduleJobs(connection, scene, center, eye, regions, false, stopAt, false);
        if (canPredict && dirty.isEmpty() && jobs.size() < BULK_WORKERS && System.nanoTime() < stopAt) {
            predictSections(connection, scene, center, eye, radius, regions, stopAt);
        }
    }

    private void reconcilePredictions(ChunkPos center, int radius) {
        var iterator = speculative.entrySet().iterator();
        while (iterator.hasNext()) {
            var e = iterator.next();
            SectionPos pos = e.getKey();
            ChunkPos column = pos.chunk();
            if (tracked.contains(column) && dirty.contains(pos) && !jobs.containsKey(pos)
                    && !urgentDirty.contains(pos) && !sectionBatches.containsKey(pos)) {
                jobs.put(pos, e.getValue());
                dirty.remove(pos);
                iterator.remove();
            } else if (tracked.contains(column) || center.equals(lead) || !neighborhood.containsKey(column)
                    || !McChunks.inView(McWorld.x(lead), McWorld.z(lead), radius, pos.x(), pos.z())) {
                cancel(e.getValue());
                iterator.remove();
            }
        }
    }

    // Only use idle bulk capacity. Do not advertise out-of-view columns to UE or
    // request world generation. The priority worker is reserved for actual edits.
    private void predictSections(LocalTransport.Connection connection, int scene, ChunkPos center, Vec3 eye,
                                 int radius, RenderRegionCache regions, long stopAt) {
        Set<ChunkPos> entering = new HashSet<>();
        window.addOutside(lead, center, radius, false, entering);
        var queue = new TreeSet<SectionPos>(this::compareSections);
        for (ChunkPos column : entering) {
            LevelChunk chunk = neighborhood.get(column);
            if (chunk == null || tracked.contains(column)) continue;
            for (int y = McWorld.minSection(level); y <= McWorld.maxSection(level); y++) {
                if (chunk.getSection(chunk.getSectionIndexFromSectionY(y)).hasOnlyAir()) continue;
                SectionPos pos = SectionPos.of(column, y);
                if (!speculative.containsKey(pos)) queue.add(pos);
            }
        }
        if (!queue.isEmpty() && System.nanoTime() < stopAt) {
            scheduleJobs(connection, scene, center, eye, regions, false, stopAt, false, queue);
        }
    }

    private boolean announceEdits(LocalTransport.Connection connection, int scene) {
        if (editedThisTick.isEmpty()) return true;
        if (connection.readyScene != scene) {
            editedThisTick.clear();
            return true;
        }
        if (!connection.canQueueSection(true)) return false;

        var groups = new HashSet<>(editedThisTick.values()).stream().filter(group -> group.sections.size() > 1).toList();
        var manifests = new ArrayList<ByteBuffer>(groups.size());
        long batch = nextEditBatch;
        for (EditGroup group : groups) {
            Map<ChunkPos, Long> columns = new HashMap<>();
            for (SectionPos section : group.sections) {
                long mask = 1L << (section.y() - McWorld.minSection(level));
                columns.merge(section.chunk(), mask, (a, b) -> a | b);
            }
            int bytes = BridgeWire.TERRAIN_EDIT_BATCH_HEADER_BYTES + columns.size() * BridgeWire.TERRAIN_EDIT_COLUMN_BYTES;
            ByteBuffer manifest = BridgeWire.frame(BridgeWire.TERRAIN_EDIT_BATCH, bytes)
                    .putInt(scene).putLong(++batch).putShort((short) columns.size());
            columns.forEach((column, mask) -> manifest.putInt(McWorld.x(column)).putInt(McWorld.z(column)).putLong(mask));
            manifests.add(manifest.flip());
        }
        if (!manifests.isEmpty() && !connection.sendTerrain(manifests)) return false;

        for (EditGroup group : groups) {
            long id = ++nextEditBatch;
            for (SectionPos section : group.sections) {
                sectionBatches.put(section, id);
                var sample = timedEdits.get(section);
                if (sample != null) sample.event("editGroupAnnounced", id, group.sections.size());
            }
            if (group.sections.stream().anyMatch(urgentDirty::contains)) urgentDirty.addAll(group.sections);
            if (TRACE) {
                LOGGER.info("Terrain edit batch announced scene={} batch={} sections={}", scene, id, group.sections.size());
            }
        }
        editedThisTick.clear();
        return true;
    }

    private void scheduleJobs(LocalTransport.Connection connection, int scene, ChunkPos center, Vec3 eye,
                              RenderRegionCache regions, boolean urgent, long stopAt, boolean early) {
        scheduleJobs(connection, scene, center, eye, regions, urgent, stopAt, early, null);
    }

    private void scheduleJobs(LocalTransport.Connection connection, int scene, ChunkPos center, Vec3 eye,
                              RenderRegionCache regions, boolean urgent, long stopAt, boolean early,
                              NavigableSet<SectionPos> predictionQueue) {
        if (!connection.canQueueSection(urgent)) {
            return;
        }
        // Queue several nearby sections for an edit within one tick, on the existing priority worker.
        int nearSlots = sectionBatches.isEmpty() ? 1 : WORKER_THREADS;
        int slots = urgent ? nearSlots : BULK_WORKERS;
        for (CompileJob job : jobs.values()) {
            if (job.urgent == urgent) {
                slots--;
            }
        }
        if (predictionQueue != null) {
            for (CompileJob job : speculative.values()) if (!job.task.isDone()) slots--;
            slots = Math.min(slots, Math.min(2, PREFETCH_LIMIT - speculative.size()));
        }
        if (slots <= 0) {
            return;
        }
        boolean coveredFaces = connection.controlShm.supports(ControlSharedMemory.CAP_COVERED_FACE_LIGHTS);
        boolean vegetationShading = connection.controlShm.supports(ControlSharedMemory.CAP_VEGETATION_SHADING);
        boolean materialLights = connection.controlShm.supports(ControlSharedMemory.CAP_MATERIAL_LIGHTS);
        boolean textureEmission = connection.controlShm.supports(ControlSharedMemory.CAP_TEXTURE_EMISSION);
        boolean lavaFaces = connection.controlShm.supports(ControlSharedMemory.CAP_LAVA);
        boolean glassFaces = connection.controlShm.supports(ControlSharedMemory.CAP_GLASS_FACES);
        boolean lavaFlow = lavaFaces && connection.controlShm.supports(ControlSharedMemory.CAP_LAVA_FLOW);
        var profiles = fluidProfiles;
        boolean voxels = voxelLighting;
        boolean fixtureFaces = connection.controlShm.supports(ControlSharedMemory.CAP_SMALL_EMITTER_FACES);
        boolean cullInnerLeaves = BridgeSettings.cullInnerLeavesEnabled();
        boolean innerFoliageFaces = cullInnerLeaves && connection.controlShm.supports(ControlSharedMemory.CAP_INNER_FOLIAGE_FACES);
        boolean mineralGlow = connection.controlShm.supports(ControlSharedMemory.CAP_MINERAL_GLOW);
        Iterator<SectionPos> candidates = (predictionQueue != null ? predictionQueue : urgent ? urgentDirty : dirty).iterator();
        while (slots > 0 && candidates.hasNext() && connection.canQueueSection(urgent)) {
            SectionPos next = candidates.next();
            if (!notifiedReady && !next.chunk().equals(center)) {
                break;
            }
            if ((!urgent && urgentDirty.contains(next)) || jobs.containsKey(next)) {
                continue;
            }
            if (early && (!blockDirty.contains(next) || sectionBatches.containsKey(next))) continue;
            LevelChunk chunk = neighborhood.get(next.chunk());
            EditSample sample = timedEdits.get(next);
            var chunkSection = chunk.getSection(chunk.getSectionIndexFromSectionY(next.y()));
            if (chunkSection.hasOnlyAir()) {
                if (predictionQueue != null) continue;
                var air = voxels ? SectionVoxels.captureAir(next, level) : null;
                var update = new SectionUpdate(SectionMeshEncoder.encode(next, Map.of(), null, air),
                        SectionCapture.lightFrame(scene, next, 0).flip(), SectionGlass.EMPTY);
                long token = publishSection(connection, scene, next, urgent, update);
                if (token == 0) {
                    break;
                }
                if (air != null) published.add(next);
                else published.remove(next);
            } else {
                RenderSectionRegion region = McTerrain.region(regions, level, next);
                McSectionCompiler source = compiler;
                var colors = emissionColors;
                var filters = !glassFilters.isEmpty() && chunkSection.maybeHas(glassFilters::contains)
                        ? glassFilters : GlassFilterMaterials.EMPTY;
                long attempt = sample == null ? 0 : sample.capture.nextId();
                long queuedAt = sample == null ? 0 : FrameStamp.counterNow();
                var task = new FutureTask<>(() -> {
                    if (sample != null) sample.event("editCompileStart", attempt, 0);
                    try {
                        return compile(source, scene, next, region, eye, colors, coveredFaces, vegetationShading,
                                materialLights, textureEmission, mineralGlow, fixtureFaces, cullInnerLeaves,
                                innerFoliageFaces, lavaFaces, lavaFlow, glassFaces, filters, voxels, profiles);
                    } finally {
                        if (sample != null) sample.event("editCompileEnd", attempt, 0);
                    }
                });
                try {
                    (urgent ? priorityWorker : worker).execute(task);
                } catch (RejectedExecutionException busy) {
                    // An old world can still be using a compiler; keep the latest dirty entry queued.
                    break;
                }
                if (predictionQueue != null) {
                    speculative.put(next, new CompileJob(task, false, null, 0));
                } else {
                    jobs.put(next, new CompileJob(task, urgent, sample, attempt));
                }
                if (sample != null) sample.capture.eventAt(queuedAt, early ? "editCompileEarly" : "editCompileQueue",
                        scene, sample.id, attempt, urgent ? urgentDirty.size() : dirty.size());
                slots--;
                if (TRACE && urgent) {
                    LOGGER.info("V27 terrain edit scheduled scene={} section={} dirty={} jobs={} sinceDirtyMs={}",
                            scene, next, dirty.size(), jobs.size(), elapsedEditMs(next));
                }
            }
            candidates.remove();
            blockDirty.remove(next);
            if (urgent) {
                dirty.remove(next);
            }
            if (early || System.nanoTime() >= stopAt) {
                break;
            }
        }
    }

    private void cancel(CompileJob job) {
        job.task.cancel(false);
        (job.urgent ? priorityWorker : worker).remove(job.task);
    }

    private LevelChunk lookup(ChunkPos pos) {
        return McChunks.loaded(level.getChunkSource(), pos);
    }

    private void updateColumns(LocalTransport.Connection connection, ChunkPos center, int radius, ChunkPos previousCenter) {
        Set<ChunkPos> changed = new HashSet<>(replacements);
        replacements.clear();
        int border = radius + 1;
        Set<ChunkPos> refresh = new HashSet<>();
        List<ChunkPos> dropped = new ArrayList<>();
        if (INCREMENTAL && previousCenter != null && radius == trackedRadius && !forceRescan
                && center.getChessboardDistance(previousCenter) <= 1) {
            Set<ChunkPos> touched = new HashSet<>(changed);
            window.difference(previousCenter, center, radius, touched);
            for (ChunkPos pos : touched) {
                boolean inBorder = pos.getChessboardDistance(center) <= border;
                LevelChunk chunk = inBorder ? lookup(pos) : null;
                LevelChunk previous = chunk == null ? neighborhood.remove(pos) : neighborhood.put(pos, chunk);
                if (inBorder && previous != chunk) changed.add(pos);
                if (chunk != null && McChunks.inView(McWorld.x(center), McWorld.z(center), radius, McWorld.x(pos), McWorld.z(pos))) {
                    if (tracked.add(pos)) refresh.add(pos);
                } else if (tracked.remove(pos)) {
                    dropped.add(pos);
                }
            }
        } else {
            Set<ChunkPos> nextTracked = new HashSet<>();
            neighborhood.keySet().removeIf(pos -> pos.getChessboardDistance(center) > border);
            for (int z = -border; z <= border; z++) {
                for (int x = -border; x <= border; x++) {
                    ChunkPos pos = new ChunkPos(McWorld.x(center) + x, McWorld.z(center) + z);
                    LevelChunk chunk = lookup(pos);
                    LevelChunk previous = chunk == null ? neighborhood.remove(pos) : neighborhood.put(pos, chunk);
                    if (chunk != previous) {
                        changed.add(pos);
                    }
                    if (chunk != null && McChunks.inView(McWorld.x(center), McWorld.z(center), radius, McWorld.x(pos), McWorld.z(pos))) {
                        nextTracked.add(pos);
                    }
                }
            }
            for (ChunkPos pos : tracked) if (!nextTracked.contains(pos)) dropped.add(pos);
            for (ChunkPos pos : nextTracked) if (!tracked.contains(pos)) refresh.add(pos);
            tracked.clear();
            tracked.addAll(nextTracked);
        }
        forceRescan = false;
        if (!dropped.isEmpty()) {
            // Large radius changes must fit into the same bounded send queue as mesh updates.
            ByteBuffer frame = BridgeWire.frame(BridgeWire.DROP_CHUNK, dropped.size() * 8);
            for (ChunkPos pos : dropped) {
                for (int y = McWorld.minSection(level); y <= McWorld.maxSection(level); y++) {
                    SectionPos section = SectionPos.of(pos, y);
                    CompileJob job = jobs.remove(section);
                    if (job != null) {
                        cancel(job);
                    }
                    dirty.remove(section);
                    urgentDirty.remove(section);
                    blockDirty.remove(section);
                    EditGroup edit = editedThisTick.remove(section);
                    if (edit != null) edit.sections.remove(section);
                    sectionBatches.remove(section);
                    editTimes.remove(section);
                    var sample = timedEdits.remove(section);
                    if (sample != null) sample.event("editUnload", 0, 0);
                    waterGrid.sectionChanged(section, 0);
                    published.remove(section);
                    publishedGlass.remove(section);
                }
                frame.putInt(McWorld.x(pos)).putInt(McWorld.z(pos));
            }
            connection.sendTerrain(frame.flip());
        }
        for (ChunkPos pos : changed) {
            invalidatePredictions(pos);
            for (int z = -1; z <= 1; z++) {
                for (int x = -1; x <= 1; x++) {
                    ChunkPos neighbor = new ChunkPos(McWorld.x(pos) + x, McWorld.z(pos) + z);
                    if (tracked.contains(neighbor)) {
                        refresh.add(neighbor);
                    }
                }
            }
        }
        for (ChunkPos pos : refresh) {
            for (int y = McWorld.minSection(level); y <= McWorld.maxSection(level); y++) {
                markDirty(SectionPos.of(pos, y), false, false, null, 0);
            }
        }
    }

    private long priorityDistance(SectionPos section) {
        long current = columnDistance(section);
        if (!PREDICT || (McWorld.x(lead) == focus.x() && McWorld.z(lead) == focus.z())) return current;
        // Reach the visible height band across several columns before spending
        // the entire tick on one vertical stack. Prediction starts after spawn.
        long x = section.x() - (long) McWorld.x(lead);
        long z = section.z() - (long) McWorld.z(lead);
        long y = section.y() - (long) focus.y();
        return 1 + current + 2 * (x * x + z * z) + 3 * y * y;
    }

    private int compareSections(SectionPos left, SectionPos right) {
        int distance = Long.compare(priorityDistance(left), priorityDistance(right));
        if (distance == 0) {
            distance = Integer.compare(Math.abs(left.y() - focus.y()), Math.abs(right.y() - focus.y()));
        }
        return distance != 0 ? distance : Long.compare(left.asLong(), right.asLong());
    }

    private long columnDistance(SectionPos section) {
        long x = section.x() - (long) focus.x();
        long z = section.z() - (long) focus.z();
        return x * x + z * z;
    }

    // Client thread between simulation ticks. Prepare at most one independent block edit.
    // Wait for the regular tick if any column or edit group still needs reconciliation.
    void publishReadyEdit(LocalTransport.Connection connection, int scene, ClientLevel currentLevel) {
        if (level != currentLevel || !notifiedReady || connection.readyScene != scene
                || connection != streamPeer || scene != streamScene
                || !replacements.isEmpty() || !editedThisTick.isEmpty()) return;
        if (!jobs.isEmpty()) collectJobs(connection, scene, true, 1);
        if (EARLY_EDITS && !blockDirty.isEmpty() && lastEye != null && connection.canQueueSection(true)) {
            scheduleJobs(connection, scene, focus.chunk(), lastEye, new RenderRegionCache(), true, System.nanoTime(), true);
        }
        // A tick alone can retire at most BULK_WORKERS sections every 50 ms.
        // Refill completed slots between ticks under a separate short deadline.
        // An accepted manifest in sectionBatches can belong to a far-away edit. The normal
        // publishSection path carries its batch ID until the send succeeds. Never cross
        // unannounced edits (checked above), column reconciliation or urgent work.
        if (!INCREMENTAL || !NearColumnWindow.canRefill(BULK_REFILL, forceRescan, !urgentDirty.isEmpty(),
                !sectionBatches.isEmpty()) || (jobs.isEmpty() && dirty.isEmpty())
                || !connection.canQueueSection(false)) return;
        WorldBridge.DebugStats stats = connection.debugStats;
        boolean congested = stats != null && stats.scene() == scene && stats.pendingSections() >= 128
                && System.nanoTime() - stats.receivedAt() < 1_000_000_000L;
        if (!congested) {
            long stopAt = System.nanoTime() + 500_000;
            int limit = BULK_WORKERS;
            collectJobs(connection, scene, false, limit);
            if (!dirty.isEmpty() && jobs.size() < limit && System.nanoTime() < stopAt) {
                scheduleJobs(connection, scene, focus.chunk(), lastEye, new RenderRegionCache(), false, stopAt, false);
            }
        }
    }

    private void collectJobs(LocalTransport.Connection connection, int scene, boolean urgent, int limit) {
        Iterator<Map.Entry<SectionPos, CompileJob>> it = jobs.entrySet().iterator();
        while (it.hasNext() && connection.canQueueSection(urgent)) {
            var entry = it.next();
            CompileJob job = entry.getValue();
            if (job.urgent != urgent || !job.task.isDone()) {
                continue;
            }
            SectionPos section = entry.getKey();
            if (job.task.isCancelled() || dirty.contains(section)) {
                job.record("editCompileObsolete");
                it.remove();
                continue;
            }
            try {
                SectionUpdate update = job.task.get();
                if (!job.collected) {
                    job.record("editCompileCollected");
                    job.collected = true;
                }
                long token = publishSection(connection, scene, section, urgent, update);
                if (token != 0) {
                    published.add(section);
                    it.remove();
                    if (--limit == 0) return;
                }
            } catch (ExecutionException e) {
                throw new IllegalStateException("Minecraft could not compile section " + section, e.getCause());
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IllegalStateException("Interrupted while collecting the compiled section", e);
            }
        }
    }

    private long elapsedEditMs(SectionPos pos) {
        return TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - editTimes.getOrDefault(pos, System.nanoTime()));
    }

    private long publishSection(LocalTransport.Connection connection, int scene, SectionPos section, boolean urgent,
                                SectionUpdate update) {
        byte[] previous = publishedGlass.get(section);
        byte[] digest = update.glass().digest();
        List<ByteBuffer> parts = List.of();
        if (!Arrays.equals(previous, digest)) {
            parts = digest == null ? List.of(SectionGlass.clear(scene, section)) : update.glass().parts();
        }
        long batch = sectionBatches.getOrDefault(section, 0L);
        EditSample sample = timingRequest != 0 && timingRequest == connection.timingRequest ? timedEdits.get(section) : null;
        if (sample != null && !sample.publishing) {
            sample.event("editPublishBegin", batch, 0);
            sample.publishing = true;
        }
        int payload = 0;
        if (TIME_SECTIONS) {
            payload = update.mesh().remaining() + (update.lights() == null ? 0 : update.lights().remaining());
            for (var part : parts) payload += part.remaining();
        }
        long token = connection.sendSection(scene, urgent, batch, update.mesh(), update.lights(), parts,
                sample == null ? null : sample.stamp);
        if (token != 0) {
            if (TIME_SECTIONS) LOGGER.info("Fluid upload bytes={} section={},{},{}", payload, section.x(), section.y(), section.z());
            sectionBatches.remove(section);
            if (sample != null) sample.event("editDescriptorQueued", token, urgent ? 1 : 0);
            timedEdits.remove(section);
            waterGrid.sectionChanged(section, token);
            tracePublication(scene, section, urgent, token, batch);
        }
        if (token != 0 && !parts.isEmpty()) {
            if (TRACE) {
                LOGGER.info("SectionGlass scene={} section={} parts={} boxes={} token={}",
                        scene, section, parts.size(), update.glass().boxCount(), token);
            }
            if (digest == null) {
                publishedGlass.remove(section);
            } else {
                publishedGlass.put(section, digest);
            }
        }
        return token;
    }

    private void tracePublication(int scene, SectionPos section, boolean urgent, long token, long batch) {
        if (TRACE && (urgent || batch != 0)) {
            LOGGER.info("V27 terrain edit published scene={} token={} section={} dirty={} jobs={} sinceDirtyMs={} publishedEpochMs={} batch={}",
                    scene, token, section, dirty.size(), jobs.size(), elapsedEditMs(section), System.currentTimeMillis(), batch);
            editTimes.remove(section);
        }
    }

    private SectionUpdate compile(McSectionCompiler source, int scene, SectionPos section, RenderSectionRegion region,
                                  Vec3 eye, Map<Identifier, TerrainEmission.Color> emissionColors,
                                  boolean coveredFaces, boolean vegetationShading, boolean materialLights,
                                  boolean textureEmission, boolean mineralGlow, boolean fixtureFaces,
                                  boolean cullInnerLeaves, boolean innerFoliageFaces, boolean lavaFaces,
                                  boolean lavaFlow, boolean glassFaces, GlassFilterMaterials filters, boolean voxels, FluidProfiles profiles) {
        long allocated = ALLOCATIONS == null ? 0L : ALLOCATIONS.getCurrentThreadAllocatedBytes();
        long started = TIME_SECTIONS ? System.nanoTime() : 0L;
        SectionCapture capture = SectionCapture.begin(emissionColors, vegetationShading, materialLights,
                textureEmission, mineralGlow, fixtureFaces, cullInnerLeaves, innerFoliageFaces);
        capture.lavaFaces = lavaFaces;
        capture.exportLavaFlow = lavaFlow;
        capture.exportGlassFaces = glassFaces;
        capture.profiles = profiles;
        capture.water().profiles = profiles;
        try {
            var mesh = source.encode(section, region, eye, workerBuffers.get(), capture, voxels ? filters : null);
            var glass = filters.isEmpty() ? SectionGlass.EMPTY : SectionGlass.capture(scene, section, region, filters);
            int meshBytes = mesh.remaining() - 5;
            var update = new SectionUpdate(mesh, capture.encodeLights(scene, section, coveredFaces,
                    TerrainSharedMemory.MAX_BODY_BYTES - meshBytes), glass);
            if (TIME_SECTIONS) {
                long elapsed = System.nanoTime() - started;
                long delta = ALLOCATIONS == null ? -1 : ALLOCATIONS.getCurrentThreadAllocatedBytes() - allocated;
                LOGGER.info("Fluid timing ns={} bytes={} section={},{},{} voxels={} allocated={}",
                        elapsed, meshBytes, section.x(), section.y(), section.z(), voxels, delta);
            }
            return update;
        } finally {
            SectionCapture.end();
        }
    }

    private static final class CompileJob {
        final FutureTask<SectionUpdate> task;
        final boolean urgent;
        final EditSample sample;
        final long attempt;
        boolean collected;

        CompileJob(FutureTask<SectionUpdate> task, boolean urgent, EditSample sample, long attempt) {
            this.task = task;
            this.urgent = urgent;
            this.sample = sample;
            this.attempt = attempt;
        }

        void record(String stage) {
            if (sample != null) sample.event(stage, attempt, 0);
        }
    }

    private static final class EditSample {
        final BridgeLatencyCapture.Session capture;
        final int scene;
        final long id;
        final FrameStamp stamp;
        boolean publishing;

        EditSample(BridgeLatencyCapture.Session capture, int scene, long id, FrameStamp stamp) {
            this.capture = capture;
            this.scene = scene;
            this.id = id;
            this.stamp = stamp;
        }

        void event(String stage, long detail, int value) { capture.event(stage, scene, id, detail, value); }
    }

    private static final class EditGroup {
        final Set<SectionPos> sections = new HashSet<>();
    }

    private record SectionUpdate(ByteBuffer mesh, ByteBuffer lights, SectionGlass.Snapshot glass) {}
}
