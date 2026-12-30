package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import org.slf4j.Logger;

import java.util.Map;
import java.util.concurrent.locks.LockSupport;

final class ExternalLodStream {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final long PROBE_NS = 250_000_000L;
    private static final long STATS_NS = 100_000_000L;
    private static final long IDLE_NS = 4_000_000L;
    private static final long CAMERA_SAMPLE_NS = 50_000_000L;
    private static final long CAMERA_HEARTBEAT_NS = 500_000_000L;

    private final LocalTransport.Connection connection;
    private final long nonce;
    private final Thread worker;
    private volatile ExternalLodProvider.View desired;
    private volatile VoxyLodProjection.Camera voxyCamera;
    private volatile boolean closing;
    private volatile int appliedScene;
    private volatile int appliedSource;
    private record Report(Status status, ExternalLodProvider.View view) {}
    private volatile Report report = new Report(Status.EMPTY, null);

    private VoxyLodProvider.Api voxy;
    private DhLodAccess dh;
    private ExternalLodProvider provider;
    private ExternalLodProvider.View current;
    private ExternalLodRing ring;
    private ExternalLodEncoder encoder;
    private String reason = "waiting-for-world";
    private String voxyState = "waiting-for-world";
    private String dhState = "waiting-for-world";
    private boolean voxyFailed;
    private boolean dhFailed;
    private int epoch;
    private int appliedEpoch;
    private int configuredSource;
    private boolean needsConfigure;
    private long nextProbe;
    private long nextViewSignal;
    private long nextCameraSample;
    private long lastCameraPublication;
    private long nextStats;
    private long epochStarted;
    private long firstPageNs;
    private long firstCommitNs;

    ExternalLodStream(LocalTransport.Connection connection, long nonce) {
        this.connection = connection;
        this.nonce = nonce;
        worker = BridgeThreads.daemon("VoxGlint external LOD", this::run);
    }

    void start() { worker.start(); }

    void update(ClientLevel level, int scene, BlockPos pos, int near, FarTerrainSettings settings, int resources,
                int strictMaxVoxel) {
        var selected = settings.enabled() ? settings.source() : FarTerrainSettings.Source.BUILTIN;
        var old = desired;
        int x = pos.getX();
        int z = pos.getZ();
        if (old != null && old.level() == level && old.scene() == scene && old.selected() == selected
                && old.near() == near && old.radius() == settings.radius() && old.resources() == resources
                && old.strictMaxVoxel() == strictMaxVoxel
                && (old.x() >> 4) == (x >> 4) && (old.z() >> 4) == (z >> 4)) {
            long now = System.nanoTime();
            if (now >= nextViewSignal) {
                // Publish any upstream level initialization done after the first tick in this chunk.
                desired = old;
                nextViewSignal = now + PROBE_NS;
            }
            return;
        }
        desired = new ExternalLodProvider.View(level, scene, McWorld.id(level.dimension()).toString(),
                McWorld.minY(level), level.getHeight(), x, z, near, settings.radius(), selected, resources, strictMaxVoxel);
        LockSupport.unpark(worker);
    }

    void suspend() {
        desired = null;
        voxyCamera = null;
        appliedScene = 0;
        LockSupport.unpark(worker);
    }

    void captureVoxyCamera(int scene, int teleport, int viewport, int width, int height,
                           double x, double y, double z, float fx, float fy, float fz, float ux, float uy, float uz,
                           float scaleX, float scaleY, float offsetX, float offsetY) {
        var wanted = desired;
        if (wanted == null || wanted.scene() != scene || wanted.selected() == FarTerrainSettings.Source.BUILTIN
                || wanted.selected() == FarTerrainSettings.Source.DH || !ExternalLodHooks.installed(ExternalLodEncoder.VOXY)) return;
        if (width <= 0 || height <= 0 || !Float.isFinite(scaleX) || !Float.isFinite(scaleY)
                || !Float.isFinite(offsetX) || !Float.isFinite(offsetY)) return;
        var previous = voxyCamera;
        long now = System.nanoTime();
        if (previous != null && previous.scene() == scene && previous.teleport() == teleport
                && previous.viewport() == viewport && previous.width() == width && previous.height() == height
                && now < nextCameraSample) return;
        nextCameraSample = now + CAMERA_SAMPLE_NS;
        var next = new VoxyLodProjection.Camera(scene, teleport, viewport, width, height, x, y, z, fx, fy, fz,
                ux, uy, uz, scaleX, scaleY, offsetX, offsetY);
        if (now - lastCameraPublication < CAMERA_HEARTBEAT_NS && next.sameView(previous)) return;
        lastCameraPublication = now;
        voxyCamera = next;
        LockSupport.unpark(worker);
    }

