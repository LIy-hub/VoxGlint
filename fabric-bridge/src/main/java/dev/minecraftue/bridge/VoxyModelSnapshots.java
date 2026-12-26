package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.ExternalLodProvider.Access;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.state.BlockState;
import org.slf4j.Logger;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

/** CPU model snapshots from the optional Voxy renderer, scoped to the factory that baked them. */
public final class VoxyModelSnapshots {
    static final int FACE_COUNT = 6;
    static final int TEXTURE_BYTES = FACE_COUNT * (16 * 16 + 8 * 8 + 4 * 4 + 2 * 2) * Integer.BYTES;
    static final int MODEL_BYTES = 64;
    private static final int MAX_NATIVE_REQUESTS = 8;
    private static final int UPLOADS_PER_FRAME = 2;
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final AtomicLong NEXT_GENERATION = new AtomicLong(1);
    private static final IdentityHashMap<Object, Catalog> ACTIVE = new IdentityHashMap<>();
    private static volatile UploadOwner uploadOwner;

    private VoxyModelSnapshots() {}

    public static Catalog attach(Object factory) {
        var vendor = Installed.VENDOR;
        if (vendor == null) return null;
        try {
            return register((Object) vendor.mapper.invokeExact(factory), vendor);
        } catch (Throwable failure) {
            report("could not attach the model factory", failure);
            return null;
        }
    }

    static Catalog register(Object mapper, Vendor vendor) {
        var catalog = new Catalog(Objects.requireNonNull(mapper), vendor);
        synchronized (ACTIVE) {
            ACTIVE.put(mapper, catalog);
        }
        return catalog;
    }

    static Model find(Object mapper, int blockId) {
        var catalog = current(mapper);
        return catalog == null ? null : catalog.find(blockId);
    }

    static Catalog current(Object mapper) {
        Catalog catalog;
        synchronized (ACTIVE) {
            catalog = ACTIVE.get(mapper);
        }
        return catalog == null || catalog.closed ? null : catalog;
    }

    static synchronized void useUploads(Object lease, Catalog catalog) {
        if (catalog != null) uploadOwner = new UploadOwner(lease, catalog);
    }

    static synchronized void releaseUploads(Object lease) {
        if (uploadOwner != null && uploadOwner.lease == lease) uploadOwner = null;
    }

    /** Once vanilla stops rendering the world, Voxy no longer ticks its own uploads.
     * Waiting for external LOD ownership here would exhaust request credits before
     * the first drawable page can be committed. */
    public static void maintainNativeUploads(boolean sceneBridged) {
        var owner = uploadOwner;
        if (sceneBridged && owner != null) owner.catalog.drainUploads();
    }

    public static void bindRenderer(Object renderer) {
        var vendor = Installed.VENDOR;
        if (vendor == null) return;
        try {
            Object bakery = (Object) vendor.rendererBakery.invokeExact(renderer);
            Object factory = (Object) vendor.bakeryFactory.invokeExact(bakery);
            if (factory instanceof NativeFactory hooked && hooked.voxGlint$modelCatalog() != null) {
                hooked.voxGlint$modelCatalog().bind(vendor.request.bindTo(bakery), hooked);
            }
        } catch (Throwable failure) {
            report("could not bind the model renderer", failure);
        }
    }

    public static void unbindBakery(Object bakery) {
        var vendor = Installed.VENDOR;
        if (vendor == null) return;
        try {
            Object factory = (Object) vendor.bakeryFactory.invokeExact(bakery);
            if (factory instanceof NativeFactory hooked && hooked.voxGlint$modelCatalog() != null) {
                hooked.voxGlint$modelCatalog().unbind();
            }
        } catch (Throwable failure) {
            report("could not unbind the model bakery", failure);
        }
    }

    private record UploadOwner(Object lease, Catalog catalog) {}

    public interface NativeFactory {
        Catalog voxGlint$modelCatalog();
        void voxGlint$drainModelUploads(int count);
    }

    public static final class Catalog implements AutoCloseable {
        private final long generation = NEXT_GENERATION.getAndIncrement();
        private final Object mapper;
        private final Vendor vendor;
        private final ConcurrentHashMap<Integer, Model> models = new ConcurrentHashMap<>();
        private final ConcurrentHashMap<Integer, Model> aliases = new ConcurrentHashMap<>();
        private final java.util.Set<Integer> requests = ConcurrentHashMap.newKeySet();
        private final AtomicInteger uploads = new AtomicInteger();
        private volatile NativeFactory factory;
        private MethodHandle request;
        private volatile boolean closed;

        private Catalog(Object mapper, Vendor vendor) {
            this.mapper = mapper;
            this.vendor = vendor;
        }

