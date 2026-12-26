package dev.minecraftue.bridge;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import jdk.jfr.Recording;
import jdk.jfr.consumer.RecordingFile;
import net.minecraft.SharedConstants;
import net.minecraft.client.color.block.BlockTintSource;
import net.minecraft.client.renderer.block.BlockAndTintGetter;
import net.minecraft.core.BlockPos;
import net.minecraft.server.Bootstrap;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.BiomeGenerationSettings;
import net.minecraft.world.level.biome.BiomeSpecialEffects;
import net.minecraft.world.level.biome.MobSpawnSettings;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldInsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;

import java.io.IOException;
import java.io.InputStreamReader;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Array;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.ZipFile;

/** Checks the descriptors and hook call sites shipped in the release artifacts without loading game classes. */
final class ExternalLodVendorContract {
    private static final String V = "me/cortex/voxy/";
    private static final String D = "com/seibel/distanthorizons/";
    private static final String DH_RENDER_TASKS = D + "core/render/RenderThreadTaskHandler";
    private static final String DH_QUEUED_RUNNABLE = DH_RENDER_TASKS + "$QueuedRunnable";

    public static void main(String[] args) throws Throwable {
        try (var voxy = new VendorJar(args[0]); var dh = new VendorJar(args[1])) {
            JsonObject vm = voxy.metadata();
            require(vm.get("version").getAsString().equals("0.2.19-beta")
                    && vm.getAsJsonObject("custom").get("commit").getAsString()
                    .equals("02dfb1b7a91cddd02891a057cdd38478ea195c26"), "Wrong Voxy binary");
            require(dh.metadata().get("version").getAsString().equals("3.4.1"), "Wrong DH binary");
            checkVoxy(voxy);
            checkDh(dh);
        }
        if (args.length == 3) {
            checkVoxyModelSnapshots(Path.of(args[0]), Path.of(args[2]));
            System.out.println("Voxy CPU descriptor, alias, lifetime and native mip contract passed.");
        } else {
            System.out.println("Supply -PsodiumLodJar to also run the native Voxy CPU mip fixture.");
        }
        checkDhReadBands(Path.of(args[1]));
        checkDhRenderTaskRecording(Path.of(args[1]));
        System.out.println("Vendor contract passed for Voxy 0.2.19-beta (02dfb1b7) and Distant Horizons 3.4.1.");
    }

    private static void checkDhRenderTaskRecording(Path jar) throws Exception {
        String eventName = "voxglint.DhRenderTask";
        String taskName = "LodBufferContainer VBO Upload";
        Duration work = Duration.ofMillis(2);
        var calls = new AtomicInteger();
        Path jfr = Files.createTempFile("voxglint-dh-render-task-", ".jfr");
        try (var loader = new URLClassLoader(new URL[]{jar.toUri().toURL()}, ClassLoader.getPlatformClassLoader());
             var recording = new Recording()) {
            var taskType = loader.loadClass(DH_QUEUED_RUNNABLE.replace('/', '.'));
            var constructor = taskType.getConstructor(String.class, Runnable.class, StackTraceElement[].class);
            Runnable task = (Runnable) constructor.newInstance(taskName, (Runnable) () -> {
                calls.incrementAndGet();
                long started = System.nanoTime();
                while (System.nanoTime() - started < work.toNanos()) Thread.onSpinWait();
            }, null);

            require(!DhRenderTaskEvent.beginMaintenance(), "DH task recording starts only on request");
            DhRenderTaskEvent.run(task);

            DhRenderTaskEvent.enableIn(recording);
            recording.start();
            DhRenderTaskEvent.run(task);
            require(DhRenderTaskEvent.beginMaintenance(), "The capture must sample the bridge's DH maintenance");
            try {
                require(!DhRenderTaskEvent.beginMaintenance(), "Nested scopes must keep their outer render thread");
                var otherThread = new Thread(() -> DhRenderTaskEvent.run(task), "DH task recording contract worker");
                otherThread.start();
                otherThread.join();
                DhRenderTaskEvent.run(task);
            } finally {
                DhRenderTaskEvent.endMaintenance();
            }
            DhRenderTaskEvent.run(task);
            recording.stop();
            require(!DhRenderTaskEvent.beginMaintenance(), "DH task sampling must stop with the capture");
            recording.dump(jfr);

            require(calls.get() == 5, "Each sampled and unsampled vendor task must still run exactly once");
            var events = RecordingFile.readAllEvents(jfr).stream()
                    .filter(event -> event.getEventType().getName().equals(eventName)).toList();
            require(events.size() == 1, "Only a task on the maintenance thread inside the bridge scope is recorded");
            var event = events.getFirst();
            require(taskName.equals(event.getString("taskName"))
                            && event.getDuration().compareTo(Duration.ofMillis(1)) >= 0,
                    "The JFR task must retain the native name and the full time spent in its body");
            System.out.printf("DH native render task JFR contract passed (%s, %s).%n", taskName, event.getDuration());
        } finally {
            Files.deleteIfExists(jfr);
        }
    }

