package dev.minecraftue.bridge;

import net.fabricmc.loader.api.FabricLoader;
import net.fabricmc.loader.api.metadata.CustomValue;
import dev.minecraftue.bridge.diag.JsonWriter;

import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.util.Map;

/** Interface shared by optional, version-gated injections and the bridge. */
public final class ExternalLodHooks {
    public static final int VOXY_SECTION = 1;
    public static final int VOXY_WRITER = 2;
    public static final int VOXY_ENGINE = 4;
    public static final int VOXY_DRAW = 8;
    public static final int DH_DRAW = 16;
    private static final int VOXY_INGEST = 32;
    private static final int VOXY_MODEL_FACTORY = 64;
    private static final int VOXY_MODEL_BAKERY = 128;
    private static final int VOXY_MODEL_RENDER = 256;
    private static final int VOXY_MODELS = VOXY_MODEL_FACTORY | VOXY_MODEL_BAKERY | VOXY_MODEL_RENDER;
    private static final int DH_RENDER_TASK = 512;
    private static final int VOXY_HOOKS = VOXY_SECTION | VOXY_WRITER | VOXY_ENGINE | VOXY_DRAW;
    private static final long WRITE_STAMP = 1L << 32;
    private static final Map<String, Integer> MIXINS = Map.of(
            "VoxySectionMixin", VOXY_SECTION,
            "VoxyUpdaterMixin", VOXY_WRITER,
            "VoxyEngineMixin", VOXY_ENGINE,
            "VoxyDrawMixin", VOXY_DRAW,
            "VoxyIngestMixin", VOXY_INGEST,
            "VoxyModelFactoryMixin", VOXY_MODEL_FACTORY,
            "VoxyModelBakeryMixin", VOXY_MODEL_BAKERY,
            "VoxyModelRenderMixin", VOXY_MODEL_RENDER,
            "DhDrawMixin", DH_DRAW,
            "DhRenderTaskMixin", DH_RENDER_TASK);
    private static final ThreadLocal<VoxyWrites> VOXY_WRITES = ThreadLocal.withInitial(VoxyWrites::new);
    private static volatile VoxyLodProvider voxySubscriber;
    private static volatile int installedHooks;
    private static volatile boolean renderOwned;
    private static volatile long suppressedVoxy;
    private static volatile long suppressedDh;

    private ExternalLodHooks() {}

    static final class Installed {
        static final String VOXY_VERSION = "0.2.19-beta";
        static final String VOXY_COMMIT = "02dfb1b7a91cddd02891a057cdd38478ea195c26";
        static final String DH_VERSION = "3.4.1";
        static final String VOXY = version("voxy");
        static final String DH = version("distanthorizons");
        static final String VOXY_ACTUAL_COMMIT = FabricLoader.getInstance().getModContainer("voxy")
                .map(container -> container.getMetadata().getCustomValue("commit"))
                .filter(commit -> commit.getType() == CustomValue.CvType.STRING).map(CustomValue::getAsString).orElse("");
        static final boolean VOXY_SUPPORTED = VOXY.equals(VOXY_VERSION) && VOXY_COMMIT.equals(VOXY_ACTUAL_COMMIT);
        static final boolean DH_SUPPORTED = DH.equals(DH_VERSION);

        private static String version(String mod) {
            return FabricLoader.getInstance().getModContainer(mod)
                    .map(container -> container.getMetadata().getVersion().getFriendlyString()).orElse("");
        }
    }

    public static boolean enabledMixin(String name) {
        return name.startsWith("Voxy") ? Installed.VOXY_SUPPORTED : Installed.DH_SUPPORTED;
    }

    public static synchronized void appliedMixin(String name) {
        Integer bit = MIXINS.get(name);
        if (bit != null) installedHooks |= bit;
    }

    static boolean installed(int source) {
        return source == ExternalLodEncoder.VOXY ? Installed.VOXY_SUPPORTED : Installed.DH_SUPPORTED;
    }

    static boolean hooked(int source) {
        int bits = source == ExternalLodEncoder.VOXY ? VOXY_HOOKS : DH_DRAW;
        return (installedHooks & bits) == bits;
    }

    static boolean voxyIngestHooked() {
        return (installedHooks & VOXY_INGEST) != 0;
    }