    void stop() {
        closing = true;
        suspend();
    }

    boolean ownsScene(int scene) {
        return scene != 0 && appliedScene == scene && appliedSource != ExternalLodEncoder.BUILTIN && !closing;
    }

    boolean pausesBuiltinPrefetch(int scene) {
        var view = desired;
        return view != null && pausesBuiltinPrefetch(ownsScene(scene), view.selected(), report.status.source());
    }

    static boolean pausesBuiltinPrefetch(boolean ownsScene, FarTerrainSettings.Source selection, int configuredSource) {
        // UE can keep the old external geometry visible while the built-in layout warms up.
        return ownsScene && selection != FarTerrainSettings.Source.BUILTIN && configuredSource != ExternalLodEncoder.BUILTIN;
    }

    Status snapshot() {
        var latest = report;
        var wanted = desired;
        // An old worker sample may still be visible just after a world, provider or radius change.
        if (latest.view != null && (closing || wanted == null || connection.readyScene != wanted.scene()
                || !wanted.sameConfiguration(latest.view, latest.status.source()))) return Status.EMPTY;
        return latest.status;
    }

    private void run() {
        try {
            while (!closing && connection.externalLodOpen()) {
                var next = desired;
                long now = System.nanoTime();
                if (next == null || connection.readyScene != next.scene()) {
                    if (current != null) {
                        closeProvider();
                        current = null;
                        needsConfigure = false;
                        reason = "waiting-for-world";
                    }
                    voxyState = dhState = "waiting-for-world";
                    appliedScene = 0;
                    appliedSource = ExternalLodEncoder.BUILTIN;
                    configuredSource = ExternalLodEncoder.BUILTIN;
                    firstPageNs = firstCommitNs = 0;
                    sample(now, 0);
                    LockSupport.parkNanos(PROBE_NS);
                    continue;
                }
                boolean changed = !next.sameConfiguration(current, configuredSource);
                if (changed || now >= nextProbe) {
                    select(next, changed);
                    nextProbe = now + PROBE_NS;
                } else if (current != next && provider != null) {
                    provider.move(next);
                }
                current = next;
                long ack = ring == null ? 0 : ring.viewerStatus();
                syncOwner(ack);
                sample(now, ack);
                if (!advance(next)) LockSupport.parkNanos(provider == null ? PROBE_NS : IDLE_NS);
            }
        } catch (Exception | LinkageError failure) {
            reason = "stream-error: " + failure.getClass().getSimpleName();
            LOGGER.error("VoxGlint external LOD transport stopped", failure);
        } catch (Throwable failure) {
            if (failure instanceof Error error) throw error;
            reason = "stream-error: " + failure.getClass().getSimpleName();
            LOGGER.error("VoxGlint external LOD transport stopped", failure);
        } finally {
            appliedScene = 0;
            appliedSource = ExternalLodEncoder.BUILTIN;
            nextStats = 0;
            sample(System.nanoTime(), 0);
            closeProvider();
            if (ring != null) ring.close();
        }
    }

