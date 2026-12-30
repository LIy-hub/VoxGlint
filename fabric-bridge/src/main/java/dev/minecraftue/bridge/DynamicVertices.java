package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.minecraftue.bridge.diag.MissedCaptureTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.OverlayTexture;
import net.minecraft.resources.Identifier;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4f;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

import static dev.minecraftue.bridge.BridgeWire.*;
import static dev.minecraftue.bridge.diag.MissedCaptureTracker.Reason.*;

/** Shared vertex budget, geometry validation and packing for immediate and submitted draws. */
abstract class DynamicVertices {
    static final float MAX_LOCAL_POSITION = 128.0f;
    static final float MAX_UV = 1024.0f;
    static final int QUADS = 4;
    static final int LINES = 7;
    static final int LINE_STRIP = 8;
    static final int NORMAL_OFFSET = 24;
    static final int EFFECTS_OFFSET = 28;
    // Physical normal offsets in Minecraft blocks (1 block = 100 cm) replicating vanilla depth bias and layering.
    static final float TEXT_BASE_OFFSET = 0.0005f;
    static final float TEXT_POLYGON_OFFSET = 0.0020f;
    static final float TEXT_SEE_THROUGH_OFFSET = 0.0015f;
    static final float DECAL_EQUAL_OFFSET = 0.0016f;
    static final float LAYERING_Z_OFFSET = 0.0008f;
    static final float LAYERING_FORWARD_OFFSET = 0.0015f;
    static final float BANNER_PATTERN_OFFSET = 0.0008f;
    static final float EYES_OVERLAY_OFFSET = 0.0008f;
    static final float COPLANAR_STEP = 0.0006f;
    static final int MAX_COPLANAR_STACK = 8;
    final Map<Long, Integer> coplanarStacks = new HashMap<>();
    final List<VertexSink> draws = new ArrayList<>();
    final List<VertexSink> foilDraws = new ArrayList<>();
    final List<LineSink> lineDraws = new ArrayList<>();
    final VertexSink discard = new VertexSink(-1, BLEND_MASKED, 0);
    final DynamicTextureStream textures;
    Minecraft minecraft;
    boolean particleCapture;
    boolean waterParticleKinds;
    boolean submergedCamera;
    boolean submergedItem;
    boolean dynamicRenderStates;
    boolean dynamicSpecialMaterials;
    int blockEmission;
    int remaining;
    int remainingFoil;
    Vec3 eyeInSpace = Vec3.ZERO;

    void setDynamicRenderStates(boolean enabled) {
        dynamicRenderStates = enabled;
    }

    void setDynamicSpecialMaterials(boolean enabled) {
        dynamicSpecialMaterials = enabled;
    }

    DynamicVertices(DynamicTextureStream textures) {
        this.textures = textures;
    }

    final List<DynamicGeometry> finishGeometry(int glint) {
        for (LineSink line : lineDraws) line.flushVertex();
        Set<Long> foilQuads = foilDraws.isEmpty() ? Set.of() : new HashSet<>();
        for (VertexSink foil : foilDraws) foil.collectFoil(foilQuads);
        List<DynamicGeometry> result = new ArrayList<>(draws.size());
        for (VertexSink draw : draws) draw.finish(result, foilQuads, glint);
        return result;
    }

    final void clearGeometry() {
        coplanarStacks.clear();
        draws.clear();
        foilDraws.clear();
        lineDraws.clear();
        eyeInSpace = Vec3.ZERO;
        minecraft = null;
        particleCapture = false;
    }

    final VertexSink createSink(Identifier location, int blend, int topology) {
        return createSink(location, null, DYNAMIC_SHADER_STANDARD, blend, topology, 0.0f, false, null);
    }

    final VertexSink createSink(Identifier location, int blend, int topology, float surfaceOffset, boolean trackCoplanar) {
        return createSink(location, null, DYNAMIC_SHADER_STANDARD, blend, topology, surfaceOffset, trackCoplanar, null);
    }

