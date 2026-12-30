package dev.minecraftue.bridge;

import dev.minecraftue.api.*;
import dev.minecraftue.api.DynamicTexture.Rect;
import dev.minecraftue.api.RigInstance.PartPose;
import dev.minecraftue.bridge.translator.ApiLightStream;
import dev.minecraftue.bridge.translator.DirtyRectMerger;
import dev.minecraftue.bridge.translator.TranslatorDiagnosticsSnapshot.Status;
import dev.minecraftue.bridge.translator.TranslatorHost;

import java.nio.ByteBuffer;
import java.nio.channels.Selector;
import java.util.ArrayDeque;
import java.util.List;
import java.util.Map;
import java.util.UUID;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReferenceArray;
import java.util.function.Consumer;

import static dev.minecraftue.bridge.BridgeWire.*;

public final class TranslatorHostContract {
    private static final String TYPE = "sample:machine";

    public static void main(String[] args) throws Exception {
        host();
        selection();
        submission();
        ordering();
        layeredModel();
        lights();
        textures();
        System.out.println("VoxGlint translator host contract passed");
    }

    private static void host() {
        AtomicLong clock = new AtomicLong();
        AtomicInteger resets = new AtomicInteger();
        AtomicInteger winners = new AtomicInteger();
        var host = new TranslatorHost(clock::get);
        host.registerForTest(mod("z", 1, r -> r.claimBlockEntity(TYPE, 10, (ctx, out) -> winners.addAndGet(10))));
        host.registerForTest(mod("a", 1, r -> r.claimBlockEntity(TYPE, 10, new Translator() {
            public void translate(Context ctx, FrameOutput out) {
                winners.incrementAndGet();
                clock.addAndGet(10_000);
            }
            public void onWorldReset(Channel channel) { resets.incrementAndGet(); }
        })));
        host.registerForTest(mod("bad", 1, r -> r.claimBlockEntity(TYPE, 20, (ctx, out) -> {
            out.light(Light.shadedLamp(1, 0, 0, 0, -1, 200, 8));
            throw new AssertionError("expected callback failure");
        })));
        host.registerForTest(mod("incompatible", 2, r -> { throw new AssertionError("must not register"); }));
        host.registerForTest(mod("hook", 1, r -> {
            var model = r.channel().createModel(new Mesh.Builder(Mesh.Topology.QUADS).box(-1, -1, -1, 1, 1, 1, -1).build(),
                    Material.opaque(new Material.White()));
            var rig = r.channel().createRigidRig(Map.of("shade", model));
            r.registerPartHook((ctx, out) -> out.rig(1,
                    new RigInstance(rig, PartPose.at(2, 0, 0), Map.of("shade", PartPose.at(1, 0, 0)), Visibility.VISIBLE)));
        }));
        var source = source();
        int attempts = 0;
        for (int delay : new int[]{10, 20, 40, 80, 160, 300, 300}) {
            host.beginFrame();
            var capture = host.capture(source);
            host.endFrame();
            check(capture.claim() != null && capture.lightCount() == 0, "transactional failure and next claim");
            check(capture.issues().size() == 1 && capture.issues().get(0).claim()
                    && capture.issues().get(0).kind() == TranslatorHost.IssueKind.CALLBACK_EXCEPTION,
                    "failed higher claim is distinguished from successful empty lower claim");
            check(capture.partCount() == 1 && capture.additions().get(0).parts().get(0).pose().x() == 3,
                    "rig hook composes pose");
            check(winners.get() == ++attempts, "equal priority compares IDs ascending");
            var bad = host.diagnostics().stream().filter(it -> it.id().equals("bad")).findFirst().orElseThrow();
            check(bad.status() == Status.BACKOFF && bad.backoffRemainingSec() == delay && bad.totalErrors() == attempts,
                    "exponential backoff");
            clock.addAndGet(delay * 1_000_000_000L);
        }
        check(host.diagnostics().get(0).peakMicros() == 10, "peak timing");
        check(Math.abs(host.diagnostics().get(0).emaMicros() - 10 * (1 - Math.pow(0.9, attempts))) < 1e-8, "EMA timing");
        check(host.retry("bad"), "manual retry request");
        host.resetWorld();
        check(resets.get() == 1, "world reset callback");
        host.disable("a");
        host.disable("z");
        host.beginFrame();
        check(host.capture(source).claim() == null, "vanilla capture after all claims fail or are disabled");
        host.endFrame();
        host.registerForTest(mod("oom", 1, r -> r.claimBlockEntity(TYPE, 30, (ctx, out) -> { throw new OutOfMemoryError("fixture"); })));
        host.beginFrame();
        try {
            host.capture(source);
            throw new AssertionError("OOM must propagate");
        } catch (OutOfMemoryError expected) {
            check(expected.getMessage().equals("fixture"), "OOM identity");
        } finally {
            host.endFrame();
        }
    }