    private void select(ExternalLodProvider.View next, boolean changed) throws Throwable {
        ExternalLodProvider candidate = null;
        if (!voxyFailed) voxyState = "not-requested";
        if (!dhFailed) dhState = "not-requested";
        if (next.selected() == FarTerrainSettings.Source.BUILTIN) {
            reason = "built-in-selected";
        } else {
            if (next.selected() != FarTerrainSettings.Source.DH) {
                candidate = selectVoxy(next, changed);
            }
            if (candidate == null && next.selected() != FarTerrainSettings.Source.VOXY) {
                candidate = selectDh(next, changed);
            } else if (candidate != null && next.selected() == FarTerrainSettings.Source.AUTO && !dhFailed) {
                dhState = "lower-auto-priority";
            }
        }
        int source = candidate == null ? ExternalLodEncoder.BUILTIN : candidate.source();
        if (source != ExternalLodEncoder.BUILTIN && ring == null) {
            var opened = new ExternalLodRing(nonce);
            if (!connection.sendControl(opened.registration())) {
                opened.close();
                if (candidate != provider) candidate.close();
                return;
            }
            ring = opened;
            encoder = new ExternalLodEncoder(connection.controlShm.peerCapabilities());
        }
        if (changed || provider != candidate) {
            if (candidate != provider) closeProvider();
            provider = candidate;
            if (provider instanceof VoxyLodProvider activeVoxy) activeVoxy.activateModels();
            if (ring != null) {
                if (++epoch == 0) throw new IllegalStateException("VoxGlint external LOD epoch overflow");
                encoder.beginEpoch(next.scene(), epoch, source,
                        provider instanceof VoxyLodProvider activeVoxy && activeVoxy.modelCatalog() != null);
                configuredSource = source;
                needsConfigure = true;
                epochStarted = System.nanoTime();
                firstPageNs = 0;
                firstCommitNs = 0;
                LOGGER.info("VoxGlint external LOD scene {} epoch {} provider {} ({})",
                        Integer.toUnsignedString(next.scene()), Integer.toUnsignedString(epoch), sourceName(source), reason);
            }
        }
        if (provider != null) provider.move(next);
    }

    private ExternalLodProvider selectVoxy(ExternalLodProvider.View next, boolean changed) throws Throwable {
        if (!ExternalLodHooks.installed(ExternalLodEncoder.VOXY) || voxyFailed) {
            reason = voxyState = voxyFailed ? "voxy-session-binding-failed" : "voxy-not-installed-or-version-mismatch";
            return null;
        }
        try {
            if (voxy == null) voxy = new VoxyLodProvider.Api();
            if (!ExternalLodHooks.hooked(ExternalLodEncoder.VOXY)) {
                reason = voxyState = "voxy-hooks-unavailable";
                return null;
            }
            var world = VoxyLodProvider.find(voxy, next);
            if (world == null) {
                reason = voxyState = "voxy-world-unavailable";
                return null;
            }
            VoxyModelSnapshots.Catalog models = null;
            boolean wantsModels = ExternalLodEncoder.supportsVoxyModels(connection.controlShm.peerCapabilities());
            if (wantsModels) {
                Object mapper = (Object) voxy.mapper.invokeExact(world.engine());
                models = VoxyModelSnapshots.current(mapper);
                if (models != null && !models.canRequest()) models = null;
            }
            reason = voxyState = models != null ? "voxy-native-models-ready"
                    : wantsModels ? "voxy-model-factory-unavailable" : "voxy-active";
            if (!changed && provider instanceof VoxyLodProvider activeVoxy && provider.identity() == world.engine()) {
                if (activeVoxy.modelCatalog() == models) return provider;
                if (models == null) {
                    reason = voxyState = "voxy-model-factory-reloading";
                    return provider;
                }
            }
            return new VoxyLodProvider(voxy, world, next, () -> obsolete(next, ExternalLodEncoder.VOXY), models);
        } catch (Exception | LinkageError failure) {
            voxyFailed = true;
            reason = voxyState = "voxy-binding-failed";
            LOGGER.error("VoxGlint could not bind the supported Voxy world", failure);
            return null;
        }
    }

