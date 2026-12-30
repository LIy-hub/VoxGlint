package dev.minecraftue.bridge;

import net.minecraft.client.particle.BubbleParticle;
import net.minecraft.client.particle.Particle;
import net.minecraft.client.particle.SplashParticle;
import net.minecraft.client.particle.SuspendedParticle;
import net.minecraft.client.particle.WaterDropParticle;
import net.minecraft.world.phys.Vec3;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;

import static dev.minecraftue.bridge.BridgeWire.*;

final class ParticleLightingContract {
    static void verify() {
        clusters();
        waterKinds(false);
        waterKinds(true);
        suspendedParticles();
        rainParticles();
        if ((ParticleLighting.tag(0xf000f0, 0xf000e0, false) >> 8 & 255) != 17) {
            throw new AssertionError("A one-level delta must not cause full emission");
        }
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.particleCapture = true;
        capture.remaining = 16;
        var sink = capture.new VertexSink(DYNAMIC_WHITE, BLEND_ALPHA, 4);
        capture.draws.add(sink);
        int[] packed = {
                ParticleLighting.tag(0xf000f0, 0xf000f0, false),
                ParticleLighting.tag(0xf000f0, 0xf000f0, true),
                ParticleLighting.tag(0x7000a0, 0x700020, false),
                -1
        };
        for (int z = 0; z < packed.length; z++) {
            for (int i = 0; i < 4; i++) {
                sink.addVertex(i & 1, i >> 1, z);
                if (packed[z] >= 0) sink.setUv2(packed[z] & 65535, packed[z] >>> 16);
            }
        }
        var data = capture.finishGeometry(0).get(0).vertices();
        int[] expectedLight = {255, 255, 0x7a, 0};
        int[] expectedGlow = {0, 255, 136, 0};
        for (int i = 0; i < 16; i++) {
            int offset = i * DYNAMIC_VERTEX_BYTES;
            int z = (int) data.getFloat(offset + 8);
            if (z != 3 - i / 4 || (data.get(offset + 27) & 255) != expectedLight[z]
                    || (data.get(offset + 29) & 255) != expectedGlow[z]) {
                throw new AssertionError("Particle light, emission or ordering at vertex " + i);
            }
        }
    }

    private static void suspendedParticles() {
        int light = ParticleLighting.tag(0x7000a0, 0x700020, false);
        int marker = ParticleLighting.tagWater(light, SuspendedParticle.class);
        if ((marker >>> 24) != ParticleLighting.SUSPENDED || (marker & 0xffffff) != light) {
            throw new AssertionError("Suspended particle did not preserve the light lanes");
        }
        for (int test = 0; test < 7; test++) {
            var capture = new DynamicMeshCapture(new DynamicTextureStream());
            capture.particleCapture = true;
            capture.waterParticleKinds = test != 1;
            capture.submergedCamera = test != 2;
            capture.remaining = 8;
            var sink = capture.new VertexSink(DYNAMIC_WHITE, BLEND_ALPHA, 4);
            capture.draws.add(sink);
            float distance = test == 4 ? 12f : test == 5 ? 0f : .2f;
            for (int i = 0; i < 4; i++) {
                sink.addVertex(i == 1 || i == 2 ? .04f : -.04f, i >= 2 ? .04f : -.04f, distance);
                int packed = (test == 3 && i == 1) || test == 6 ? light : marker;
                sink.setUv2(packed & 65535, packed >>> 16);
                sink.setUv1(4, 10);
            }
            var data = capture.finishGeometry(0).get(0).vertices();
            float edge = data.getFloat(DYNAMIC_VERTEX_BYTES) - data.getFloat(0);
            if (!Float.isFinite(edge) || (test == 0 ? edge <= .0038f || edge > .00401f :
                    test == 4 ? edge < .075f || edge >= .08f :
                    test == 5 ? edge != 0f : edge != .08f)) {
                throw new AssertionError("Suspended particle size " + test + " " + edge);
            }
            for (int i = 0; i < 4; i++) {
                int p = i * DYNAMIC_VERTEX_BYTES;
                if (data.getFloat(p + 8) != distance || Math.abs(data.getFloat(p)) != .5f * edge
                        || Math.abs(data.getFloat(p + 4)) != .5f * edge
                        || (data.get(p + 27) & 255) != 0x7a || (data.get(p + 28) & 255) != 0xa4
                        || (data.get(p + 29) & 255) != 136) {
                    throw new AssertionError("Suspension changed the center, light, overlay or emission");
                }
            }
        }
    }