    private record Candidate(boolean visible, boolean hookOnly, double priority) implements DynamicSelection.Candidate {}

    private static void selection() {
        var dense = new DynamicSelection<Candidate>();
        for (int i = 0; i < 300; i++) {
            dense.add(new Candidate(false, false, DynamicSelection.priority(i / 100.0, false, false)));
            dense.add(new Candidate(true, false, DynamicSelection.priority(4 + i, false, false)));
        }
        var target = new Candidate(true, false, DynamicSelection.priority(30, true, false));
        var player = new Candidate(true, false, DynamicSelection.priority(400, false, true));
        dense.add(player);
        dense.add(target);
        var selected = dense.ordered().subList(0, DynamicSelection.LIMIT);
        check(selected.get(0) == target && selected.get(1) == player, "target and player survive dense item piles");
        check(selected.get(2).priority() == 4 && selected.get(7).priority() == 0, "nearest in each view");
        check(selected.stream().filter(it -> !it.visible()).count() == 24, "offscreen turn coverage");

        var hooked = new DynamicSelection<Candidate>();
        for (int i = 0; i < 4096; ++i) hooked.add(new Candidate(true, true, i));
        for (int i = 0; i < DynamicSelection.LIMIT; ++i) hooked.add(new Candidate(true, false, 5000 + i));
        var probes = hooked.ordered();
        check(probes.size() == DynamicSelection.LIMIT + DynamicSelection.PROBES
                && probes.stream().filter(it -> !it.hookOnly()).count() == DynamicSelection.LIMIT,
                "empty hooks have bounded cost and cannot crowd out renderable candidates");
        var sparse = new DynamicSelection<Candidate>();
        for (int i = 0; i < 100; ++i) sparse.add(new Candidate(false, true, i));
        check(sparse.ordered().size() == 100, "hook discovery borrows unused object capacity");
    }