    private static void checkDhReadBands(Path jar) throws IOException, ReflectiveOperationException {
        String api = D.replace('/', '.') + "api.enums.";
        // The vendor enums have no MC runtime dependency. Read their actual enum values from the release JAR.
        try (var loader = new URLClassLoader(new URL[]{jar.toUri().toURL()}, ClassLoader.getPlatformClassLoader())) {
            Class<?> resolutions = loader.loadClass(api + "config.EDhApiMaxHorizontalResolution");
            Object block = resolutions.getField("BLOCK").get(null);
            Class<?> qualities = loader.loadClass(api + "config.EDhApiHorizontalQuality");
            Object medium = qualities.getField("MEDIUM").get(null);
            var quality = new DhLodProvider.HorizontalQuality(resolutions.getField("detailLevel").getByte(block),
                    qualities.getField("distanceUnitInBlocks").getInt(medium),
                    qualities.getField("quadraticBase").getDouble(medium));
            var view = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                    0, 0, 6, 512, FarTerrainSettings.Source.DH, 0, 0);
            require(quality.detailAtDistance(4096) == 4 && quality.detailAtDistance(8192) == 5
                    && quality.readReach(view, 4) == 6143 && quality.readReach(view, 5) == 8192,
                    "DH release quality curve must retain the expected data tiers through the requested radius");
            var strict = new ExternalLodProvider.View(null, 1, "minecraft:overworld", -64, 384,
                    128, 0, 4, 512, FarTerrainSettings.Source.DH, 0, 16);
            require(quality.readReach(strict, 4) == 8192 && quality.readReach(strict, 3) == 3071,
                    "Strict DH must extend the precise tier while retaining the official finer tiers");

            Class<?> steps = loader.loadClass(api + "worldGeneration.EDhApiWorldGenerationStep");
            var value = steps.getField("value");
            require(value.getByte(steps.getField("DOWN_SAMPLED").get(null)) == -1
                    && value.getByte(steps.getField("EMPTY").get(null)) == 0
                    && value.getByte(steps.getField("SURFACE").get(null)) > 0,
                    "DH release generation states changed the signed coverage ordering");
        }
    }

    private static void checkVoxy(VendorJar jar) throws IOException {
        var common = V + "commonImpl/VoxyCommon";
        var instance = V + "commonImpl/VoxyInstance";
        var identifier = V + "commonImpl/WorldIdentifier";
        var engine = V + "common/world/WorldEngine";
        var section = V + "common/world/WorldSection";
        var tracker = V + "common/world/ActiveSectionTracker";
        var mapper = V + "common/world/other/Mapper";
        var storage = V + "common/config/section/SectionStorage";
        var iterator = V + "common/config/IStoredSectionPositionIterator";
        var updater = V + "common/world/WorldUpdater";
        var renderer = V + "client/core/VoxyRenderSystem";
        var config = V + "client/config/VoxyConfig";
        var upload = V + "client/core/rendering/util/UploadStream";
        var ingest = V + "common/world/service/VoxelIngestService";
        var mcSection = "Lnet/minecraft/world/level/chunk/LevelChunkSection;";
        var light = "Lnet/minecraft/world/level/chunk/DataLayer;";
        jar.method(common, "getInstance", "()" + ref(instance));
        jar.method(identifier, "of", "(Lnet/minecraft/world/level/Level;)" + ref(identifier));
        jar.method(instance, "getNullable", "(" + ref(identifier) + ")" + ref(engine));
        jar.method(instance, "isRunning", "()Z");
        jar.method(instance, "isIngestEnabled", "(" + ref(identifier) + ")Z");
        jar.method(instance, "getIngestService", "()" + ref(ingest));
        jar.field(instance, "activeWorldLock", "Ljava/util/concurrent/locks/StampedLock;");
        jar.field(instance, "activeWorlds", "Ljava/util/HashMap;");
        jar.method(engine, "acquireRef", "()V");
        jar.method(engine, "releaseRef", "()V");
        jar.method(engine, "getMapper", "()" + ref(mapper));
        jar.method(engine, "acquireIfExists", "(J)" + ref(section));
        jar.field(engine, "storage", ref(storage));
        jar.field(engine, "sectionTracker", ref(tracker));
        jar.field(tracker, "loadedSectionCache", "[Lit/unimi/dsi/fastutil/longs/Long2ObjectOpenHashMap;");
        jar.field(tracker, "locks", "[Ljava/util/concurrent/locks/StampedLock;");
        jar.field(tracker + "$VolatileHolder", "obj", "Ljava/lang/Object;");
        jar.field(section, "key", "J");
        jar.method(section, "release", "()I");
        jar.method(section, "copyDataTo", "([J)V");
        jar.method(section, "getNonEmptyChildren", "()B");
        jar.field(config, "CONFIG", ref(config));
        jar.field(config, "subDivisionSize", "F");
        jar.method(iterator, "iteratePositions", "(ILjava/util/function/LongConsumer;)V");
        require(jar.type(storage).interfaces.contains(iterator), "Voxy storage no longer exposes position enumeration");
        jar.method(mapper, "getBlockStateFromBlockId", "(I)Lnet/minecraft/world/level/block/state/BlockState;");
        jar.method(mapper, "getBiomeEntries", "()[" + ref(mapper + "$BiomeEntry"));
        jar.field(mapper + "$BiomeEntry", "biome", "Ljava/lang/String;");
        var update = jar.method(updater, "insertUpdate", "(" + ref(engine) + ref(V + "common/voxelization/VoxelizedSection") + ")V");
        call(update, engine, "acquire", "(IIII)" + ref(section), 1);
        call(update, engine, "markDirty", "(" + ref(section) + "II)V", 1);
        require(calls(update, section, "release", "()I") > 0, "Voxy update no longer returns the section lease");
        var draw = jar.method(renderer, "renderOpaque", "(" + ref(V + "client/core/rendering/Viewport") + "II)V");
        call(draw, upload, "tick", "()V", 1);
        jar.field(upload, "INSTANCE", ref(upload));
        jar.method(ingest, "getTaskCount", "()I");
        jar.method(ingest, "rawIngest", "(" + ref(engine) + mcSection + "III" + light + light + ")Z");
        var ingestJob = jar.method(ingest, "processJob", "()V");
        call(ingestJob, engine, "releaseRef", "()V", 2);
        int sectionReads = 0;
        for (var instruction : ingestJob.instructions) {
            if (instruction instanceof FieldInsnNode f && f.getOpcode() == Opcodes.GETFIELD
                    && f.owner.equals(ingest + "$IngestSection") && f.name.equals("section") && f.desc.equals(mcSection)) {
                sectionReads++;
            }
        }
        require(sectionReads == 1, "Voxy ingest no longer reads the submitted section snapshot at the expected hook");
        checkVoxyModelHooks(jar);
    }

    private static void checkVoxyModelHooks(VendorJar jar) throws IOException {
        String model = V + "client/core/model/";
        String factory = model + "ModelFactory";
        String result = factory + "$ModelBakeResultUpload";
        String faces = "[" + ref(model + "ColourDepthTextureData");
        String memory = V + "common/util/MemoryBuffer";
        var process = jar.method(factory, "processModelResult", "()Z");
        String bake = "(ILnet/minecraft/world/level/block/state/BlockState;" + faces
                + "ZZLnet/minecraft/client/renderer/chunk/ChunkSectionLayer;)" + ref(result);
        jar.method(factory, "<init>", "(" + ref(V + "common/world/other/Mapper") + ref(model + "ModelStore") + ")V");
        jar.method(factory, "free", "()V");
        jar.method(factory, "getModelId", "(I)I");
        jar.method(factory, "getModelMetadataFromClientId", "(I)J");
        jar.field(factory, "mapper", ref(V + "common/world/other/Mapper"));
        jar.field(result, "modelId", "I");
        jar.field(result, "model", ref(memory));
        jar.field(result, "hasMips", "Z");
        var uploads = jar.method(factory, "processUploads", "()V");
        call(uploads, "java/util/concurrent/ConcurrentLinkedDeque", "poll", "()Ljava/lang/Object;", 2);
        call(uploads, factory + "$ResultUploader", "upload", "(" + ref(model + "ModelStore") + ")V", 1);
        String bakery = model + "ModelBakerySubsystem";
        String renderer = V + "client/core/VoxyRenderSystem";
        jar.field(renderer, "modelService", ref(bakery));
        jar.method(renderer, "<init>", "(" + ref(V + "common/world/WorldEngine")
                + ref(V + "common/thread/ServiceManager") + ")V");
        jar.field(bakery, "factory", ref(factory));
        jar.method(bakery, "shutdown", "()V");
        var request = jar.method(bakery, "requestBlockBake", "(I)V");
        call(request, factory, "addEntry", "(I)Z", 1);
        call(request, "java/util/concurrent/locks/LockSupport", "unpark", "(Ljava/lang/Thread;)V", 1);
        jar.method(factory, "getTintSources", "(Lnet/minecraft/world/level/block/state/BlockState;)Ljava/util/List;");
        jar.method(factory, "captureColourConstant", "(Ljava/util/List;Lnet/minecraft/world/level/block/state/BlockState;"
                + "Lnet/minecraft/world/level/biome/Biome;)I");
        jar.method(memory, "<init>", "(J)V");
        jar.method(memory, "asByteBuffer", "()Ljava/nio/ByteBuffer;");
        jar.method(memory, "free", "()V");
        jar.method(model + "MipGen", "putTextures", "(Z" + faces + ref(memory) + ")V");
        var textureBake = jar.method(factory, "processTextureBakeResult", bake);
        call(textureBake, model + "MipGen", "putTextures", "(Z" + faces + ref(memory) + ")V", 1);
        call(process, factory, "processTextureBakeResult", bake, 1);
        call(process, "java/util/concurrent/ConcurrentLinkedDeque", "add", "(Ljava/lang/Object;)Z", 1);
        boolean baked = false;
        for (var instruction : process.instructions) {
            if (!(instruction instanceof MethodInsnNode invoke)) continue;
            if (invoke.owner.equals(factory) && invoke.name.equals("processTextureBakeResult")) baked = true;
            if (invoke.owner.equals("java/util/concurrent/ConcurrentLinkedDeque") && invoke.name.equals("add")) {
                require(baked, "Voxy may hand off ownership before the model snapshot hook");
            }
        }
    }

    private static void checkVoxyModelSnapshots(Path jar, Path sodium) throws Throwable {
        // The fixture supplies six CPU rasters. The result buffer, free path and mip generation run
        // the shipped Voxy classes without constructing a Minecraft renderer or a GL context.
        String model = V.replace('/', '.') + "client.core.model.";
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        try (var loader = new URLClassLoader(new URL[]{jar.toUri().toURL(), sodium.toUri().toURL()},
                ExternalLodVendorContract.class.getClassLoader())) {
            Class<?> face = loader.loadClass(model + "ColourDepthTextureData");
            var faceConstructor = face.getConstructor(int[].class, int[].class, int.class, int.class);
            Object[] faces = (Object[]) Array.newInstance(face, VoxyModelSnapshots.FACE_COUNT);
            for (int direction = 0; direction < faces.length; direction++) {
                int[] colours = new int[16 * 16];
                java.util.Arrays.fill(colours, 0xff332210 + direction);
                colours[17] = 0;
                faces[direction] = faceConstructor.newInstance(colours, new int[colours.length], 16, 16);
            }
            Class<?> resultClass = loader.loadClass(model + "ModelFactory$ModelBakeResultUpload");
            var resultConstructor = resultClass.getDeclaredConstructor(boolean.class);
            resultConstructor.setAccessible(true);
            Object result = resultConstructor.newInstance(true);
            var release = resultClass.getDeclaredMethod("free");
            release.setAccessible(true);
            var vendor = new VoxyModelSnapshots.Vendor(loader);
            Biome nativeColour = checkVoxyTint(vendor);
            Object mapper = new Object();
            try (var first = VoxyModelSnapshots.register(mapper, vendor)) {
                require(VoxyModelSnapshots.find(mapper, 42) == null, "Missing Voxy state must stay unresolved");
                var requests = new ArrayList<Integer>();
                var drained = new AtomicInteger();
                var dispatch = MethodHandles.lookup().findStatic(ExternalLodVendorContract.class, "probeRequest",
                        MethodType.methodType(void.class, List.class, int.class)).bindTo(requests);
                first.bind(dispatch, new VoxyModelSnapshots.NativeFactory() {
                    @Override public VoxyModelSnapshots.Catalog voxGlint$modelCatalog() { return first; }
                    @Override public void voxGlint$drainModelUploads(int count) { drained.set(count); }
                });
                var arriving = new VoxyLodModels(first);
                arriving.require(42, 0, ExternalLodEncoder.appearance(1, ExternalLodEncoder.GEOMETRY, 0), 1);
                require(arriving.requestMissing() == 42 && arriving.requestMissing() == 42 && requests.equals(List.of(42)),
                        "Page before native bake must request the model exactly once while pending");
                for (int id = 100; id < 132; id++) first.request(id);
                require(requests.size() == 8, "Voxy demand exceeded the native request credit");
                try {
                    var idField = resultClass.getDeclaredField("modelId");
                    idField.setAccessible(true);
                    idField.setInt(result, 9);
                    Object modelBuffer = (Object) vendor.resultModel.invokeExact(result);
                    ByteBuffer bytes = ((ByteBuffer) vendor.bufferBytes.invokeExact(modelBuffer)).order(ByteOrder.LITTLE_ENDIAN);
                    bytes.putInt(4, (32 << 16) | 0xf0f0);
                    bytes.putInt(24, 10);
                    bytes.putInt(28, -1);
                    first.record(42, 9, 0x33, null, faces, false, result);
                    first.record(43, 9, 0, null, null, true, null);
                } finally {
                    release.invoke(result);
                }
                var snapshot = VoxyModelSnapshots.find(mapper, 42);
                require(arriving.requestMissing() == -1, "Page did not observe a model baked after it was staged");
                Object lease = new Object();
                VoxyModelSnapshots.useUploads(lease, first);
                try {
                    VoxyModelSnapshots.maintainNativeUploads(false);
                    require(drained.get() == 0, "Bridge must not drive stock native frames");
                    require(!ExternalLodHooks.renderOwned(), "Cold start must precede the first LOD commit");
                    first.request(132);
                    require(requests.size() == 8, "Pending upload must occupy its request credit");
                    VoxyModelSnapshots.maintainNativeUploads(true);
                    require(drained.getAndSet(0) == 2 && !ExternalLodHooks.renderOwned(),
                            "Suspended native rendering must drain uploads before ownership changes");
                    ExternalLodHooks.nativeOwnership(true);
                    VoxyModelSnapshots.maintainNativeUploads(true);
                    require(drained.getAndSet(0) == 2, "Maintain the same upload quota after the first LOD commit");
                    first.uploaded(result);
                    first.request(132);
                    require(requests.size() == 9 && requests.get(8) == 132,
                            "The first upload must release credit for a model needed by the first page");
                    VoxyModelSnapshots.maintainNativeUploads(true);
                    require(drained.get() == 0, "Do not pump an empty upload queue");
                } finally {
                    ExternalLodHooks.nativeOwnership(false);
                    VoxyModelSnapshots.releaseUploads(lease);
                }
                require(snapshot != null && snapshot == VoxyModelSnapshots.find(mapper, 43)
                                && snapshot.id() == 9 && snapshot.face(1) == ((32 << 16) | 0xf0f0)
                                && snapshot.metadata() == 0x33 && snapshot.flags() == 10,
                        "Voxy model aliases must share the detached CPU descriptor");
                faces[0] = null;
                byte[] pixels = snapshot.textureMips();
                int hole = (48 + 1) * 4;
                require(pixels.length == 8160 && pixels[0] == 0x10 && pixels[16 * 48 * 4] == 0x11
                                && (pixels[3] & 255) == 255 && pixels[hole] == 0x10 && pixels[hole + 3] == 0,
                        "Official Voxy mips must preserve face order, RGBA and alpha holes after native upload free");
                pixels[0] = 0;
                require(snapshot.textureMips()[0] == 0x10, "Texture consumers must not mutate retained model data");
                checkVoxyModelRing(first, nativeColour);
                try (var second = VoxyModelSnapshots.register(mapper, vendor)) {
                    first.close();
                    require(VoxyModelSnapshots.find(mapper, 42) == null,
                            "A retired Voxy factory must not expose previous-generation geometry");
                    Object rebound = resultConstructor.newInstance(true);
                    try {
                        var idField = resultClass.getDeclaredField("modelId");
                        idField.setAccessible(true);
                        idField.setInt(rebound, 9);
                        faces[0] = faces[1];
                        second.record(42, 9, 0, null, faces, false, rebound);
                    } finally {
                        release.invoke(rebound);
                    }
                    var current = VoxyModelSnapshots.find(mapper, 42);
                    require(current != null && current.generation() != snapshot.generation(),
                            "A late close must not unregister the current Voxy factory");
                }
                require(VoxyModelSnapshots.find(mapper, 42) == null, "The current Voxy catalogue must unregister on close");
            }
        }
    }

    private static void probeRequest(List<Integer> requests, int id) {
        requests.add(id);
    }

    private static Biome checkVoxyTint(VoxyModelSnapshots.Vendor vendor) throws Throwable {
        Biome biome = new Biome.BiomeBuilder().hasPrecipitation(true).temperature(.5f).downfall(.5f)
                .specialEffects(new BiomeSpecialEffects.Builder().waterColor(0x123456).build())
                .generationSettings(BiomeGenerationSettings.EMPTY).mobSpawnSettings(MobSpawnSettings.EMPTY).build();
        List<BlockTintSource> sources = List.of(new BlockTintSource() {
            @Override public int color(BlockState state) { return -1; }
            @Override public int colorInWorld(BlockState state, BlockAndTintGetter world, BlockPos pos) {
                return world.getBlockTint(pos, (nativeBiome, x, z) -> nativeBiome.getWaterColor());
            }
        });
        BlockState water = Blocks.WATER.defaultBlockState();
        int tint = (int) vendor.captureTint.invokeExact((List<?>) sources, water, biome);
        require((tint & 0xffffff) == 0x123456, "Native Voxy tint must sample the supplied real biome");
        return biome;
    }

    private static void checkVoxyModelRing(VoxyModelSnapshots.Catalog models, Biome nativeColour) throws Throwable {
        try (var arena = Arena.ofShared()) {
            var segment = arena.allocate(ExternalLodRing.TOTAL_BYTES, 64);
            try (var ring = new ExternalLodRing(segment.asByteBuffer(), 1)) {
                long caps = ControlSharedMemory.CAP_EXTERNAL_LOD_SHM | ControlSharedMemory.CAP_EXTERNAL_LOD_VOXY_MODELS;
                var encoder = new ExternalLodEncoder(caps);
                encoder.beginEpoch(5, 7, ExternalLodEncoder.VOXY, true);
                require(encoder.configure(ring, "minecraft:overworld", -64, 384, 256), "Voxy test Configure failed");
                var assets = new VoxyLodModels(models);
                long stone = encoder.appearance(Blocks.STONE.defaultBlockState());
                long dirt = encoder.appearance(Blocks.DIRT.defaultBlockState());
                int biomeKey = encoder.biome("minecraft:plains");
                assets.require(42, 0, stone, biomeKey);
                assets.require(43, 0, dirt, biomeKey);
                require(assets.requestMissing() == -1, "Late connection lost already baked Voxy models");
                require(assets.publish(encoder, ring, ignored -> nativeColour) && ring.published() == 5,
                        "Voxy did not publish a dictionary and all three model resource records");
                ByteBuffer model = record(segment, 2);
                require(ExternalLodEncoder.VOXY_MODEL_BYTES == 8204
                                && model.getInt(0) == 48 + ExternalLodEncoder.VOXY_MODEL_BYTES && model.get(4) == 5 && model.get(5) == 1
                                && model.getShort(42) == 1 && model.getInt(48) == 10 && model.getInt(52) == 10
                                && model.getLong(56) == 0x33 && model.getInt(64) == 0
                                && model.getInt(72) == ((32 << 16) | 0xf0f0) && model.get(92) == 0x10,
                        "Voxy model entry header, descriptor or mip layout changed");
                ByteBuffer binds = record(segment, 3);
                require(binds.getInt(0) == 48 + 16 && binds.get(4) == 6 && binds.getShort(42) == 2
                                && binds.getInt(48) == (int) stone && binds.getInt(52) == 10
                                && binds.getInt(56) == (int) dirt && binds.getInt(60) == 10,
                        "Voxy aliases need exactly one model texture and two state bindings");
                ByteBuffer tint = record(segment, 4);
                require(tint.getInt(0) == 60 && tint.get(4) == 7 && tint.getShort(42) == 1
                                && tint.getInt(48) == 10 && tint.getInt(52) == biomeKey && tint.getInt(56) == -1,
                        "Voxy tint must use the wire biome key and omit duplicate aliases");
                assets.beginPage();
                assets.require(42, 0, stone, biomeKey);
                require(assets.requestMissing() == -1 && assets.publish(encoder, ring, ignored -> nativeColour)
                                && ring.published() == 5, "Repeated pages must reuse sent Voxy resources");
                // Fill the ring. A subsequent publish must leave dependencies pending and never overwrite.
                for (int i = 5; i < ExternalLodRing.SLOT_COUNT; i++) {
                    ByteBuffer slot = encoder.startVoxyRecord(ring, ExternalLodEncoder.VOXY_MODEL_BINDING);
                    require(slot != null, "Model backpressure fixture filled early");
                    slot.putInt(1).putInt(10);
                    ExternalLodEncoder.publishVoxyRecord(ring, slot, 1);
                }
                int nextBiome = encoder.biome("minecraft:taiga");
                assets.beginPage();
                assets.require(42, 1, stone, nextBiome);
                require(assets.requestMissing() == -1 && !assets.publish(encoder, ring, ignored -> nativeColour),
                        "A full ring must not drop or overwrite pending Voxy model resources");
                var counter = ValueLayout.JAVA_LONG.withOrder(ByteOrder.LITTLE_ENDIAN).varHandle();
                counter.setRelease(segment, (long) ExternalLodRing.CONSUMED, 2L);
                require(assets.publish(encoder, ring, ignored -> nativeColour)
                                && record(segment, 16).get(4) == 2 && record(segment, 17).get(4) == 7,
                        "Retried tint must follow its newly published biome dictionary");
            }
        }
    }

    private static ByteBuffer record(MemorySegment segment, long index) {
        return segment.asSlice(ExternalLodRing.slotOffset(index), ExternalLodRing.SLOT_BYTES)
                .asByteBuffer().order(ByteOrder.LITTLE_ENDIAN);
    }

    private static void checkDh(VendorJar jar) throws IOException {
        String api = D + "api/";
        String core = D + "core/";
        String proxy = api + "interfaces/world/IDhApiWorldProxy";
        String wrapper = api + "interfaces/IDhApiUnsafeWrapper";
        String coreLevel = core + "level/IDhLevel";
        String provider = core + "file/fullDatafile/V2/FullDataSourceProviderV2";
        String repo = core + "sql/repo/FullDataSourceV2Repo";
        String data = core + "dataObjects/fullData/sources/FullDataSourceV2";
        String map = core + "dataObjects/fullData/FullDataPointIdMap";
        String listener = core + "file/fullDatafile/IDataSourceUpdateListenerFunc";
        String biome = core + "wrapperInterfaces/world/IBiomeWrapper";
        String clientApi = core + "api/internal/ClientApi";
        String shared = core + "api/internal/SharedApi";
        String clientWorld = core + "world/IDhClientWorld";
        String levelWrapper = core + "wrapperInterfaces/world/ILevelWrapper";
        String renderTasks = DH_RENDER_TASKS;
        String renderer = core + "render/renderer/LodRenderer";
        String params = core + "render/RenderParam";
        String profiler = core + "wrapperInterfaces/minecraft/IProfilerWrapper";
        String debug = api + "interfaces/render/renderDef/IDhApiTestTriangleRenderer";
        jar.field(api + "DhApi$Delayed", "worldProxy", ref(proxy));
        String configs = api + "interfaces/config/IDhApiConfig";
        String graphics = api + "interfaces/config/client/IDhApiGraphicsConfig";
        String configValue = api + "interfaces/config/IDhApiConfigValue";
        jar.field(api + "DhApi$Delayed", "configs", ref(configs));
        jar.method(configs, "graphics", "()" + ref(graphics));
        jar.method(graphics, "maxHorizontalResolution", "()" + ref(configValue));
        jar.method(graphics, "horizontalQuality", "()" + ref(configValue));
        jar.method(configValue, "getValue", "()Ljava/lang/Object;");
        jar.field(api + "enums/config/EDhApiMaxHorizontalResolution", "detailLevel", "B");
        String quality = api + "enums/config/EDhApiHorizontalQuality";
        jar.field(quality, "distanceUnitInBlocks", "I");
        jar.field(quality, "quadraticBase", "D");
        jar.method(proxy, "worldLoaded", "()Z");
        jar.method(proxy, "getSinglePlayerLevel", "()" + ref(api + "interfaces/world/IDhApiLevelWrapper"));
        jar.method(wrapper, "getWrappedMcObject", "()Ljava/lang/Object;");
        jar.method(levelWrapper, "getDhLevel", "()" + ref(coreLevel));
        jar.method(shared, "tryGetDhClientWorld", "()" + ref(clientWorld));
        String loadClientLevel = "(" + ref(levelWrapper) + ")" + ref(core + "level/IDhClientLevel");
        jar.method(clientWorld, "getOrLoadClientLevel", loadClientLevel);
        var updateRenderParam = jar.method(params, "update",
                "(" + ref(api + "enums/rendering/EDhApiRenderPass")
                        + ref(core + "api/internal/rendering/DhRenderState") + ")V");
        call(updateRenderParam, clientWorld, "getOrLoadClientLevel", loadClientLevel, 1);
        jar.field(renderTasks, "INSTANCE", ref(renderTasks));
        var renderTaskEntry = jar.method(renderTasks, "runRenderThreadTasks", "()V");
        call(renderTaskEntry, renderTasks, "runRenderThreadTasks", "(J)V", 1);
        var boundedRenderTasks = jar.method(renderTasks, "runRenderThreadTasks", "(J)V");
        call(boundedRenderTasks, DH_QUEUED_RUNNABLE, "run", "()V", 1);
        require(jar.type(DH_QUEUED_RUNNABLE).interfaces.contains("java/lang/Runnable"),
                "DH queued render tasks must implement Runnable");
        jar.field(DH_QUEUED_RUNNABLE, "name", "Ljava/lang/String;");
        jar.method(coreLevel, "getFullDataProvider", "()" + ref(provider));
        jar.field(provider, "repo", ref(repo));
        jar.method(repo, "getTimestampsForRange", "(BIIII)Ljava/util/Map;");
        jar.method(provider, "getAsync", "(J)Ljava/util/concurrent/CompletableFuture;");
        jar.method(provider, "addDataSourceUpdateListener", "(" + ref(listener) + ")V");
        jar.method(provider, "removeDataSourceUpdateListener", "(" + ref(listener) + ")V");
        jar.method(listener, "OnDataSourceUpdated", "(Ljava/lang/Object;)V");
        jar.method(data, "getPos", "()J");
        jar.field(data, "mapping", ref(map));
        jar.field(data, "columnGenerationSteps", "Lit/unimi/dsi/fastutil/bytes/ByteArrayList;");
        jar.method(data, "getColumnAtRelPos", "(II)Lit/unimi/dsi/fastutil/longs/LongArrayList;");
        var base = core + "util/objects/pooling/PhantomArrayList/AbstractPhantomArrayList";
        require(jar.type(data).superName.equals(base), "DH no longer uses this full data lease");
        jar.method(base, "close", "()V");
        jar.method(map, "getMaxValidId", "()I");
        jar.method(map, "getBlockStateWrapper", "(I)" + ref(core + "wrapperInterfaces/block/IBlockStateWrapper"));
        jar.method(api + "interfaces/block/IDhApiBlockStateWrapper", "isAir", "()Z");
        jar.method(map, "getBiomeWrapper", "(I)" + ref(biome));
        jar.method(biome, "getSerialString", "()Ljava/lang/String;");
        jar.method(core + "file/fullDatafile/GeneratedFullDataSourceProvider", "canQueueRetrievalNow", "(Z)Z");
        jar.method(provider, "isRetrievalAllowed", "(J)Z");
        jar.method(provider, "queuePositionForRetrieval", "(Ljava/lang/Long;)Ljava/util/concurrent/CompletableFuture;");
        var draw = jar.method(clientApi, "renderLodLayer", "(Z)V");
        call(draw, renderTasks, "runRenderThreadTasks", "()V", 1);
        call(draw, renderer, "render", "(" + ref(params) + ref(profiler) + ")V", 1);
        call(draw, renderer, "renderDeferred", "(" + ref(params) + ref(profiler) + ")V", 1);
        call(draw, debug, "render", "(" + ref(api + "methods/events/sharedParameterObjects/DhApiRenderParam") + ")V", 1);
        jar.method(clientApi, "renderFadePass", "(" + ref(api + "enums/config/EDhApiMcRenderingFadeMode") + ")V");
    }

    private static String ref(String name) { return "L" + name + ";"; }

    private static int calls(MethodNode caller, String owner, String name, String descriptor) {
        int matches = 0;
        for (var instruction : caller.instructions) {
            if (instruction instanceof MethodInsnNode call && call.owner.equals(owner)
                    && call.name.equals(name) && call.desc.equals(descriptor)) matches++;
        }
        return matches;
    }

    private static void call(MethodNode caller, String owner, String name, String descriptor, int count) {
        require(calls(caller, owner, name, descriptor) == count, caller.name + " no longer calls " + owner + "." + name);
    }

    private static void require(boolean value, String message) {
        if (!value) throw new AssertionError(message);
    }

    private static final class VendorJar implements AutoCloseable {
        private final ZipFile jar;
        private final Map<String, ClassNode> classes = new HashMap<>();

        VendorJar(String file) throws IOException { jar = new ZipFile(file); }

        JsonObject metadata() throws IOException {
            try (var input = new InputStreamReader(jar.getInputStream(jar.getEntry("fabric.mod.json")), StandardCharsets.UTF_8)) {
                return JsonParser.parseReader(input).getAsJsonObject();
            }
        }

        ClassNode type(String name) throws IOException {
            var existing = classes.get(name);
            if (existing != null) return existing;
            var entry = jar.getEntry(name + ".class");
            require(entry != null, "Missing vendor class " + name);
            try (var input = jar.getInputStream(entry)) {
                var node = new ClassNode();
                new ClassReader(input).accept(node, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
                classes.put(name, node);
                return node;
            }
        }

        void field(String owner, String name, String descriptor) throws IOException {
            require(type(owner).fields.stream().anyMatch(f -> f.name.equals(name) && f.desc.equals(descriptor)),
                    "Missing vendor field " + owner + "." + name + " " + descriptor);
        }

        MethodNode method(String owner, String name, String descriptor) throws IOException {
            return type(owner).methods.stream().filter(m -> m.name.equals(name) && m.desc.equals(descriptor)).findFirst()
                    .orElseThrow(() -> new AssertionError("Missing vendor method " + owner + "." + name + descriptor));
        }

        @Override public void close() throws IOException { jar.close(); }
    }
}