    private static void rainParticles() {
        int light = ParticleLighting.tag(0x7000a0, 0x700020, false);
        int rain = ParticleLighting.tagWater(light, WaterDropParticle.class);
        int splash = ParticleLighting.tagWater(light, SplashParticle.class);
        if ((rain >>> 24) != ParticleLighting.RAIN || (rain & 0xffffff) != light)
            throw new AssertionError("Rain marker damaged light lanes");
        for (boolean capable : new boolean[]{false, true}) {
            var capture = new DynamicMeshCapture(new DynamicTextureStream());
            capture.particleCapture = true;
            capture.waterParticleKinds = capable;
            capture.remaining = 16;
            var sink = capture.new VertexSink(DYNAMIC_WHITE, BLEND_MASKED, 4);
            capture.draws.add(sink);
            // Emit matching, mixed, entry and untagged quads through the same sink.
            for (int quad = 0; quad < 4; quad++) {
                for (int i = 0; i < 4; i++) {
                    int marker = quad == 0 || (quad == 1 && i != 1) ? rain : quad == 2 ? splash : light;
                    sink.addVertex((i & 1) == 0 ? -.1f : .1f, i < 2 ? -.1f : .1f, quad + 1);
                    sink.setUv(i & 1, i >> 1);
                    sink.setUv2(marker & 65535, marker >>> 16);
                    sink.setUv1(4, 10);
                }
            }
            var data = capture.finishGeometry(0).get(0).vertices();
            for (int i = 0; i < 16; i++) {
                int p = i * DYNAMIC_VERTEX_BYTES;
                int quad = i / 4;
                float half = capable && quad == 0 ? .006f : .1f;
                float tolerance = capable && quad == 0 ? .00002f : 0;
                int expectedOverlay = capable && quad == 2 ? ParticleLighting.SPLASH : 0xa4;
                if (!(Math.abs(data.getFloat(p) - ((i & 1) == 0 ? -half : half)) <= tolerance)
                        || !(Math.abs(data.getFloat(p + 4) - ((i & 2) == 0 ? -half : half)) <= tolerance)
                        || data.getFloat(p + 8) != quad + 1
                        || data.getFloat(p + 12) != (i & 1) || data.getFloat(p + 16) != ((i >> 1) & 1)
                        || data.getInt(p + 20) != -1 || (data.get(p + 27) & 255) != 0x7a
                        || (data.get(p + 28) & 255) != expectedOverlay || (data.get(p + 29) & 255) != 136)
                    throw new AssertionError("Rain sprite size, UV, colour, light, overlay or emission at " + i);
            }
        }
    }

    private static void waterKinds(boolean capable) {
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.particleCapture = true;
        capture.waterParticleKinds = capable;
        int[] kinds = { ParticleLighting.SPLASH, ParticleLighting.BUBBLE, 0, 0, 0 };
        Class<?>[] types = { SplashParticle.class, BubbleParticle.class, Particle.class,
                WaterDropParticle.class.getSuperclass(), BubbleParticle.class.getSuperclass() };
        int[] overlay = { 0xa0, 0xa0, 0xa0, 0xb1, 0xb2 };
        capture.remaining = kinds.length * 4;
        var sink = capture.new VertexSink(DYNAMIC_WHITE, BLEND_ALPHA, 4);
        capture.draws.add(sink);
        int light = ParticleLighting.tag(0x7000a0, 0x700020, false);
        for (int z = 0; z < kinds.length; z++) {
            int packed = ParticleLighting.tagWater(light, types[z]);
            if ((packed >>> 24) != kinds[z] || (packed & 0xffffff) != light) {
                throw new AssertionError("Wrong particle marker or damaged light lanes at " + z);
            }
            for (int i = 0; i < 4; i++) {
                sink.addVertex(i & 1, i >> 1, z);
                sink.setUv2(packed & 65535, packed >>> 16);
                sink.setUv1(overlay[z] & 15, overlay[z] >>> 4);
            }
        }
        var part = capture.finishGeometry(0).get(0);
        var packet = part.encode(1, DYNAMIC_PARTICLES, 1, capable);
        int topologyByte = 5 + 4 + 1 + 4 + 4 + 1;
        if ((packet.get(topologyByte) & 255) != (capable ? 0x84 : 4)
                || part.encode(1, DYNAMIC_WORLD, 1, capable).get(topologyByte) != 4
                || part.encode(1, DYNAMIC_PARTICLES, 1).get(topologyByte) != 4
                || packet.remaining() != 5 + DYNAMIC_MESH_HEADER_BYTES + kinds.length * 4 * DYNAMIC_VERTEX_BYTES) {
            throw new AssertionError("Only negotiated particle quads may use the water kind encoding");
        }
        var data = part.vertices();
        for (int i = 0; i < kinds.length * 4; i++) {
            int offset = i * DYNAMIC_VERTEX_BYTES;
            int z = kinds.length - 1 - i / 4;
            int meta = !capable ? overlay[z] : kinds[z] != 0 ? kinds[z] : 0xa0 | (overlay[z] & 15);
            if ((data.get(offset + 27) & 255) != 0x7a || (data.get(offset + 28) & 255) != meta
                    || (data.get(offset + 29) & 255) != 136) {
                throw new AssertionError("Particle type must survive sorting without changing sky or emission: " + i);
            }
        }
    }