    private static void submission() {
        var host = new TranslatorHost();
        host.registerForTest(mod("fixture", 1, r -> {
            var mesh = new Mesh.Builder(Mesh.Topology.QUADS).box(-1, -1, -1, 1, 1, 1, -1).build();
            var shade = r.channel().createModel(mesh, Material.opaque(new Material.White()));
            var bulb = r.channel().createModel(mesh, Material.opaque(new Material.BlockAtlas()));
            r.claimBlockEntity(TYPE, 0, (ctx, output) -> {
                output.model(1, shade, PartPose.IDENTITY, Visibility.VISIBLE);
                output.model(2, bulb, PartPose.IDENTITY, Visibility.VISIBLE);
                output.light(Light.shadedLamp(1, 0, 0, 0, -1, 200, 8));
            });
            r.registerPartHook((ctx, output) -> output.light(Light.shadedLamp(1, 0, 0, 0, -1, 100, 4)));
            r.registerPartHook((ctx, output) -> {});
            r.claimEntity(TYPE, 0, (ctx, output) -> {});
        }));
        host.beginFrame();
        var result = host.capture(source());
        var group = result.claim();
        var admission = new DynamicAdmission();
        check(host.hasActiveHooks() && host.hasActiveClaim(Translator.Kind.BLOCK_ENTITY, TYPE)
                && !host.hasActiveClaim(Translator.Kind.BLOCK_ENTITY, "sample:unregistered"), "hook vs typed claim");
        check(group.parts().size() == 2 && group.lights().size() == 1 && result.additions().size() == 1,
                "one group per producer, empty hooks don't consume slots");
        int needed = group.parts().get(0).model().mesh().vertices().size() * 2;
        check(admission.prepare(group, needed - 1, 2, 1, true, false, texture -> 0) == DynamicAdmission.Result.VERTEX_LIMIT
                && admission.prepare(group, needed, 1, 1, true, false, texture -> 0) == DynamicAdmission.Result.INSTANCE_LIMIT,
                "whole rig must fit");
        check(admission.prepare(group, needed, 2, 0, true, false, texture -> 0) == DynamicAdmission.Result.LIGHT_LIMIT,
                "dependent light capacity is reserved before replacement");
        AtomicInteger requests = new AtomicInteger();
        check(admission.prepare(group, needed, 2, 1, true, false, texture -> requests.getAndIncrement() == 0 ? -1 : 1)
                == DynamicAdmission.Result.TEXTURE_PENDING
                && requests.get() == 2, "missing texture defers claim and its lamp, requests rest of group");
        check(admission.prepare(group, needed, 2, 1, true, false, texture -> DynamicAdmission.RESOURCE_ABSENT)
                == DynamicAdmission.Result.RESOURCE_MISSING, "known absent asset is distinct from upload pending");
        check(admission.prepare(result.additions().get(0), 0, 0, 1, true, false, texture -> -1).admitted(),
                "independent pure light survives failed claim and exhausted mesh budget");
        check(admission.prepare(result.additions().get(0), 0, 0, 1, false, false, texture -> -1)
                == DynamicAdmission.Result.CAPABILITY_MISSING, "light-only output cannot claim without light capability");
        check(admission.prepare(group, needed, 2, 1, true, false, texture -> texture instanceof Material.White ? 0 : 1).admitted()
                && admission.texture(0) == 0 && admission.texture(1) == 1, "whole rig admitted after textures load");
        var empty = host.capture(new TranslatorHost.Source(Translator.Kind.ENTITY, TYPE, new Object(), 1, 1, 0, 0, 0, 0));
        check(admission.prepare(empty.claim(), 0, 0, 0, false, false, texture -> -1)
                == DynamicAdmission.Result.INTENTIONAL_HIDE, "intentional empty claim remains authoritative");
        var lamp = group.lights().get(0);
        var closer = result.additions().get(0).lights().get(0);
        check(new ApiLightStream().select(List.of(lamp), List.of(closer), 0, 0, 0, 1).get(0).lamp().equals(lamp),
                "independent lights cannot consume reserved dependent slots");
        host.endFrame();
    }

