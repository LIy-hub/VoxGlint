package dev.minecraftue.bridge;

import dev.minecraftue.api.Light;
import dev.minecraftue.bridge.DynamicSceneStream.CapturedObject;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.world.entity.Entity;
import net.minecraft.core.registries.BuiltInRegistries;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

import static dev.minecraftue.bridge.BridgeWire.*;

/** Material emission is independent of the much smaller budget for real scene lights. */
final class EntityEmission {
    private EntityEmission() {}

    private static boolean matches(Entity entity, String path) {
        var key = BuiltInRegistries.ENTITY_TYPE.getKey(entity.getType());
        return key != null && key.getNamespace().equals("minecraft") && key.getPath().equals(path);
    }

    static CapturedObject apply(Entity entity, CapturedObject capture) {
        boolean blaze = matches(entity, "blaze");
        if (capture == null || (!blaze && !matches(entity, "magma_cube"))) return capture;
        var parts = new ArrayList<DynamicGeometry>(capture.parts().size() + 1);
        for (var part : capture.parts()) {
            // Keep custom shaders, translucent attachments and explicit emissive layers.
            if (part.shaderKind() != DYNAMIC_SHADER_STANDARD || part.blend() != BLEND_MASKED
                    || part.topology() != DynamicVertices.QUADS) {
                parts.add(part);
            } else if (blaze) {
                parts.add(glowing(part, part.vertices(), DYNAMIC_NO_SHADOW));
            } else {
                splitCore(part, parts);
            }
        }
        return new CapturedObject(parts, capture.position(), capture.yaw(), capture.explicitRigid(), capture.trackable());
    }

    private static DynamicGeometry glowing(DynamicGeometry part, ByteBuffer data, int flags) {
        return new DynamicGeometry(part.texture(), part.secondaryTexture(), part.shaderKind(),
                part.blend() | (DYNAMIC_EMISSION_FULLBRIGHT << DYNAMIC_EMISSION_SHIFT) | flags,
                part.topology(), data);
    }

    // Vanilla MagmaCubeModel.inside_cube occupies (24,40)..(40,48) on a 64 x 64 skin.
    // Require all six faces before changing a resource pack's mesh.
    private static void splitCore(DynamicGeometry part, List<DynamicGeometry> parts) {
        ByteBuffer src = part.vertices();
        int quad = 4 * DYNAMIC_VERTEX_BYTES;
        int[] offsets = new int[6];
        int count = 0;
        for (int i = src.position(); i + quad <= src.limit(); i += quad) {
            boolean core = true;
            for (int j = i; j < i + quad; j += DYNAMIC_VERTEX_BYTES) {
                float u = src.getFloat(j + 12) * 64, v = src.getFloat(j + 16) * 64;
                if (u < 24 || u > 40 || v < 40 || v > 48) { core = false; break; }
            }
            if (core && ++count <= 6) offsets[count - 1] = i;
        }
        if (count != 6) { parts.add(part); return; }
        ByteBuffer core = ByteBuffer.allocate(6 * quad);
        ByteBuffer shell = ByteBuffer.allocate(src.remaining() - core.capacity());
        int from = src.position();
        for (int i : offsets) {
            shell.put(src.slice(from, i - from));
            core.put(src.slice(i, quad));
            from = i + quad;
        }
        shell.put(src.slice(from, src.limit() - from));
        if (shell.position() > 0) parts.add(new DynamicGeometry(part.texture(), part.secondaryTexture(),
                part.shaderKind(), part.blend(), part.topology(), shell.flip().asReadOnlyBuffer()));
        parts.add(glowing(part, core.flip().asReadOnlyBuffer(), 0));
    }

    static final class Lamps {
        private record Candidate(double distance, Entity entity, float partial) {}
        private final List<Candidate> candidates = new ArrayList<>();

        void offer(Entity entity, double distanceSq, ClientLevel level, McFrameTime delta) {
            if (matches(entity, "blaze") && distanceSq < 24 * 24 && !entity.isInvisible()) {
                candidates.add(new Candidate(distanceSq, entity, delta.entity(level, entity)));
            }
        }

        void appendTo(List<ApiLight> lights) {
            if (candidates.isEmpty()) return;
            candidates.sort(Comparator.comparingDouble(Candidate::distance).thenComparingInt(c -> c.entity.getId()));
            int added = 0;
            for (var c : candidates) {
                if (added >= 4 || lights.size() >= 16) break;
                Entity entity = c.entity;
                var pos = entity.getPosition(c.partial).add(0, entity.getBbHeight() * 0.55, 0);
                boolean duplicate = false;
                for (var existing : lights) {
                    if (pos.distanceToSqr(existing.x(), existing.y(), existing.z()) < 1.0) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) continue;
                boolean charged = entity.isOnFire();
                float fade = (float) Math.min(1, (24 - Math.sqrt(c.distance)) / 6);
                int flags = Light.INVERSE_SQUARED | (added < 2 && c.distance < 144 ? Light.CAST_SHADOWS : 0);
                // Negative IDs keep these tracks separate from translator-assigned positive IDs.
                lights.add(new ApiLight(entity.getId() | Integer.MIN_VALUE, 0, flags, 0xff953f, 0,
                        pos.x, pos.y, pos.z, (charged ? 1800 : 850) * fade, charged ? 7 : 5, 24,
                        (byte) 0, (byte) 0, (byte) 0, 0, 0));
                ++added;
            }
        }
    }
}