    final VertexSink createSink(Identifier location, Identifier secondaryLocation, int shaderKind, int blend,
                                  int topology, float surfaceOffset, boolean trackCoplanar, Matrix4f uvMatrix) {
        if (remaining == 0 || draws.size() >= MAX_DYNAMIC_INSTANCES) {
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(remaining == 0 ? VERTEX_LIMIT : INSTANCE_LIMIT, location, 1);
            }
            return discard;
        }
        int texture = textures.use(minecraft, location);
        int secondaryTexture = secondaryLocation == null ? DYNAMIC_WHITE : textures.use(minecraft, secondaryLocation);
        if (texture < 0 || secondaryTexture < 0) {
            if (MissedCaptureTracker.hooksEnabled) {
                MissedCaptureTracker.note(TEXTURE_UNAVAILABLE, texture < 0 ? location : secondaryLocation, 1);
            }
            return discard;
        }
        var sink = new VertexSink(texture, secondaryTexture, shaderKind, blend, topology, false,
                surfaceOffset, trackCoplanar, uvMatrix);
        draws.add(sink);
        return sink;
    }

    private record LineVertex(Vec3 position, int color, float width) {}

    final class LineSink extends BridgeVertexConsumer {
        private final VertexSink out;
        private final boolean strip;
        private LineVertex previous;
        private Vec3 position;
        private int color;
        private float width;

        LineSink(VertexSink out, boolean strip) {
            this.out = out;
            this.strip = strip;
        }

        @Override
        public VertexConsumer addVertex(float x, float y, float z) {
            flushVertex();
            position = new Vec3(x, y, z);
            color = -1;
            width = 1.0f;
            return this;
        }

        @Override
        public VertexConsumer setColor(int r, int g, int b, int a) {
            return setColor((a << 24) | (r << 16) | (g << 8) | b);
        }

        @Override public VertexConsumer setColor(int argb) { color = argb; return this; }
        @Override public VertexConsumer setUv(float u, float v) { return this; }
        @Override public VertexConsumer setUv1(int u, int v) { return this; }
        @Override public VertexConsumer setUv2(int u, int v) { return this; }
        @Override public VertexConsumer setNormal(float x, float y, float z) { return this; }
        @Override public VertexConsumer setLineWidth(float pixels) { width = pixels; return this; }

        @Override
        void flushVertex() {
            if (position == null) {
                return;
            }
            var next = new LineVertex(position, color, width);
            position = null;
            if (previous != null) {
                emit(previous, next);
                previous = strip ? next : null;
            } else {
                previous = next;
            }
        }

        private void emit(LineVertex a, LineVertex b) {
            Vec3 direction = b.position.subtract(a.position);
            if (remaining < QUADS || out.count + (out.open ? 1 : 0) + QUADS > out.limit ||
                    !(direction.lengthSqr() >= 1.0e-8) || !validLinePoint(a.position) || !validLinePoint(b.position)) {
                if (MissedCaptureTracker.hooksEnabled && (remaining < QUADS || out.count + (out.open ? 1 : 0) + QUADS > out.limit)) {
                    MissedCaptureTracker.note(VERTEX_LIMIT, "line vertices", QUADS);
                }
                return;
            }
            Vec3 facing = eyeInSpace.subtract(a.position.lerp(b.position, 0.5));
            Vec3 side = direction.cross(facing).normalize();
            if (side.lengthSqr() < 0.5) {
                Vec3 up = Math.abs(direction.normalize().y) < 0.95 ? new Vec3(0, 1, 0) : new Vec3(1, 0, 0);
                side = direction.cross(up).normalize();
            }
            Vec3 normal = side.cross(direction).normalize();
            Vec3 da = side.scale(halfWidth(a.width));
            Vec3 db = side.scale(halfWidth(b.width));
            lineVertex(a, da, normal);
            lineVertex(a, da.reverse(), normal);
            lineVertex(b, db.reverse(), normal);
            lineVertex(b, db, normal);
        }

        private void lineVertex(LineVertex v, Vec3 offset, Vec3 normal) {
            Vec3 p = v.position.add(offset);
            out.addVertex((float) p.x, (float) p.y, (float) p.z);
            out.setColor(v.color);
            out.setNormal((float) normal.x, (float) normal.y, (float) normal.z);
        }

        private static boolean validLinePoint(Vec3 p) {
            double limit = MAX_LOCAL_POSITION - 0.05;
            return Math.abs(p.x) <= limit && Math.abs(p.y) <= limit && Math.abs(p.z) <= limit;
        }

        private static double halfWidth(float width) {
            return 0.005 * (Float.isFinite(width) ? BridgeMath.clamp(width, 0.75f, 4.0f) : 1.0f);
        }
    }

    final class VertexSink extends BridgeVertexConsumer {
        private final int texture;
        private final int secondaryTexture;
        private final int shaderKind;
        private final int blend;
        private final int topology;
        private final int limit;
        private final boolean foil;
        private final float surfaceOffset;
        private final boolean trackCoplanar;
        private final Matrix4f uvMatrix;
        private ByteBuffer bytes;
        private byte[] coplanarLayer;
        private boolean open;
        private boolean invalid;
        private boolean invalidPrimitive;
        private boolean primitiveHasNormal;
        private int count;
        private float x, y, z, u, v;
        private int color, light, overlay, particleEmission, waterKind;
        private float angularLimit, quadLimit;
        private byte nx, ny, nz;

        VertexSink(int texture, int blend, int topology) {
            this(texture, DYNAMIC_WHITE, DYNAMIC_SHADER_STANDARD, blend, topology, false, 0.0f, false, null);
        }

        VertexSink(int texture, int blend, int topology, boolean foil, float surfaceOffset, boolean trackCoplanar) {
            this(texture, DYNAMIC_WHITE, DYNAMIC_SHADER_STANDARD, blend, topology, foil, surfaceOffset, trackCoplanar, null);
        }

        VertexSink(int texture, int secondaryTexture, int shaderKind, int blend, int topology, boolean foil,
                   float surfaceOffset, boolean trackCoplanar, Matrix4f uvMatrix) {
            this.texture = texture;
            this.secondaryTexture = secondaryTexture;
            this.shaderKind = shaderKind;
            this.blend = blend;
            this.topology = topology;
            this.foil = foil;
            this.surfaceOffset = surfaceOffset;
            this.trackCoplanar = trackCoplanar && !particleCapture && !foil && topology == QUADS;
            this.uvMatrix = uvMatrix;
            limit = particleCapture && topology <= 4 ? MAX_PARTICLE_VERTICES : MAX_DYNAMIC_PART_VERTICES;
            bytes = texture < 0 ? null : ByteBuffer.allocate(16 * DYNAMIC_VERTEX_BYTES);
            coplanarLayer = this.trackCoplanar ? new byte[16] : null;
        }

        @Override
        public VertexConsumer addVertex(float x, float y, float z) {
            flushVertex();
            if (bytes != null && (foil ? remainingFoil : remaining) > 0 && count < limit) {
                if (foil) {
                    remainingFoil--;
                } else {
                    remaining--;
                }
                if ((topology == QUADS || topology == 3) && count % topology == 0) {
                    primitiveHasNormal = false;
                }
                open = true;
                this.x = x;
                this.y = y;
                this.z = z;
                u = v = 0;
                color = -1;
                light = particleCapture ? 0 : 0xff;
                particleEmission = waterKind = 0;
                angularLimit = 0;
                overlay = OverlayTexture.WHITE_OVERLAY_V << 4;
                nx = nz = 0;
                ny = 127;
            } else if (MissedCaptureTracker.hooksEnabled && bytes != null) {
                MissedCaptureTracker.note(VERTEX_LIMIT, foil ? "foil vertices" : "mesh vertices", 1);
            }
            return this;
        }

        @Override
        public VertexConsumer setColor(int r, int g, int b, int a) {
            return setColor((a << 24) | (r << 16) | (g << 8) | b);
        }

        @Override
        public VertexConsumer setColor(int argb) {
            color = argb;
            return this;
        }

        @Override
        public VertexConsumer setUv(float u, float v) {
            this.u = u;
            this.v = v;
            return this;
        }

        @Override
        public VertexConsumer setUv2(int block, int sky) {
            if (particleCapture) {
                int kind = (sky >>> 8) & 255;
                boolean water = kind == ParticleLighting.SPLASH || kind == ParticleLighting.BUBBLE;
                boolean ambient = kind == ParticleLighting.SUSPENDED;
                boolean rain = kind == ParticleLighting.RAIN;
                if (water || ambient || rain) sky &= 255;
                angularLimit = rain ? .012f : ambient && submergedCamera ? .020f : 0;
                waterKind = water && waterParticleKinds && topology == QUADS ? kind : 0;
                particleEmission = (block >>> 8) & 255;
                block &= 255;
            }
            light = (BridgeMath.clamp(sky >> 4, 0, 15) << 4) | BridgeMath.clamp(block >> 4, 0, 15);
            return this;
        }

        @Override
        public VertexConsumer setNormal(float x, float y, float z) {
            primitiveHasNormal = true;
            nx = packNormal(x);
            ny = packNormal(y);
            nz = packNormal(z);
            return this;
        }

        @Override
        public VertexConsumer setUv1(int u, int v) {
            overlay = BridgeMath.clamp(u, 0, 15) | (BridgeMath.clamp(v, 0, 15) << 4);
            // V=10 and V=11 both decode as no hurt flash. Escape custom
            // overlay values that would otherwise identify unrelated sprites.
            if (particleCapture && waterParticleKinds && topology == QUADS
                    && (overlay == ParticleLighting.SPLASH || overlay == ParticleLighting.BUBBLE)) {
                overlay -= 0x10;
            }
            return this;
        }

        @Override
        public VertexConsumer setLineWidth(float width) {
            return this;
        }

        @Override
        void flushVertex() {
            if (!open) {
                return;
            }
            open = false;
            float outU = u;
            float outV = v;
            if (uvMatrix != null) {
                outU = uvMatrix.m00() * u + uvMatrix.m10() * v + uvMatrix.m30();
                outV = uvMatrix.m01() * u + uvMatrix.m11() * v + uvMatrix.m31();
            }
            float maxPosition = particleCapture ? MAX_PARTICLE_LOCAL_POSITION : MAX_LOCAL_POSITION;
            if (!(Math.abs(x) <= maxPosition && Math.abs(y) <= maxPosition && Math.abs(z) <= maxPosition
                    && (foil || (Math.abs(outU) <= MAX_UV && Math.abs(outV) <= MAX_UV)))) {
                if ((particleCapture || foil) && topology <= 4) {
                    invalidPrimitive = true;
                } else {
                    invalid = true;
                }
            }
            if (!invalid) {
                if (!bytes.hasRemaining()) {
                    ByteBuffer grown = ByteBuffer.allocate(bytes.capacity() * 2);
                    grown.put(bytes.flip());
                    bytes = grown;
                }
                bytes.putFloat(x).putFloat(y).putFloat(z).putFloat(outU).putFloat(outV)
                        .put((byte) (color >>> 16)).put((byte) (color >>> 8)).put((byte) color).put((byte) (color >>> 24))
                        .put(nx).put(ny).put(nz).put((byte) light)
                        .put((byte) (waterKind != 0 ? waterKind : overlay)).put((byte) particleEmission);
                count++;
                if (particleCapture && waterParticleKinds && topology == QUADS) {
                    // One complete sprite with four matching tags. Never resize a mixed quad.
                    int corner = (count - 1) % QUADS;
                    if (corner == 0) quadLimit = angularLimit;
                    else if (angularLimit != quadLimit) quadLimit = 0;
                    if (corner == QUADS - 1 && quadLimit > 0 && !invalidPrimitive)
                        limitParticleSize(count - QUADS, quadLimit);
                }
                if (invalidPrimitive && count % topology == 0) {
                    count -= topology;
                    bytes.position(count * DYNAMIC_VERTEX_BYTES);
                    invalidPrimitive = false;
                    primitiveHasNormal = false;
                } else if (!particleCapture && !foil && (topology == QUADS || topology == 3) && count % topology == 0) {
                    finalizePrimitive(count - topology);
                }
            }
        }

        // Vanilla rain splashes contain 1–3 opaque blue texels on an 8x8 sprite.
        // Bound each to ~1.5 mrad near the camera without tinting the particle
        // atlas shared with entry splashes. Preserve UVs, light and distant falloff.
        // Both capture paths emit vertices relative to the extraction camera.
        private void limitParticleSize(int first, float radians) {
            int a = first * DYNAMIC_VERTEX_BYTES;
            int b = a + DYNAMIC_VERTEX_BYTES;
            int c = b + DYNAMIC_VERTEX_BYTES;
            int d = c + DYNAMIC_VERTEX_BYTES;
            float cx = .25f * (bytes.getFloat(a) + bytes.getFloat(b) + bytes.getFloat(c) + bytes.getFloat(d));
            float cy = .25f * (bytes.getFloat(a + 4) + bytes.getFloat(b + 4) + bytes.getFloat(c + 4) + bytes.getFloat(d + 4));
            float cz = .25f * (bytes.getFloat(a + 8) + bytes.getFloat(b + 8) + bytes.getFloat(c + 8) + bytes.getFloat(d + 8));
            float dx = bytes.getFloat(a) - bytes.getFloat(b);
            float dy = bytes.getFloat(a + 4) - bytes.getFloat(b + 4);
            float dz = bytes.getFloat(a + 8) - bytes.getFloat(b + 8);
            float edge2 = dx * dx + dy * dy + dz * dz;
            float limit2 = radians * radians * (cx * cx + cy * cy + cz * cz);
            if (edge2 <= 0.0f) return;
            float scale = (float) Math.sqrt(limit2 / (edge2 + limit2));
            for (int p = a; p <= d; p += DYNAMIC_VERTEX_BYTES) {
                bytes.putFloat(p, cx + (bytes.getFloat(p) - cx) * scale);
                bytes.putFloat(p + 4, cy + (bytes.getFloat(p + 4) - cy) * scale);
                bytes.putFloat(p + 8, cz + (bytes.getFloat(p + 8) - cz) * scale);
            }
        }

        private void finalizePrimitive(int first) {
            int o0 = first * DYNAMIC_VERTEX_BYTES;
            int o1 = (first + 1) * DYNAMIC_VERTEX_BYTES;
            int o2 = (first + 2) * DYNAMIC_VERTEX_BYTES;
            float x0 = bytes.getFloat(o0), y0 = bytes.getFloat(o0 + 4), z0 = bytes.getFloat(o0 + 8);
            float ax = bytes.getFloat(o1) - x0, ay = bytes.getFloat(o1 + 4) - y0, az = bytes.getFloat(o1 + 8) - z0;
            float bx = bytes.getFloat(o2) - x0, by = bytes.getFloat(o2 + 4) - y0, bz = bytes.getFloat(o2 + 8) - z0;
            float gnx = ay * bz - az * by;
            float gny = az * bx - ax * bz;
            float gnz = ax * by - ay * bx;
            float lenSq = gnx * gnx + gny * gny + gnz * gnz;
            if (lenSq < 1.0e-12f && topology == QUADS) {
                int o3 = (first + 3) * DYNAMIC_VERTEX_BYTES;
                float cx = bytes.getFloat(o3) - x0, cy = bytes.getFloat(o3 + 4) - y0, cz = bytes.getFloat(o3 + 8) - z0;
                gnx = by * cz - bz * cy;
                gny = bz * cx - bx * cz;
                gnz = bx * cy - by * cx;
                lenSq = gnx * gnx + gny * gny + gnz * gnz;
            }
            if (lenSq >= 1.0e-12f) {
                float inv = (float) (1.0 / Math.sqrt(lenSq));
                gnx *= inv;
                gny *= inv;
                gnz *= inv;
                if (!primitiveHasNormal) {
                    byte pnx = packNormal(gnx);
                    byte pny = packNormal(gny);
                    byte pnz = packNormal(gnz);
                    for (int i = first; i < first + topology; i++) {
                        int nOffset = i * DYNAMIC_VERTEX_BYTES + NORMAL_OFFSET;
                        bytes.put(nOffset, pnx).put(nOffset + 1, pny).put(nOffset + 2, pnz);
                    }
                }
            }
            if (trackCoplanar) {
                int quadIndex = first / QUADS;
                if (quadIndex >= coplanarLayer.length) {
                    coplanarLayer = Arrays.copyOf(coplanarLayer, coplanarLayer.length * 2);
                }
                int nOffset = o0 + NORMAL_OFFSET;
                float fnx = bytes.get(nOffset) / 127.0f;
                float fny = bytes.get(nOffset + 1) / 127.0f;
                float fnz = bytes.get(nOffset + 2) / 127.0f;
                long key = coplanarQuadKey(first, fnx, fny, fnz);
                int stack = coplanarStacks.merge(key, 1, Integer::sum) - 1;
                coplanarLayer[quadIndex] = (byte) Math.min(stack, MAX_COPLANAR_STACK);
            }
            primitiveHasNormal = false;
        }

        private long coplanarQuadKey(int first, float fnx, float fny, float fnz) {
            int[] qx = new int[QUADS];
            int[] qy = new int[QUADS];
            int[] qz = new int[QUADS];
            int start = 0;
            for (int i = 0; i < QUADS; i++) {
                int offset = (first + i) * DYNAMIC_VERTEX_BYTES;
                qx[i] = Math.round(bytes.getFloat(offset) * 10000.0f);
                qy[i] = Math.round(bytes.getFloat(offset + 4) * 10000.0f);
                qz[i] = Math.round(bytes.getFloat(offset + 8) * 10000.0f);
                if (i > 0 && (qx[i] < qx[start]
                        || (qx[i] == qx[start] && (qy[i] < qy[start]
                        || (qy[i] == qy[start] && qz[i] < qz[start]))))) {
                    start = i;
                }
            }
            long hash = 0xcbf29ce484222325L;
            for (int i = 0; i < QUADS; i++) {
                int idx = (start + i) & 3;
                hash = (hash ^ qx[idx]) * 0x100000001b3L;
                hash = (hash ^ qy[idx]) * 0x100000001b3L;
                hash = (hash ^ qz[idx]) * 0x100000001b3L;
            }
            // Distinguish opposite-facing thin sheets at the same coordinates by coarse face normal.
            hash = (hash ^ Math.round(fnx * 2.0f)) * 0x100000001b3L;
            hash = (hash ^ Math.round(fny * 2.0f)) * 0x100000001b3L;
            hash = (hash ^ Math.round(fnz * 2.0f)) * 0x100000001b3L;
            return hash;
        }

        private void applySurfaceOffsets(int usable) {
            if (particleCapture || foil || (topology != QUADS && topology != 3)) {
                return;
            }
            if (surfaceOffset == 0.0f && coplanarLayer == null) {
                return;
            }
            for (int first = 0; first + topology <= usable; first += topology) {
                int stack = coplanarLayer != null ? (coplanarLayer[first / QUADS] & 0xff) : 0;
                float shift = surfaceOffset + stack * COPLANAR_STEP;
                if (shift == 0.0f) {
                    continue;
                }
                for (int i = first; i < first + topology; i++) {
                    int offset = i * DYNAMIC_VERTEX_BYTES;
                    float vx = bytes.get(offset + NORMAL_OFFSET) / 127.0f;
                    float vy = bytes.get(offset + NORMAL_OFFSET + 1) / 127.0f;
                    float vz = bytes.get(offset + NORMAL_OFFSET + 2) / 127.0f;
                    float lenSq = vx * vx + vy * vy + vz * vz;
                    if (lenSq < 1.0e-6f) {
                        continue;
                    }
                    float scale = shift / (float) Math.sqrt(lenSq);
                    bytes.putFloat(offset, BridgeMath.clamp(bytes.getFloat(offset) + vx * scale, -MAX_LOCAL_POSITION, MAX_LOCAL_POSITION));
                    bytes.putFloat(offset + 4, BridgeMath.clamp(bytes.getFloat(offset + 4) + vy * scale, -MAX_LOCAL_POSITION, MAX_LOCAL_POSITION));
                    bytes.putFloat(offset + 8, BridgeMath.clamp(bytes.getFloat(offset + 8) + vz * scale, -MAX_LOCAL_POSITION, MAX_LOCAL_POSITION));
                }
            }
        }

        void collectFoil(Set<Long> quads) {
            flushVertex();
            for (int first = 0; first + QUADS <= count; first += QUADS) {
                quads.add(quadPositionHash(first));
            }
        }

        private long quadPositionHash(int first) {
            long hash = 0xcbf29ce484222325L;
            for (int i = 0; i < QUADS; ++i) {
                int offset = (first + i) * DYNAMIC_VERTEX_BYTES;
                for (int axis = 0; axis < 3; ++axis) {
                    float coordinate = bytes.getFloat(offset + axis * Float.BYTES);
                    hash = (hash ^ (coordinate == 0.0f ? 0 : Float.floatToIntBits(coordinate))) * 0x100000001b3L;
                }
            }
            return hash;
        }

        void finish(List<DynamicGeometry> result, Set<Long> foilQuads, int glint) {
            flushVertex();
            int usable = topology <= 4 ? count - count % topology : count;
            if (invalid || usable < 3) {
                return;
            }
            int partSize = topology <= 4 ? MAX_DYNAMIC_PART_VERTICES / topology * topology : MAX_DYNAMIC_PART_VERTICES;
            bytes.flip();
            if (topology == QUADS && !foilQuads.isEmpty()) {
                for (int first = 0; first < usable; first += QUADS) {
                    if (foilQuads.contains(quadPositionHash(first))) {
                        for (int i = first; i < first + QUADS; ++i) {
                            bytes.put(i * DYNAMIC_VERTEX_BYTES + EFFECTS_OFFSET + 1, (byte) glint);
                        }
                    }
                }
            }
            // Apply normal offsets after foil matching so enchanted armor/items still match raw foil coordinates.
            applySurfaceOffsets(usable);
            if (particleCapture && (blend & ~PARTICLE_NO_DEPTH_TEST) != BLEND_MASKED && topology <= 4
                    && usable > topology) {
                sortParticlePrimitives(usable);
            }
            for (int first = 0; first < usable; first += partSize) {
                int size = Math.min(partSize, usable - first);
                var part = bytes.slice(first * DYNAMIC_VERTEX_BYTES, size * DYNAMIC_VERTEX_BYTES).asReadOnlyBuffer();
                result.add(new DynamicGeometry(texture, secondaryTexture, shaderKind, blend, topology, part));
            }
        }

        private void sortParticlePrimitives(int usable) {
            int stride = topology * DYNAMIC_VERTEX_BYTES;
            long[] order = new long[usable / topology];
            for (int primitive = 0; primitive < order.length; primitive++) {
                float x = 0, y = 0, z = 0;
                for (int vertex = 0; vertex < topology; vertex++) {
                    int offset = primitive * stride + vertex * DYNAMIC_VERTEX_BYTES;
                    x += bytes.getFloat(offset);
                    y += bytes.getFloat(offset + Float.BYTES);
                    z += bytes.getFloat(offset + 2 * Float.BYTES);
                }
                // Positions are camera-relative. Sort far to near and break ties in submission order.
                int distance = Float.floatToRawIntBits(x * x + y * y + z * z);
                order[primitive] = ((long) ~distance << Integer.SIZE) | primitive;
            }
            Arrays.sort(order);
            ByteBuffer sorted = ByteBuffer.allocate(usable * DYNAMIC_VERTEX_BYTES);
            for (long primitive : order) {
                sorted.put(bytes.array(), (int) primitive * stride, stride);
            }
            bytes = sorted.flip();
        }

        private static byte packNormal(float value) {
            return (byte) Math.round(BridgeMath.clamp(value, -1.0f, 1.0f) * 127);
        }
    }
}