    private static void layeredModel() throws Exception {
        var host = new TranslatorHost();
        var capabilities = new VoxGlintApi.Capabilities(true, false, true, false);
        host.configure(capabilities, true);
        var channel = new java.util.concurrent.atomic.AtomicReference<Channel>();
        host.registerForTest(mod("layered", 1, r -> {
            channel.set(r.channel());
            var mesh = new Mesh.Builder(Mesh.Topology.QUADS).box(-1, -1, -1, 1, 1, 1, -1).build();
            var mask = new Material.Dynamic(r.channel().createDynamicTexture(2, 2));
            var model = r.channel().createLayeredModel(mesh, Material.opaque(new Material.White()), mask);
            r.claimBlockEntity(TYPE, 1, (ctx, out) -> {
                out.model(1, model, PartPose.IDENTITY, Visibility.VISIBLE);
                out.light(Light.shadedLamp(1, 0, 0, 0, -1, 200, 8));
            });
        }));
        check(channel.get().supportsAdditiveLayers(), "feature negotiated");
        host.beginFrame();
        var group = host.capture(source()).claim();
        host.endFrame();
        host.configure(capabilities, false);
        check(!channel.get().supportsAdditiveLayers(), "capability refreshes on reconnect");
        var gate = new DynamicAdmission();
        check(gate.prepare(group, 24, 1, 0, false, false, t -> t instanceof Material.White ? 0 : -1).admitted()
                && gate.omittedLayers() && gate.omittedLights() && gate.additiveTexture(0) < 0,
                "old peer retains the base without requesting an unsupported pass or emitting a light");
        check(gate.prepare(group, 47, 2, 1, true, true, t -> 0) == DynamicAdmission.Result.VERTEX_LIMIT,
                "additional pass charged to vertex budget");
        check(gate.prepare(group, 48, 1, 1, true, true, t -> 0) == DynamicAdmission.Result.INSTANCE_LIMIT,
                "additional pass charged to instance budget");
        check(gate.prepare(group, 48, 2, 1, true, true, t -> t instanceof Material.White ? 0 : -1)
                == DynamicAdmission.Result.TEXTURE_PENDING,
                "unavailable additive texture defers whole submission");
        check(gate.deferred().equals(Map.of("unsupportedMaterial", 1L, "instanceLimit", 1L, "vertexLimit", 1L,
                "texturePending", 1L, "resourceMissing", 0L, "lightLimit", 0L, "unsupportedLights", 1L)),
                "distinct failure causes reported");
        check(gate.prepare(group, 48, 2, 1, true, true, t -> t instanceof Material.White ? 0 : 5).admitted(), "layer group admitted");
        var part = group.parts().get(0);
        var base = new DynamicGeometry(gate.texture(0), BLEND_MASKED, 4, DynamicSceneStream.encodeApiVertices(part.model()));
        var glow = DynamicSceneStream.additivePass(base, gate.additiveTexture(0), 0);
        check(glow.vertices() == base.vertices() && glow.texture() == 5 && glow.shaderKind() == DYNAMIC_SHADER_ADDITIVE
                && glow.blend() == (BLEND_ALPHA | DYNAMIC_NO_SHADOW | 1 << DYNAMIC_SORT_LAYER_SHIFT),
                "unlit additive pass shares the encoded vertices");
        ByteBuffer encoded = glow.encode(1, DYNAMIC_WORLD, 2);
        check(encoded.get(5 + DYNAMIC_MESH_HEADER_BYTES) == DYNAMIC_SHADER_ADDITIVE
                && encoded.getInt(6 + DYNAMIC_MESH_HEADER_BYTES) == DYNAMIC_WHITE,
                "existing shader extension carries additive mode without a portal texture");
        try (var selector = Selector.open()) {
            var connection = connection(selector);
            var stream = new DynamicSceneStream.Stream(DYNAMIC_WORLD, 48, 30);
            int first = 0, second = 0;
            for (int frame = 1; frame <= 2; frame++) {
                stream.begin(frame, frame == 1 ? null : new FrameStamp(0, 4567, 10_000_000));
                var moved = new TranslatorHost.Part(part.scope(), part.localId(), part.name(), part.model(),
                        PartPose.at(frame, 0, 0), part.visibility(), false);
                stream.addApi(moved, base);
                stream.addApi(moved, glow);
                stream.publish(connection, 1, 0);
                var transfer = takeTransfer(connection, DYNAMIC_WORLD);
                check(transfer.size() == (frame == 1 ? 3 : 1), "two meshes upload once");
                ByteBuffer batch = transfer.get(transfer.size() - 1);
                int end = 5 + DYNAMIC_BATCH_HEADER_BYTES + 2 * DYNAMIC_INSTANCE_BYTES;
                check(batch.limit() == end + (frame == 1 ? 0 : 20), "optional world clock follows all instances");
                if (frame == 2) {
                    check(batch.getInt(end) == 0 && batch.getLong(end + 4) == 4567 && batch.getLong(end + 12) == 10_000_000,
                            "ordinary pose batches carry QPC without claiming a profiling request");
                }
                int offset = 5 + DYNAMIC_BATCH_HEADER_BYTES + 4;
                int a = batch.getInt(offset), b = batch.getInt(offset + DYNAMIC_INSTANCE_BYTES);
                check(a != 0 && b != 0 && a != b && (frame == 1 || (a == first && b == second)),
                        "two stable tracking IDs across pose changes");
                first = a;
                second = b;
            }
        }
    }