        /** Invoked by the model processor before the result can be queued or freed by the render thread. */
        public void capture(Object factory, int blockId, BlockState state, Object[] faces, boolean darkened,
                            Object result) {
            if (closed) return;
            try {
                int modelId = (int) vendor.modelId.invokeExact(factory, blockId);
                long metadata = result == null ? 0 : (long) vendor.metadata.invokeExact(factory, modelId);
                record(blockId, modelId, metadata, state, faces, darkened, result);
            } catch (Throwable failure) {
                close();
                report("could not capture a baked model", failure);
            }
        }

        void record(int blockId, int modelId, long metadata, BlockState state, Object[] faces, boolean darkened,
                    Object result) throws Throwable {
            Model snapshot;
            if (result == null) {
                snapshot = models.get(modelId);
                if (snapshot == null) throw new IllegalStateException("Voxy alias precedes model " + modelId);
            } else {
                if (faces.length != FACE_COUNT || modelId != (int) vendor.resultId.invokeExact(result)
                        || !(boolean) vendor.resultHasMips.invokeExact(result)) {
                    throw new IllegalStateException("Unexpected Voxy model result " + modelId);
                }
                Object modelBuffer = (Object) vendor.resultModel.invokeExact(result);
                ByteBuffer bytes = ((ByteBuffer) vendor.bufferBytes.invokeExact(modelBuffer)).order(ByteOrder.LITTLE_ENDIAN);
                if (bytes.remaining() != MODEL_BYTES) throw new IllegalStateException("Unexpected Voxy model size");
                int[] words = new int[MODEL_BYTES / Integer.BYTES];
                bytes.asIntBuffer().get(words);
                List<?> tints = (words[6] & 3) != 3 ? null : (List<?>) vendor.tintSources.invokeExact(state);
                // Voxy owns the six per-face arrays for this factory generation. It reads them for mip
                // generation and stores the same records in ModelEntry. Only the outer array is copied.
                snapshot = new Model(generation, modelId, metadata, words, state, tints, faces.clone(), darkened, vendor);
                if (models.putIfAbsent(modelId, snapshot) != null) {
                    throw new IllegalStateException("Repeated Voxy model " + modelId);
                }
                uploads.incrementAndGet();
            }
            aliases.put(blockId, snapshot);
            requests.remove(blockId);
        }

        Model find(int blockId) {
            return closed ? null : aliases.get(blockId);
        }

        boolean canRequest() {
            return !closed && factory != null;
        }

        synchronized void bind(MethodHandle nativeRequest, NativeFactory nativeFactory) {
            if (closed) return;
            request = nativeRequest;
            factory = nativeFactory;
        }

        private synchronized void unbind() {
            request = null;
            factory = null;
            requests.clear();
        }

        synchronized void request(int blockId) throws Throwable {
            if (request == null || closed || find(blockId) != null
                    || requests.size() + uploads.get() >= MAX_NATIVE_REQUESTS || !requests.add(blockId)) return;
            try {
                request.invokeExact(blockId);
            } catch (Throwable failure) {
                requests.remove(blockId);
                throw failure;
            }
        }

        public void uploaded(Object result) {
            if (!closed && vendor.modelResultType.isInstance(result)) uploads.decrementAndGet();
        }

        private void drainUploads() {
            var owner = factory;
            if (owner != null && !closed && uploads.get() > 0) owner.voxGlint$drainModelUploads(UPLOADS_PER_FRAME);
        }

        @Override
        public void close() {
            closed = true;
            unbind();
            synchronized (ACTIVE) {
                if (ACTIVE.get(mapper) == this) ACTIVE.remove(mapper);
            }
            aliases.clear();
            models.clear();
        }
    }

    static final class Model {
        private final long generation;
        private final int id;
        private final long metadata;
        private final int[] words;
        private final BlockState state;
        private final List<?> tints;
        private final Object[] faces;
        private final boolean darkened;
        private final Vendor vendor;

        private Model(long generation, int id, long metadata, int[] words, BlockState state, List<?> tints, Object[] faces,
                      boolean darkened, Vendor vendor) {
            this.generation = generation;
            this.id = id;
            this.metadata = metadata;
            this.words = words;
            this.state = state;
            this.tints = tints;
            this.faces = faces;
            this.darkened = darkened;
            this.vendor = vendor;
        }

        long generation() { return generation; }
        int id() { return id; }
        long metadata() { return metadata; }
        int face(int direction) { return words[Objects.checkIndex(direction, FACE_COUNT)]; }
        int flags() { return words[6]; }
        // Voxy stores a renderer-local LUT offset here when flags bit 1 is set.
        int nativeTint() { return words[7]; }
        int customId() { return words[8]; }
        boolean biomeTinted() { return (flags() & 2) != 0; }

