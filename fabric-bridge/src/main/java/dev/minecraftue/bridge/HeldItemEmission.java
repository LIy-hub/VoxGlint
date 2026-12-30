package dev.minecraftue.bridge;

import dev.minecraftue.api.Material;
import dev.minecraftue.bridge.DynamicSceneStream.CapturedObject;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.world.entity.HumanoidArm;
import net.minecraft.world.item.ItemStack;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.function.IntFunction;

import static dev.minecraftue.bridge.BridgeWire.*;

/** Emission on the player's world model. The first-person hand has a different projection. */
final class HeldItemEmission {
    private static final int V = DYNAMIC_VERTEX_BYTES, QUAD = 4 * V;
    private static final int MAX_EXTRA_QUADS_PER_HAND = 96;
    private static final int EMISSION_MASK = 7 << DYNAMIC_EMISSION_SHIFT;
    private static final int EMIT = Material.EmissionMode.MAX.wireValue() << DYNAMIC_EMISSION_SHIFT;
    private final IdentityHashMap<TextureAtlasSprite, Mask> masks = new IdentityHashMap<>();

    void reset() { masks.clear(); }

    CapturedObject apply(Minecraft client, DynamicTextureStream textures, CapturedObject player, int budget) {
        var arm = client.player.getMainArm();
        var main = spriteId(client.player.getMainHandItem(), arm);
        var off = spriteId(client.player.getOffhandItem(), arm.getOpposite());
        if (main == null && off == null) return player;
        var parts = player.parts();
        if (main != null) parts = apply(parts, id -> lookup(client, textures, id, main), budget, main.equals(off));
        if (off != null && !off.equals(main)) parts = apply(parts, id -> lookup(client, textures, id, off), budget, false);
        return parts == player.parts() ? player : new CapturedObject(parts, player.position(), player.yaw(),
                player.explicitRigid(), player.trackable());
    }

    static Identifier spriteId(ItemStack stack, HumanoidArm arm) {
        if (EnvironmentState.HeldLight.sample(stack, arm).level() == 0) return null;
        var key = BuiltInRegistries.ITEM.getKey(stack.getItem());
        if (key == null || !key.getNamespace().equals("minecraft")) return null;
        String name = key.getPath();
        return switch (name) {
            case "torch", "soul_torch", "redstone_torch", "copper_torch", "sea_lantern",
                 "glowstone", "shroomlight", "end_rod" -> McResources.vanilla("block/" + name);
            case "lantern", "soul_lantern", "lava_bucket", "campfire", "soul_campfire" ->
                    McResources.vanilla("item/" + name);
            default -> name.endsWith("copper_lantern") ? McResources.vanilla("item/" + name.replace("waxed_", "")) : null;
        };
    }

    private Mask lookup(Minecraft client, DynamicTextureStream textures, int texture, Identifier name) {
        // Pre-26 items share the block atlas. Resolve against the actual draw's atlas on every version.
        var atlas = textures.atlas(client, texture);
        if (atlas == null) return null;
        var sprite = atlas.getSprite(name);
        if (sprite == null || !name.equals(sprite.contents().name())) return null;
        return masks.computeIfAbsent(sprite, s -> mask(TerrainAtlas.Sprite.from(s),
                s.getU0(), s.getV0(), s.getU1(), s.getV1()));
    }

    record Rect(float u0, float v0, float u1, float v1, boolean lit) {}
    record Mask(float u0, float v0, float u1, float v1, List<Rect> tiles) {}