    private static void ordering() throws Exception {
        try (var selector = Selector.open()) {
            var connection = connection(selector);
            var stream = new DynamicSceneStream.Stream(DYNAMIC_WORLD, MAX_DYNAMIC_WORLD_VERTICES, 30);
            var lights = List.of(new ApiLight(7, 0, 0, 0xFFFFFF, 0, 4, 5, 6, 1200, 8, 1,
                    (byte) 0, (byte) 0, (byte) 0, 0, 0));
            var model = new Model(new Mesh.Builder(Mesh.Topology.QUADS).box(-1, -1, -1, 1, 1, 1, -1).build(),
                    Material.opaque(new Material.White()));
            var mesh = new DynamicGeometry(DYNAMIC_WHITE, BLEND_MASKED, 4, DynamicSceneStream.encodeApiVertices(model));
            stream.begin(1, null);
            stream.add(List.of(mesh), net.minecraft.world.phys.Vec3.ZERO, 0);
            stream.publish(connection, 1, 0, lights);
            stream.begin(2, null);
            stream.publish(connection, 1, 0, List.of()); // The previous transfer is still queued.
            var batch = takeTransfer(connection, DYNAMIC_WORLD);
            check(batch.size() == 3 && batch.get(0).get(4) == DYNAMIC_MESH && batch.get(1).get(4) == INSTANCE_BATCH
                    && batch.get(2).equals(apiLights(1, lights)), "mesh, snapshot, lamps share one ordered transfer");
            stream.begin(3, null);
            stream.publish(connection, 1, 0, List.of());
            var clear = takeTransfer(connection, DYNAMIC_WORLD);
            check(clear.size() == 2 && clear.get(0).get(4) == INSTANCE_BATCH && clear.get(1).equals(apiLights(1, List.of())),
                    "rejected clear retries together with model removal");
            stream.begin(4, null);
            stream.publish(connection, 1, 0, lights);
            check(takeTransfer(connection, DYNAMIC_WORLD).equals(List.of(apiLights(1, lights))),
                    "light-only delta on unchanged geometry");
            stream.begin(5, null);
            stream.publish(connection, 1, 0, List.of());
            check(takeTransfer(connection, DYNAMIC_WORLD).equals(List.of(apiLights(1, List.of()))),
                    "light-only removal on unchanged geometry");
        }
    }