        int tint(Biome biome) throws Throwable {
            // A waterlogged model can inherit the fluid's biome flag without a solid tint source.
            // Voxy writes -1 for that solid; the independent fluid surface retains its own colour.
            return tints == null ? nativeTint()
                    : ((int) vendor.captureTint.invokeExact(tints, state, biome)) | 0xff000000;
        }

        /** Build the exact RGBA mip bytes used by Voxy's upload, on the caller's background worker. */
        byte[] textureMips() throws Throwable {
            Object scratch = (Object) vendor.allocate.invokeExact((long) TEXTURE_BYTES);
            try {
                vendor.mip.invokeExact(darkened, (Object) faces, scratch);
                ByteBuffer bytes = (ByteBuffer) vendor.bufferBytes.invokeExact(scratch);
                byte[] result = new byte[TEXTURE_BYTES];
                bytes.get(result);
                return result;
            } finally {
                vendor.free.invokeExact(scratch);
            }
        }
    }

    private static final class Installed {
        private static final Vendor VENDOR = bind();

        private static Vendor bind() {
            try {
                return new Vendor(VoxyModelSnapshots.class.getClassLoader());
            } catch (ReflectiveOperationException | LinkageError failure) {
                report("could not bind native model snapshots", failure);
                return null;
            }
        }
    }

    static final class Vendor {
        private static final String PREFIX = "me.cortex.voxy.";
        final MethodHandle mapper;
        final MethodHandle modelId;
        final MethodHandle metadata;
        final MethodHandle resultId;
        final MethodHandle resultModel;
        final MethodHandle resultHasMips;
        final MethodHandle allocate;
        final MethodHandle bufferBytes;
        final MethodHandle mip;
        final MethodHandle free;
        final MethodHandle bakeryFactory;
        final MethodHandle rendererBakery;
        final MethodHandle request;
        final MethodHandle tintSources;
        final MethodHandle captureTint;
        final Class<?> modelResultType;

        Vendor(ClassLoader loader) throws ReflectiveOperationException {
            String model = PREFIX + "client.core.model.";
            Class<?> factory = Class.forName(model + "ModelFactory", false, loader);
            Class<?> result = Class.forName(model + "ModelFactory$ModelBakeResultUpload", false, loader);
            Class<?> bakery = Class.forName(model + "ModelBakerySubsystem", false, loader);
            Class<?> renderer = Class.forName(PREFIX + "client.core.VoxyRenderSystem", false, loader);
            Class<?> faces = Class.forName(model + "ColourDepthTextureData", false, loader).arrayType();
            Class<?> mips = Class.forName(model + "MipGen", false, loader);
            Class<?> memory = Class.forName(PREFIX + "common.util.MemoryBuffer", false, loader);
            modelResultType = result;
            mapper = Access.field(factory, "mapper", Object.class, Object.class);
            modelId = Access.method(factory, "getModelId", int.class, new Class<?>[]{int.class}, Object.class, int.class);
            metadata = Access.method(factory, "getModelMetadataFromClientId", long.class,
                    new Class<?>[]{int.class}, Object.class, int.class);
            resultId = Access.field(result, "modelId", int.class, Object.class);
            resultModel = Access.field(result, "model", Object.class, Object.class);
            resultHasMips = Access.field(result, "hasMips", boolean.class, Object.class);
            allocate = MethodHandles.publicLookup().unreflectConstructor(memory.getConstructor(long.class))
                    .asType(MethodType.methodType(Object.class, long.class));
            bufferBytes = Access.virtual(memory, "asByteBuffer", ByteBuffer.class);
            free = Access.virtual(memory, "free", void.class);
            mip = Access.method(mips, "putTextures", void.class, new Class<?>[]{boolean.class, faces, memory},
                    boolean.class, Object.class, Object.class);
            bakeryFactory = Access.field(bakery, "factory", Object.class, Object.class);
            rendererBakery = Access.field(renderer, "modelService", Object.class, Object.class);
            request = Access.method(bakery, "requestBlockBake", void.class, new Class<?>[]{int.class},
                    Object.class, int.class);
            var lookup = MethodHandles.privateLookupIn(factory, MethodHandles.lookup());
            tintSources = lookup.findStatic(factory, "getTintSources",
                    MethodType.methodType(List.class, BlockState.class));
            captureTint = lookup.findStatic(factory, "captureColourConstant",
                    MethodType.methodType(int.class, List.class, BlockState.class, Biome.class));
        }
    }

    private static void report(String problem, Throwable failure) {
        if (failure instanceof Error error && !(error instanceof LinkageError)) throw error;
        LOGGER.warn("VoxGlint {}. Voxy model export is unavailable for this renderer.", problem, failure);
    }
}