    static Map<String, Object> adaptationStatus(int source, ExternalLodStream.Status lod, Long peerCapabilities) {
        boolean voxy = source == ExternalLodEncoder.VOXY;
        int required = voxy ? VOXY_HOOKS : DH_DRAW;
        int optional = voxy ? VOXY_INGEST | VOXY_MODELS : DH_RENDER_TASK;
        int applied = installedHooks;
        String version = voxy ? Installed.VOXY : Installed.DH;
        String state = version.isEmpty() ? "not-installed" : !installed(source) ? "unsupported-version-or-build"
                : (applied & required) != required ? "required-hooks-not-observed"
                : peerCapabilities == null ? "waiting-for-peer"
                : (peerCapabilities & ControlSharedMemory.CAP_EXTERNAL_LOD_SHM) == 0 ? "peer-external-lod-unavailable"
                : voxy ? lod.voxyState() : lod.dhState();
        return JsonWriter.object("id", voxy ? "voxy" : "distanthorizons", "installedVersion", version,
                "supportedVersion", voxy ? Installed.VOXY_VERSION : Installed.DH_VERSION,
                "actualCommit", voxy ? Installed.VOXY_ACTUAL_COMMIT : null,
                "requiredCommit", voxy ? Installed.VOXY_COMMIT : null, "versionAccepted", installed(source),
                "requiredHooks", MIXINS.entrySet().stream().filter(e -> (e.getValue() & required) != 0)
                        .map(Map.Entry::getKey).sorted().toList(),
                "optionalHooks", MIXINS.entrySet().stream().filter(e -> (e.getValue() & optional) != 0)
                        .map(Map.Entry::getKey).sorted().toList(),
                "appliedHooks", MIXINS.entrySet().stream()
                        .filter(e -> (e.getValue() & applied & (required | optional)) != 0)
                        .map(Map.Entry::getKey).sorted().toList(),
                "peerExternalLod", peerCapabilities == null ? null : (peerCapabilities & ControlSharedMemory.CAP_EXTERNAL_LOD_SHM) != 0,
                "peerNativeModels", voxy && peerCapabilities != null && ExternalLodEncoder.supportsVoxyModels(peerCapabilities),
                "ingestHook", voxy ? (applied & VOXY_INGEST) != 0 : null, "state", state,
                "streamFailure", lod.reason().startsWith("stream-error:") ? lod.reason() : null,
                "selectedByProducer", lod.source() == source,
                "dataPublished", lod.source() == source && lod.firstPageNs() != 0,
                "acceptedByViewer", lod.applied() == source && lod.scene() != 0,
                "nativeDrawSuppressed", renderOwned && (applied & (voxy ? VOXY_DRAW : DH_DRAW)) != 0,
                "screenValidation", "unverified", "recovery", "built-in terrain or return to Minecraft");
    }

    static synchronized void subscribeVoxy(VoxyLodProvider provider) {
        voxySubscriber = provider;
    }

    static synchronized void unsubscribeVoxy(VoxyLodProvider provider) {
        if (voxySubscriber == provider) voxySubscriber = null;
    }

    public static void dirtyVoxy(Object engine, Object section) {
        if (!(section instanceof VoxySection tracked)) return;
        tracked.voxGlint$markPresent();
        VoxyLodProvider listener = voxySubscriber;
        if (listener != null && listener.identity() == engine) listener.dirty.add(tracked.voxGlint$key());
    }

    public static void nativeOwnership(boolean owned) {
        renderOwned = owned;
    }

    public static boolean skipVoxyDraw() {
        if (renderOwned) suppressedVoxy++;
        return renderOwned;
    }

    public static void drainVoxyUploads() {
        VoxyLodProvider.drainUploads();
    }

    public static boolean skipDhDraw() {
        if (renderOwned) suppressedDh++;
        return renderOwned;
    }

    static long suppressedVoxy() { return suppressedVoxy; }
    static long suppressedDh() { return suppressedDh; }
    static boolean renderOwned() { return renderOwned; }

    public interface VoxySection {
        long voxGlint$key();
        long voxGlint$stamp();
        void voxGlint$writeBegin();
        void voxGlint$writeEnd();
        boolean voxGlint$present();
        void voxGlint$markPresent();
    }

    public static VarHandle writeStamp(MethodHandles.Lookup lookup) {
        try {
            return lookup.findVarHandle(lookup.lookupClass(), "voxGlint$writeStamp", long.class);
        } catch (ReflectiveOperationException failure) {
            throw new ExceptionInInitializerError(failure);
        }
    }

    public static void startWrite(VarHandle stamp, Object section) {
        stamp.getAndAdd(section, WRITE_STAMP + 1);
    }

    public static void endWrite(VarHandle stamp, Object section) {
        stamp.getAndAdd(section, WRITE_STAMP - 1);
    }

    static boolean stable(long before, long after) {
        return (int) before == 0 && before == after;
    }

    public static void beginVoxyUpdate(Object engine) {
        VoxyWrites writes = VOXY_WRITES.get();
        if (writes.engine != null) throw new IllegalStateException("Nested Voxy updates");
        writes.engine = engine;
    }

    public static void endVoxyUpdate() {
        VoxyWrites writes = VOXY_WRITES.get();
        for (int i = 0; i < writes.count; i++) {
            writes.sections[i].voxGlint$writeEnd();
            writes.sections[i] = null;
        }
        writes.count = 0;
        writes.engine = null;
    }

    public static void voxyAcquired(Object engine, Object section) {
        VoxyWrites writes = VOXY_WRITES.get();
        if (writes.engine == engine && section instanceof VoxySection tracked) {
            tracked.voxGlint$writeBegin();
            writes.sections[writes.count++] = tracked;
        }
    }

    public static void voxyReleasing(VoxySection section) {
        VoxyWrites writes = VOXY_WRITES.get();
        for (int i = writes.count - 1; i >= 0; i--) {
            if (writes.sections[i] != section) continue;
            section.voxGlint$writeEnd();
            writes.sections[i] = writes.sections[--writes.count];
            writes.sections[writes.count] = null;
            return;
        }
    }

    private static final class VoxyWrites {
        private final VoxySection[] sections = new VoxySection[5];
        private Object engine;
        private int count;
    }
}