    // Build once per stitched sprite, coalescing equal rows so a torch head takes one rectangle.
    // Keep live atlas UVs for animation. Unknown, translucent or overly detailed layouts stay intact.
    static Mask mask(TerrainAtlas.Sprite sprite, float u0, float v0, float u1, float v1) {
        Mask skip = new Mask(u0, v0, u1, v1, List.of());
        int w = sprite.width(), h = sprite.height();
        if (w < 1 || h < 1 || w > 128 || h > 128 || !(u0 < u1 && v0 < v1)) return skip;
        String path = sprite.name().getPath();
        boolean whole = path.equals("block/sea_lantern") || path.equals("block/glowstone") || path.equals("block/shroomlight");
        if ((!whole && sprite.frames().length != 1) || sprite.frames().length > 32) return skip;
        boolean[] lit = new boolean[w*h];
        int bright = 0, dark = 0;
        for (int frame : sprite.frames()) {
            int left = sprite.frameX(frame), top = sprite.frameY(frame);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                int pixel = McAtlas.pixel(sprite.images()[0], left + x, top + y);
                if ((pixel >>> 24) == 0) continue;
                if ((pixel >>> 24) != 255) return skip;
                int r = pixel >> 16 & 255, g = pixel >> 8 & 255, b = pixel & 255;
                boolean emit = whole || switch (path) {
                    case "item/lava_bucket" -> r >= 180 && r > g && 2 * r > 3 * b;
                    case "item/campfire" -> r >= 240 || r >= 168 && r > 2.35 * b;
                    case "item/soul_campfire", "item/soul_lantern", "block/soul_torch" -> b >= 140 && g >= 125;
                    case "block/end_rod" -> r >= 220 && g >= 210;
                    case "block/torch", "block/redstone_torch", "item/lantern" -> r >= 170;
                    default -> g >= 180; // copper torch or lantern
                };
                lit[y*w + x] = emit;
                if (emit) bright++; else dark++;
            }
        }
        if (bright == 0 || !whole && dark == 0) return skip;
        if (whole) return new Mask(u0, v0, u1, v1, List.of(new Rect(u0, v0, u1, v1, true)));
        List<Rect> tiles = new ArrayList<>();
        for (int y = 0; y < h;) {
            int bottom = y + 1;
            while (bottom < h && java.util.Arrays.equals(lit, y*w, (y+1)*w, lit, bottom*w, (bottom+1)*w)) bottom++;
            for (int x = 0; x < w;) {
                int right = x + 1;
                while (right < w && lit[y*w + right] == lit[y*w + x]) right++;
                if (tiles.size() >= 40) return skip;
                tiles.add(new Rect(u0 + (u1-u0)*x/w, v0 + (v1-v0)*y/h,
                        u0 + (u1-u0)*right/w, v0 + (v1-v0)*bottom/h, lit[y*w + x]));
                x = right;
            }
            y = bottom;
        }
        return new Mask(u0, v0, u1, v1, List.copyOf(tiles));
    }

    static List<DynamicGeometry> apply(List<DynamicGeometry> parts, IntFunction<Mask> masks, int budget, boolean dual) {
        for (var p : parts) budget -= p.vertexCount();
        if (budget < 0) return parts;
        // A shared atlas draw can contain the front, back and extruded rims of both held items.
        int extra = Math.min(MAX_EXTRA_QUADS_PER_HAND * (dual ? 2 : 1), budget / 4);
        List<DynamicGeometry> result = null;
        for (int index = 0; index < parts.size(); index++) {
            DynamicGeometry p = parts.get(index);
            Mask mask = p.shaderKind() == DYNAMIC_SHADER_STANDARD && p.secondaryTexture() == DYNAMIC_WHITE
                    && p.topology() == 4 && (p.blend() & (EMISSION_MASK | DYNAMIC_TEXT_SURFACE)) == 0
                    ? masks.apply(p.texture()) : null;
            ByteBuffer src = p.vertices();
            int first = src.position();
            if (mask == null || mask.tiles.isEmpty()) first = src.limit();
            while (first < src.limit() && !matches(src, first, mask)) first += QUAD;
            if (first >= src.limit()) {
                if (result != null) result.add(p);
                continue;
            }
            if (result == null) result = new ArrayList<>(parts.subList(0, index));
            // Convert only known binary-alpha item surfaces to depth-writing masked geometry.
            // All untouched draws (including a second held item in the same batch) keep their exact flags.
            ByteBuffer other = ByteBuffer.allocate(src.remaining());
            other.put(src.slice(src.position(), first - src.position()));
            ByteBuffer dark = ByteBuffer.allocate(src.limit() - first + extra * QUAD);
            ByteBuffer glow = ByteBuffer.allocate(dark.capacity());
            for (int i = first; i < src.limit(); i += QUAD) {
                if (!matches(src, i, mask)) {
                    other.put(src.slice(i, QUAD));
                    continue;
                }
                int count = 0;
                for (Rect tile : mask.tiles) {
                    if (!intersects(src, i, tile, mask)) continue;
                    if (++count > 1 && --extra < 0) return parts; // never displace the player's remaining geometry
                    clip(src, i, tile, tile.lit ? glow : dark);
                }
                if (count == 0) return parts;
            }
            add(result, p.texture(), p.blend(), other);
            int surface = p.blend() & ~BLEND_ALPHA; // keep NO_SHADOW and ordering independent of emission
            add(result, p.texture(), surface, dark);
            add(result, p.texture(), surface | EMIT, glow);
            if (result.size() + parts.size() - index - 1 > MAX_DYNAMIC_INSTANCES) return parts;
        }
        return result == null ? parts : result;
    }

    private static void add(List<DynamicGeometry> result, int texture, int blend, ByteBuffer data) {
        if (data.position() > 0) result.add(new DynamicGeometry(texture, blend, 4, data.flip().asReadOnlyBuffer()));
    }

    private static boolean matches(ByteBuffer b, int i, Mask m) {
        for (int j = i; j < i + QUAD; j += V) {
            float u = b.getFloat(j+12), v = b.getFloat(j+16);
            if (u < m.u0 || u > m.u1 || v < m.v0 || v > m.v1 || b.get(j+23) != -1
                    || b.getLong(j+20) != b.getLong(i+20) || b.getShort(j+28) != b.getShort(i+28)) return false;
        }
        // Only vanilla-style rectangular UVs on affine faces permit an exact subdivision.
        boolean alongU = alongU(b, i);
        int s = i + (alongU ? 12 : 16), t = i + (alongU ? 16 : 12);
        if (b.getFloat(s) != b.getFloat(s+3*V) || b.getFloat(s+V) != b.getFloat(s+2*V)
                || b.getFloat(t) != b.getFloat(t+V) || b.getFloat(t+2*V) != b.getFloat(t+3*V)) return false;
        for (int k = i; k < i+12; k += 4)
            if (Math.abs(b.getFloat(k)+b.getFloat(k+2*V)-b.getFloat(k+V)-b.getFloat(k+3*V)) > .00001f) return false;
        return true;
    }

    private static boolean alongU(ByteBuffer b, int i) {
        // The extruded rim of a flat item can reuse one texture coordinate along an entire edge.
        return b.getFloat(i+12) != b.getFloat(i+V+12) || b.getFloat(i+16) != b.getFloat(i+3*V+16);
    }

    private static boolean intersects(ByteBuffer b, int i, Rect r, Mask m) {
        return overlaps(b.getFloat(i+12), b.getFloat(i+2*V+12), r.u0, r.u1, m.u1)
                && overlaps(b.getFloat(i+16), b.getFloat(i+2*V+16), r.v0, r.v1, m.v1);
    }

    private static boolean overlaps(float a, float b, float low, float high, float end) {
        return a == b ? a >= low && (a < high || high == end) : Math.min(a,b) < high && Math.max(a,b) > low;
    }

    private static void clip(ByteBuffer b, int i, Rect r, ByteBuffer out) {
        float u0 = b.getFloat(i+12), v0 = b.getFloat(i+16);
        float du = b.getFloat(i+2*V+12) - u0, dv = b.getFloat(i+2*V+16) - v0;
        boolean alongU = alongU(b, i);
        for (int j = 0; j < 4; j++) {
            int at = i + j*V;
            float u = BridgeMath.clamp(b.getFloat(at+12), r.u0, r.u1);
            float v = BridgeMath.clamp(b.getFloat(at+16), r.v0, r.v1);
            float x = du == 0 ? (alongU ? (j == 1 || j == 2 ? 1 : 0) : j / 2) : (u-u0)/du;
            float y = dv == 0 ? (alongU ? j / 2 : (j == 1 || j == 2 ? 1 : 0)) : (v-v0)/dv;
            float s = alongU ? x : y, t = alongU ? y : x;
            for (int k = i; k < i+12; k += 4) {
                float base = b.getFloat(k);
                out.putFloat(base + s * (b.getFloat(k+V)-base) + t * (b.getFloat(k+3*V)-base));
            }
            out.putFloat(u).putFloat(v);
            int pos = out.position();
            out.put(pos, b, at+20, V-20).position(pos + V-20);
        }
    }
}