    private ExternalLodProvider selectDh(ExternalLodProvider.View next, boolean changed) throws Throwable {
        if (!ExternalLodHooks.installed(ExternalLodEncoder.DH) || dhFailed) {
            reason = dhState = dhFailed ? "dh-session-binding-failed" : "dh-not-installed-or-version-mismatch";
            return null;
        }
        try {
            if (dh == null) dh = new DhLodAccess();
            if (!ExternalLodHooks.hooked(ExternalLodEncoder.DH)) {
                reason = dhState = "dh-hooks-unavailable";
                return null;
            }
            Object world = DhLodProvider.find(dh, next);
            if (world == null) {
                reason = dhState = "dh-world-unavailable";
                return null;
            }
            reason = dhState = "dh-active";
            if (!changed && provider != null && provider.identity() == world) return provider;
            return new DhLodProvider(dh, world, next, () -> obsolete(next, ExternalLodEncoder.DH));
        } catch (Exception | LinkageError failure) {
            dhFailed = true;
            reason = dhState = "dh-binding-failed";
            LOGGER.error("VoxGlint could not bind the supported DH world", failure);
            return null;
        }
    }

    private boolean obsolete(ExternalLodProvider.View established, int source) {
        var wanted = desired;
        return closing || wanted == null || !wanted.sameConfiguration(established, source) || !connection.externalLodOpen();
    }

    private boolean advance(ExternalLodProvider.View view) throws Throwable {
        if (ring == null || obsolete(view, configuredSource)) return false;
        if ((ring.viewerStatus() & ExternalLodRing.STREAM_ERROR) != 0) {
            throw new IllegalStateException("Viewer rejected the external LOD stream");
        }
        if (provider instanceof VoxyLodProvider activeVoxy && !activeVoxy.modelCatalogCurrent()) return false;
        if (needsConfigure) {
            if (!encoder.configure(ring, view.dimension(), view.minY(), view.height(), view.radius())) return false;
            needsConfigure = false;
        }
        if (provider == null) return false;
        try {
            if (provider instanceof VoxyLodProvider activeVoxy) activeVoxy.camera(voxyCamera);
            if (encoder.pendingPage() && provider.obsolete()) {
                encoder.discardPage();
                provider.finish(false);
            }
            if (!encoder.pendingPage()) {
                if (ring.claim() == null) return false;
                if (provider instanceof VoxyLodProvider activeVoxy) activeVoxy.admission(ring, epoch);
                if (!provider.prepare(encoder)) return false;
                if (provider instanceof VoxyLodProvider activeVoxy) activeVoxy.camera(voxyCamera);
            }
        } catch (Exception | LinkageError failure) {
            int source = provider.source();
            LOGGER.error("VoxGlint lost its {} world source", sourceName(source), failure);
            if (source == ExternalLodEncoder.VOXY) voxyFailed = true;
            else dhFailed = true;
            closeProvider();
            select(view, true);
            return false;
        }
        if (obsolete(view, configuredSource) || provider.obsolete()) {
            encoder.discardPage();
            provider.finish(false);
            return false;
        }
        if (provider instanceof VoxyLodProvider activeVoxy && !activeVoxy.publishModels(encoder, ring)) return false;
        if (!encoder.publishPage(ring)) return false;
        if (firstPageNs == 0) firstPageNs = System.nanoTime() - epochStarted;
        provider.finish(true);
        return true;
    }

    private void syncOwner(long ack) {
        int acceptedEpoch = (int) (ack >>> 32);
        int source = appliedSource(ack);
        if (source == ExternalLodEncoder.BUILTIN) {
            appliedScene = 0;
            appliedSource = ExternalLodEncoder.BUILTIN;
        } else if (acceptedEpoch == epoch && !needsConfigure) {
            if (firstCommitNs == 0) firstCommitNs = System.nanoTime() - epochStarted;
            appliedEpoch = acceptedEpoch;
            appliedSource = source;
            appliedScene = current.scene();
        } else if (acceptedEpoch != appliedEpoch) {
            appliedScene = 0;
            appliedSource = ExternalLodEncoder.BUILTIN;
        }
    }