    private static void lights() throws ReflectiveOperationException {
        var stream = new ApiLightStream();
        var source = source();
        var scope = new TranslatorHost.Scope("sample", 1, source.kind(), source.key());
        Light point = Light.shadedLamp(1, 4, 5, 6, 0xFF112233, 1200, 8);
        var lamp = new TranslatorHost.Lamp(scope, point);
        var selected = stream.select(List.of(lamp, lamp), 0, 0, 0, MAX_API_LIGHTS);
        check(selected.size() == 1 && selected.get(0).id() > 0, "explicit light identity deduplicates and stays positive");
        check(selected.equals(stream.select(List.of(lamp), 0, 0, 0, MAX_API_LIGHTS)), "stable light ID");
        int id = selected.get(0).id();
        ByteBuffer wire = apiLights(source.scene(), List.of(new ApiLight(id, 0, point.flags(), point.rgb(), 0,
                point.x(), point.y(), point.z(), point.intensityLumens(), point.radiusBlocks(), point.sourceRadiusCm(),
                (byte) 0, (byte) 0, (byte) 0, 0, 0)));
        check(wire.remaining() == 5 + API_LIGHTS_HEADER_BYTES + API_LIGHT_RECORD_BYTES && wire.get(4) == API_LIGHTS
                && wire.getInt(5) == source.scene() && wire.getInt(11) == id && wire.get(17) == 0x11, "light wire");
        var model = new Model(new Mesh.Builder(Mesh.Topology.QUADS).box(-1, -1, -1, 1, 1, 1, -1).build(),
                Material.opaque(new Material.White()));
        var inside = new TranslatorHost.Part(scope, 1, "", model, PartPose.at(4, 5, 6), Visibility.VISIBLE, false);
        var nearby = new TranslatorHost.Part(scope, 2, "", model, PartPose.at(7, 5, 6), Visibility.VISIBLE, false);
        var outside = new TranslatorHost.Part(scope, 3, "", model, PartPose.at(20, 5, 6), Visibility.VISIBLE, false);
        check(TranslatorHost.enclosesAnyLight(inside, List.of(lamp))
                        && !TranslatorHost.enclosesAnyLight(nearby, List.of(lamp))
                        && !TranslatorHost.enclosesAnyLight(outside, List.of(lamp)),
                "shade geometry containment");
        var tiny = new TranslatorHost.Lamp(scope, Light.shadedLamp(2, 4, 5, 6, 0xFFFFFF, 120, 0.5f));
        var distant = new TranslatorHost.Lamp(scope, Light.shadedLamp(3, 14, 5, 6, 0xFFFFFF, 120, 8));
        var nextId = ApiLightStream.class.getDeclaredField("nextId");
        nextId.setAccessible(true);
        nextId.setInt(stream, Integer.MAX_VALUE);
        var wrapped = stream.select(List.of(tiny, lamp, distant), 0, 0, 0, MAX_API_LIGHTS);
        check(wrapped.size() == 3 && wrapped.contains(selected.get(0))
                        && wrapped.stream().allMatch(entry -> entry.id() > 0)
                        && wrapped.stream().map(ApiLightStream.Entry::id).distinct().count() == 3,
                "explicit lights keep distinct positive IDs across rollover");
        check(!TranslatorHost.enclosesAnyLight(inside, List.of())
                        && !TranslatorHost.enclosesAnyLight(inside, List.of(tiny, distant))
                        && TranslatorHost.enclosesAnyLight(inside, List.of(tiny, distant, lamp)),
                "test each light's radius and position against the same shade bounds");
        check((DynamicSceneStream.apiBlend(model.material(), true, true, true) & DYNAMIC_NO_SHADOW) != 0, "shadow wire flag");
        ByteBuffer encoded = DynamicSceneStream.encodeApiVertices(model);
        check(encoded.remaining() == model.mesh().vertices().size() * DYNAMIC_VERTEX_BYTES, "encoded vertex buffer size");
        for (int i = 0; i < model.mesh().vertices().size(); i++) {
            int base = i * DYNAMIC_VERTEX_BYTES;
            check(encoded.get(base + 28) == (byte) 0xA0 && encoded.get(base + 29) == 0,
                    "neutral overlay 0xA0 and zero glint on API vertices");
        }
    }