    private static DynamicGeometry quad(float x, float size, int glow, int blend) {
        ByteBuffer b = ByteBuffer.allocate(4 * DYNAMIC_VERTEX_BYTES);
        for (int i = 0; i < 4; i++) {
            int u = i == 1 || i == 2 ? 1 : 0, v = i / 2;
            b.putFloat(x + (u - .5f) * size).putFloat((v - .5f) * size).putFloat(2)
                    .putFloat(u).putFloat(v).putInt(-1).putInt(255).put((byte)0).put((byte)glow);
        }
        return new DynamicGeometry(2, blend, 4, b.flip());
    }

    private static void clusters() {
        var tex = new EmissionClusters.Swatch(2, 2, 2);
        var row = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN);
        row.putInt(4, 0xff00aaff).putInt(8, 0xff00aaff);
        tex.rows(row, 4, 0, 1);
        tex.rows(row, 4, 1, 1);
        int[] swatchReads = {0};
        var cluster = new EmissionClusters(id -> {
            ++swatchReads[0];
            return tex;
        });
        var lights = new ArrayList<ApiLight>();
        var large = quad(0, 8, 255, BLEND_ALPHA);
        long now = 1_000_000_000L;
        cluster.particles(List.of(large), Vec3.ZERO, now);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (cluster.enabled() || !lights.isEmpty() || swatchReads[0] != 0)
            throw new AssertionError("Automatic lights must stay idle until enabled by the viewer");
        if (!cluster.setEnabled(true) || cluster.setEnabled(true))
            throw new AssertionError("Only a policy transition should force world capture");
        cluster.particles(List.of(quad(0,1,0,BLEND_ADD), quad(0,1,255,PARTICLE_NO_DEPTH_TEST),
                quad(14,1,255,BLEND_ALPHA)), Vec3.ZERO, now);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (!lights.isEmpty()) throw new AssertionError("Additive, overlay or distant particle became a lamp");
        cluster.particles(List.of(large, large, quad(-.1f, 1, 255, BLEND_ALPHA)), Vec3.ZERO, now);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (lights.size() != 1 || lights.get(0).lightId() >= 0 || lights.get(0).rgb() != 0x00aaff)
            throw new AssertionError("Large sprites must merge across cell boundaries and retain colour");
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (lights.size() != 1) throw new AssertionError("Duplicated existing light");
        int stableId = lights.get(0).lightId();
        lights.clear();
        // A hitch must not drop the light if a fresh sample exists in the resumed frame.
        now += 800_000_000L;
        cluster.particles(List.of(large), Vec3.ZERO, now);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (lights.size() != 1 || lights.get(0).lightId() != stableId)
            throw new AssertionError("Fresh particle track lost after hitch");
        lights.clear();
        cluster.appendTo(lights, Vec3.ZERO, 1, now + 149_999_999L);
        if (lights.size() != 1) throw new AssertionError("Fresh particle sample expired early");
        lights.clear();
        now += 150_000_000L;
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (!lights.isEmpty()) throw new AssertionError("Stalled particle stream kept a stale light");
        var spread = new ArrayList<DynamicGeometry>();
        for (int i = -10; i <= 10; i += 2) spread.add(quad(i, 1, 255, BLEND_ALPHA));
        cluster.particles(spread, Vec3.ZERO, now);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (lights.size() != 4 || lights.stream().map(ApiLight::lightId).distinct().count() != 4)
            throw new AssertionError("Automatic light budget or identity");
        lights.clear();
        if (!cluster.setEnabled(false) || cluster.setEnabled(false))
            throw new AssertionError("Downgrade should disable collection once");
        int reads = swatchReads[0];
        var explicit = new ApiLight(17, 0, 0, 0xffffff, 0, 8, 0, 0, 100, 3, 18,
                (byte) 0, (byte) 0, (byte) 0, 0, 0);
        lights.add(explicit);
        cluster.particles(List.of(large), Vec3.ZERO, now);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (!lights.equals(List.of(explicit)) || swatchReads[0] != reads)
            throw new AssertionError("Downgrade must preserve explicit lights and skip automatic collection");
        lights.clear();
        cluster.setEnabled(true);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (!lights.isEmpty()) throw new AssertionError("Re-enabled stale particle lights");
        cluster.particles(List.of(large), Vec3.ZERO, now);
        cluster.appendTo(lights, Vec3.ZERO, 1, now);
        if (lights.size() != 1) throw new AssertionError("Fresh particle lighting did not resume");
        lights.clear();
        cluster.appendTo(lights, Vec3.ZERO, 2, now);
        if (!lights.isEmpty()) throw new AssertionError("Leaked particle light into another scene");
    }
}