    private void sample(long now, long ack) {
        boolean pressure = !needsConfigure && provider != null && current != null
                && memoryPressure(ack, epoch, configuredSource);
        if (now < nextStats && pressure == report.status.memoryPressure && epoch == report.status.epoch) return;
        nextStats = now + STATS_NS;
        var status = new Status(configuredSource, appliedSource, epoch, appliedScene, reason, voxyState, dhState, pressure,
                ring == null ? 0 : ring.published(), ring == null ? 0 : ring.consumed(),
                ring == null ? 0 : ring.bytes(), ring == null ? 0 : ring.fullPolls(),
                encoder == null ? 0 : encoder.columns(), encoder == null ? 0 : encoder.uncovered(),
                provider == null ? 0 : provider.dbReads(), provider == null ? 0 : provider.activeReads(),
                provider == null ? 0 : provider.dirtyReads(),
                provider == null ? 0 : provider.missing(), provider == null ? 0 : provider.rejected(),
                provider == null ? 0 : provider.retries(), provider == null ? 0 : provider.droppedNotifications(),
                provider == null ? 0 : provider.remoteRequests(), firstPageNs, firstCommitNs,
                 provider instanceof VoxyLodProvider activeVoxy ? activeVoxy.selectionStats() : VoxyLodProvider.SelectionStats.EMPTY,
                 provider instanceof DhLodProvider activeDh ? activeDh.readStats() : DhLodProvider.ReadStats.EMPTY);
        report = new Report(status, current);
    }

    private void closeProvider() {
        if (provider == null) return;
        provider.close();
        provider = null;
    }

    static int appliedSource(long status) {
        if ((status & (ExternalLodRing.MAPPED | ExternalLodRing.STREAM_ERROR)) != ExternalLodRing.MAPPED) {
            return ExternalLodEncoder.BUILTIN;
        }
        long applied = status & (ExternalLodRing.VOXY_APPLIED | ExternalLodRing.DH_APPLIED);
        if (applied == ExternalLodRing.VOXY_APPLIED) return ExternalLodEncoder.VOXY;
        if (applied == ExternalLodRing.DH_APPLIED) return ExternalLodEncoder.DH;
        return ExternalLodEncoder.BUILTIN;
    }

    static boolean memoryPressure(long ack, int epoch, int source) {
        long required = ExternalLodRing.MAPPED | ExternalLodRing.MEMORY_PRESSURE;
        if (epoch == 0 || (int) (ack >>> 32) != epoch || (ack & (required | ExternalLodRing.STREAM_ERROR)) != required
                || (source != ExternalLodEncoder.VOXY && source != ExternalLodEncoder.DH)) return false;
        // A blocked first layout may have a tagged epoch without an ownership bit.
        long owner = ack & (ExternalLodRing.VOXY_APPLIED | ExternalLodRing.DH_APPLIED);
        return owner == 0 || appliedSource(ack) == source;
    }

    static boolean wantsStream(FarTerrainSettings settings) {
        if (!settings.enabled()) return false;
        return switch (settings.source()) {
            case BUILTIN -> false;
            case VOXY -> ExternalLodHooks.installed(ExternalLodEncoder.VOXY);
            case DH -> ExternalLodHooks.installed(ExternalLodEncoder.DH);
            case AUTO -> ExternalLodHooks.installed(ExternalLodEncoder.VOXY) || ExternalLodHooks.installed(ExternalLodEncoder.DH);
        };
    }