    private static void textures() throws Exception {
        var merged = DirtyRectMerger.merge(100, 100, List.of(new Rect(0, 0, 2, 2), new Rect(2, 0, 2, 2)));
        check(merged.equals(List.of(new Rect(0, 0, 4, 2))), "adjacent dirty rectangles");
        check(DirtyRectMerger.merge(10, 10, List.of(new Rect(0, 0, 10, 7))).equals(List.of(new Rect(0, 0, 10, 10))),
                "large area becomes full texture");
        var pending = new ArrayDeque<>(List.of(new Rect(0, 0, 1024, 256)));
        int rows = 0;
        while (!pending.isEmpty()) {
            var slice = DirtyRectMerger.takeSlice(pending);
            check(slice.size() == 1 && slice.get(0).y() == rows, "continuous patch slices");
            rows += slice.get(0).height();
            check(slice.get(0).height() * 4096 + 25 <= DirtyRectMerger.PATCH_BYTES_PER_FRAME, "256 KiB budget");
        }
        check(rows == 256, "no lost rows");

        try (var selector = Selector.open()) {
            // Exercise the production texture stream and EOF transitions without opening game/GPU or native mappings.
            var connection = connection(selector);
            var stream = new DynamicTextureStream();
            var texture = new DynamicTexture(2, 2);
            texture.clear(0x12345678);
            stream.beginCapture(connection, 1);
            check(stream.useManaged(texture) < 0, "wait for initial upload");
            stream.flush(null, connection, 7, 1, t -> true);
            ByteBuffer upload = takeTexturePacket(connection);
            check(upload.get(4) == DYNAMIC_TEXTURE_ROWS && upload.getInt(9) == 2 && upload.get(21) == 0x78, "direct BGRA rows");
            stream.beginCapture(connection, 2);
            check(stream.useManaged(texture) == 2, "ID live after upload leaves queue");
            texture.writeArgbRect(1, 1, 1, 1, new int[]{0xFF112233});
            stream.flush(null, connection, 7, 2, t -> true);
            ByteBuffer patch = takeTexturePacket(connection);
            check(patch.get(4) == ATLAS_PATCH && patch.getShort(13) == 1 && patch.getShort(17) == 1
                    && patch.get(25) == 0x33 && patch.get(28) == (byte) 0xFF, "region patch wire");
            stream.flush(null, connection, 7, 2, t -> false);
            check(connection.canQueueDynamic(DYNAMIC_TEXTURE_TRANSFER), "protected texture survives release");
            stream.beginCapture(connection, 3);
            stream.flush(null, connection, 7, 3, t -> false);
            ByteBuffer evict = takeTexturePacket(connection);
            check(evict.get(4) == DYNAMIC_TEXTURE_EVICT && evict.getInt(9) == 2, "released texture is evicted");

            var large = new DynamicTexture(512, 512);
            stream.beginCapture(connection, 4);
            stream.useManaged(large);
            stream.flush(null, connection, 7, 4, t -> true);
            ByteBuffer partial = takeTexturePacket(connection);
            int pendingId = partial.getInt(9);
            check(partial.get(4) == DYNAMIC_TEXTURE_ROWS && partial.getShort(19) < 512, "initial rows are budgeted");
            stream.beginCapture(connection, 5);
            stream.flush(null, connection, 7, 5, t -> false);
            ByteBuffer cancel = takeTexturePacket(connection);
            check(cancel.get(4) == DYNAMIC_TEXTURE_ROWS && cancel.getInt(9) == pendingId && cancel.getLong(13) == 0,
                    "release cancels a partial base before evicting its ID");
            stream.flush(null, connection, 7, 6, t -> false);
            ByteBuffer retire = takeTexturePacket(connection);
            check(retire.get(4) == DYNAMIC_TEXTURE_EVICT && retire.getInt(9) == pendingId, "cancelled lease evicts");
        }
    }

    private static LocalTransport.Connection connection(Selector selector) throws Exception {
        var ctor = LocalTransport.Connection.class.getDeclaredConstructor(Selector.class, long.class,
                ControlSharedMemory.class, TerrainSharedMemory.class, boolean.class);
        ctor.setAccessible(true);
        return ctor.newInstance(selector, 0L, null, null, false);
    }

    private static List<ByteBuffer> takeTransfer(LocalTransport.Connection connection, int slot) throws Exception {
        var field = LocalTransport.Connection.class.getDeclaredField("dynamic");
        field.setAccessible(true);
        var slots = (AtomicReferenceArray<?>) field.get(connection);
        Object transfer = slots.getAndSet(slot, null);
        check(transfer != null, "expected queued transfer");
        var next = transfer.getClass().getDeclaredMethod("nextFrame");
        next.setAccessible(true);
        var hasMore = transfer.getClass().getDeclaredMethod("hasMore");
        hasMore.setAccessible(true);
        var frames = new java.util.ArrayList<ByteBuffer>();
        while ((boolean) hasMore.invoke(transfer)) frames.add((ByteBuffer) next.invoke(transfer));
        return frames;
    }

    private static ByteBuffer takeTexturePacket(LocalTransport.Connection connection) throws Exception {
        var frames = takeTransfer(connection, DYNAMIC_TEXTURE_TRANSFER);
        check(frames.size() == 1, "expected one queued texture packet");
        return frames.get(0);
    }

    private static TranslatorHost.Source source() {
        return new TranslatorHost.Source(Translator.Kind.BLOCK_ENTITY, TYPE, new Object(), new UUID(0, 1), 7, 0, 0, 0, 0);
    }

    private static VoxGlintTranslator mod(String id, int version, Consumer<VoxGlintRegistrar> registration) {
        return new VoxGlintTranslator() {
            public String id() { return id; }
            public ApiRange supportedApi() { return ApiRange.exact(version); }
            public void register(VoxGlintRegistrar registrar) { registration.accept(registrar); }
        };
    }

    private static void check(boolean condition, String label) {
        if (!condition) throw new AssertionError(label);
    }
}