    static String optionNotice(FarTerrainSettings.Source source, boolean chinese) {
        if (source == FarTerrainSettings.Source.BUILTIN) return null;
        var snapshot = WorldBridge.INSTANCE.externalLodStatus();
        String warning = pressureNotice(source, snapshot.source, snapshot.memoryPressure, chinese);
        if (warning != null) return warning;
        int id = switch (source) {
            case VOXY -> ExternalLodEncoder.VOXY;
            case DH -> ExternalLodEncoder.DH;
            default -> ExternalLodEncoder.BUILTIN;
        };
        if (id == ExternalLodEncoder.BUILTIN) return null;
        String name = sourceName(id);
        if (!ExternalLodHooks.installed(id)) {
            String version = id == ExternalLodEncoder.VOXY ? ExternalLodHooks.Installed.VOXY : ExternalLodHooks.Installed.DH;
            if (version.isEmpty()) return chinese ? name + " 未安装。使用内置远景。" : name + " is absent. Using built-in terrain.";
            return chinese ? name + " " + version + " 构建未适配。使用内置远景。"
                    : name + " " + version + " is unsupported. Using built-in terrain.";
        }
        if (snapshot.source != id && snapshot != Status.EMPTY) {
            String reason = id == ExternalLodEncoder.VOXY ? snapshot.voxyState : snapshot.dhState;
            return chinese ? "未选用 " + name + "，详见 /voxglint status（" + reason + "）。"
                    : name + " was not selected. See /voxglint status (" + reason + ").";
        }
        return null;
    }

    static String pressureNotice(FarTerrainSettings.Source selected, int source, boolean pressure, boolean chinese) {
        if (!pressure || selected == FarTerrainSettings.Source.BUILTIN
                || (source != ExternalLodEncoder.VOXY && source != ExternalLodEncoder.DH)
                || (selected == FarTerrainSettings.Source.VOXY && source != ExternalLodEncoder.VOXY)
                || (selected == FarTerrainSettings.Source.DH && source != ExternalLodEncoder.DH)) return null;
        return chinese ? sourceName(source) + " 远景达到内存或显存预算，部分区域可能未显示。建议减小远景半径。"
                : sourceName(source) + " reached its memory or VRAM budget. Some terrain may be missing. Reduce the far terrain radius.";
    }

    private static String sourceName(int source) {
        return switch (source) {
            case ExternalLodEncoder.VOXY -> "Voxy";
            case ExternalLodEncoder.DH -> "Distant Horizons";
            default -> "built-in";
        };
    }

    record Status(int source, int applied, int epoch, int scene, String reason, String voxyState, String dhState,
                  boolean memoryPressure, long published, long consumed,
                  long bytes, long backpressure, long columns, long uncovered, long dbReads, long activeReads,
                  long dirtyReads, long missing, long rejected, long retries, long dropped, long remoteRequests,
                  long firstPageNs, long firstCommitNs, VoxyLodProvider.SelectionStats voxySelection,
                  DhLodProvider.ReadStats dhReads) {
        static final Status EMPTY = new Status(0, 0, 0, 0, "inactive", "inactive", "inactive", false,
                 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                 VoxyLodProvider.SelectionStats.EMPTY, DhLodProvider.ReadStats.EMPTY);

        Map<String, Object> asMap() {
            return JsonWriter.object("source", sourceName(source), "applied", sourceName(applied), "epoch", epoch,
                    "scene", scene, "reason", reason, "memoryPressure", memoryPressure,
                    "voxyState", voxyState, "dhState", dhState,
                    "memoryAdvice", pressureNotice(FarTerrainSettings.Source.AUTO, source, memoryPressure, false),
                    "voxyVersion", ExternalLodHooks.Installed.VOXY,
                    "dhVersion", ExternalLodHooks.Installed.DH, "published", published, "consumed", consumed,
                    "bytes", bytes, "backpressure", backpressure, "encodedColumns", columns,
                    "uncoveredColumns", uncovered, "dbReads", dbReads, "activeReads", activeReads,
                    "dirtyReads", dirtyReads, "missing", missing,
                    "rejected", rejected, "snapshotRetries", retries, "dirtyOverflow", dropped, "remoteRequests", remoteRequests,
                    "firstPageMs", firstPageNs / 1_000_000.0, "firstCommitMs", firstCommitNs / 1_000_000.0,
                     "voxySelection", voxySelection.asMap(), "dhReads", dhReads.asMap(),
                    "nativeSuppressed", ExternalLodHooks.renderOwned(), "voxyDrawsSkipped", ExternalLodHooks.suppressedVoxy(),
                    "dhDrawsSkipped", ExternalLodHooks.suppressedDh());
        }
    }
}
