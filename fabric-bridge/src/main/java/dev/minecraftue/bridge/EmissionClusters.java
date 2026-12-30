package dev.minecraftue.bridge;

import dev.minecraftue.api.Light;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.phys.Vec3;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.function.IntFunction;

import static dev.minecraftue.bridge.BridgeWire.*;

/** Client capture thread only. No texture readbacks, GPU objects or per-particle allocations. */
final class EmissionClusters {
    private static final int V = DYNAMIC_VERTEX_BYTES, QUAD = 4 * V;
    private static final int MAX_LIGHTS = 4, RANGE = 13;
    private static final int FULL = DYNAMIC_EMISSION_FULLBRIGHT << DYNAMIC_EMISSION_SHIFT;
    private final IntFunction<Swatch> textures;
    private final Grid sprites = new Grid(), bodies = new Grid();
    private final Cell[] best = new Cell[MAX_LIGHTS];
    private final Cell[] previous = new Cell[MAX_LIGHTS];
    private final boolean[] used = new boolean[MAX_LIGHTS];
    private boolean enabled;
    private long particleTime;
    private int scene;
    private int bodyBudget;
    private final Cell sample = new Cell();

    EmissionClusters(DynamicTextureStream textures) {
        this(textures::emissionSwatch);
    }

    EmissionClusters(IntFunction<Swatch> textures) {
        this.textures = textures;
        Arrays.setAll(previous, i -> new Cell());
    }

    boolean enabled() {
        return enabled;
    }

    boolean setEnabled(boolean enabled) {
        if (this.enabled == enabled) return false;
        this.enabled = enabled;
        if (!enabled) {
            scene = 0;
            bodies.clear();
            sprites.clear();
            bodyBudget = 0;
            particleTime = 0;
            for (Cell c : previous) c.clear();
        }
        return true;
    }

    // Only classify the dominant opaque body of a modded living entity. Explicit
    // emission layers take precedence. A bright vertex on gear is not a body override.
    static DynamicSceneStream.CapturedObject classify(Entity entity, DynamicSceneStream.CapturedObject captured,
                                                     ClientLevel level, float partial) {
        if (captured == null || level == null || !(entity instanceof LivingEntity)
                || entity.isOnFire() || entity.isInvisible()) return captured;
        var key = BuiltInRegistries.ENTITY_TYPE.getKey(entity.getType());
        if (key == null || "minecraft".equals(key.getNamespace())) return captured;
        DynamicGeometry body = null;
        int vertices = 0;
        for (DynamicGeometry p : captured.parts()) {
            if ((p.blend() & 14) == FULL) return captured;
            if (p.blend() != BLEND_MASKED || p.shaderKind() != DYNAMIC_SHADER_STANDARD
                    || p.texture() <= DYNAMIC_BLOCK_ATLAS || p.topology() != 4) continue;
            vertices += p.vertexCount();
            if (body == null || p.vertexCount() > body.vertexCount()) body = p;
        }
        if (body == null || body.vertexCount() < 24 || body.vertexCount() * 2 <= vertices) return captured;
        ByteBuffer b = body.vertices();
        for (int i = b.position() + 27; i < b.limit(); i += V)
            if ((b.get(i) & 15) != 15) return captured;
        BlockPos probe = BlockPos.containing(entity.getLightProbePosition(partial));
        if (!level.hasChunkAt(probe) || level.getBrightness(LightLayer.BLOCK, probe) > 10) return captured;
        var parts = new ArrayList<>(captured.parts());
        parts.set(parts.indexOf(body), new DynamicGeometry(body.texture(), body.secondaryTexture(),
                body.shaderKind(), body.blend() | FULL, body.topology(), b));
        return new DynamicSceneStream.CapturedObject(parts, captured.position(), captured.yaw(),
                captured.explicitRigid(), captured.trackable());
    }

    // Fixed-size proxy built while the existing BGRA packets are assembled.
    static final class Swatch {
        final int width, height, sx, sy, stride;
        final int[] pixels;
        Swatch(int w, int h, int edge) {
            width = w;
            height = h;
            sx = Math.max(1, (w + edge - 1) / edge);
            sy = Math.max(1, (h + edge - 1) / edge);
            stride = (w + sx - 1) / sx;
            pixels = new int[stride * ((h + sy - 1) / sy)];
        }
        void rows(ByteBuffer data, int offset, int first, int count) {
            for (int y = ((first + sy - 1) / sy) * sy; y < first + count; y += sy) {
                int src = offset + (y - first) * width * 4;
                int dst = y / sy * stride;
                for (int x = 0; x < width; x += sx) pixels[dst++] = data.getInt(src + 4 * x);
            }
        }
        int at(float u, float v) {
            if (!(u >= 0 && v >= 0 && u < 1 && v < 1)) return 0;
            return pixels[(int)(v * height) / sy * stride + (int)(u * width) / sx];
        }
    }

    void particles(List<DynamicGeometry> parts, Vec3 eye, long now) {
        if (!enabled) return;
        sprites.clear();
        particleTime = now;
        int budget = 2048;
        for (var p : parts) {
            if (p.topology() != 4 || (p.blend() & PARTICLE_NO_DEPTH_TEST) != 0) continue;
            ByteBuffer b = p.vertices();
            Swatch texture = textures.apply(p.texture());
            if (texture == null) continue;
            for (int i = b.position(); i + QUAD <= b.limit(); i += QUAD) {
                if ((b.get(i + 29) & 255) < 192 || (b.get(i + 23) & 255) < 48) continue;
                double x = (b.getFloat(i) + b.getFloat(i + 2*V)) * .5;
                double y = (b.getFloat(i+4) + b.getFloat(i+4 + 2*V)) * .5;
                double z = (b.getFloat(i+8) + b.getFloat(i+8 + 2*V)) * .5;
                if (!(x*x+y*y+z*z < RANGE*RANGE)) continue;
                if (--budget < 0) return;
                sample.clear();
                face(sample, texture, b, i, (b.get(i+29) & 255) / 255.0);
                if (sample.energy > .00001)
                    sprites.add(x+eye.x, y+eye.y, z+eye.z, sample, .35);
            }
        }
    }

    void entity(Entity entity, Vec3 position, List<DynamicGeometry> parts) {
        if (!enabled || bodyBudget >= 2048 || entity.isInvisible()) return;
        sample.clear();
        for (var p : parts) {
            if (p.topology() != 4 || p.shaderKind() != DYNAMIC_SHADER_STANDARD
                    || (p.blend() & 14) != FULL || (p.blend() & DYNAMIC_TEXT_SURFACE) != 0) continue;
            var key = BuiltInRegistries.ENTITY_TYPE.getKey(entity.getType());
            if (key != null && "minecraft".equals(key.getNamespace()) && "blaze".equals(key.getPath())) return;
            Swatch texture = textures.apply(p.texture());
            if (texture == null) continue;
            ByteBuffer b = p.vertices();
            for (int i = b.position(); i + QUAD <= b.limit(); i += QUAD) {
                if (++bodyBudget > 2048) return;
                face(sample, texture, b, i, 1);
            }
        }
        if (sample.energy >= .18)
            bodies.add(position.x, position.y + entity.getBbHeight() * .55, position.z, sample, 3);
    }

    private static void face(Cell out, Swatch texture, ByteBuffer b, int i, double weight) {
        int j = i + V, k = i + 3*V;
        double ax = b.getFloat(j)-b.getFloat(i), ay = b.getFloat(j+4)-b.getFloat(i+4), az = b.getFloat(j+8)-b.getFloat(i+8);
        double bx = b.getFloat(k)-b.getFloat(i), by = b.getFloat(k+4)-b.getFloat(i+4), bz = b.getFloat(k+8)-b.getFloat(i+8);
        double dx = ay*bz-az*by, dy = az*bx-ax*bz, dz = ax*by-ay*bx;
        double area = Math.sqrt(dx*dx+dy*dy+dz*dz);
        // Explosion sprites can span several blocks. Bound their contribution
        // rather than switching them off when they expand past the cap.
        if (!(area > .0001) || !Double.isFinite(area)) return;
        area = Math.min(area, 4);
        float u = b.getFloat(i+12), v = b.getFloat(i+16);
        float du = b.getFloat(j+12)-u, dv = b.getFloat(j+16)-v;
        float eu = b.getFloat(k+12)-u, ev = b.getFloat(k+16)-v;
        int r = 0, g = 0, blue = 0;
        for (int n = 0; n < 9; n++) {
            float s = (n%3+.5f)/3, t = (n/3+.5f)/3;
            int argb = texture.at(u+du*s+eu*t, v+dv*s+ev*t);
            int a = argb >>> 24;
            r += (argb >> 16 & 255) * a;
            g += (argb >> 8 & 255) * a;
            blue += (argb & 255) * a;
        }
        double scale = area * weight * (b.get(i+23)&255) / (9.0*255*255*255*255);
        double red = r * (b.get(i+20)&255) * scale;
        double green = g * (b.get(i+21)&255) * scale;
        double bl = blue * (b.get(i+22)&255) * scale;
        out.r += red;
        out.g += green;
        out.b += bl;
        out.energy += Math.max(red, Math.max(green, bl));
    }

    private static final class Cell {
        double x,y,z,r,g,b,energy,score;
        int gx,gy,gz;
        void clear() { x=y=z=r=g=b=energy=score=0; }
        double distance(double px, double py, double pz) {
            double a = x-px, c = y-py, d = z-pz;
            return a*a+c*c+d*d;
        }
    }

    // Two-block cells. Fixed storage and bounded probing even with adversarial geometry.
    private static final class Grid {
        final Cell[] table = new Cell[512], active = new Cell[256];
        int count;
        Grid() { Arrays.setAll(table, i -> new Cell()); }
        void clear() { while (count > 0) active[--count].clear(); }
        void add(double x, double y, double z, Cell source, double cap) {
            int a = (int)Math.floor(x*.5), b = (int)Math.floor(y*.5), c = (int)Math.floor(z*.5);
            int hash = a*73856093 ^ b*19349663 ^ c*83492791;
            for (int i = 0; i < 8; i++) {
                Cell t = table[(hash+i) & (table.length-1)];
                if (t.energy == 0) {
                    if (count == active.length) return;
                    active[count++] = t;
                    t.gx = a; t.gy = b; t.gz = c;
                } else if (t.gx != a || t.gy != b || t.gz != c) continue;
                double w = Math.min(cap, source.energy);
                double ratio = w / (t.energy+w);
                t.x += (x-t.x)*ratio; t.y += (y-t.y)*ratio; t.z += (z-t.z)*ratio;
                t.r += source.r*w/source.energy;
                t.g += source.g*w/source.energy;
                t.b += source.b*w/source.energy;
                t.energy += w;
                return;
            }
        }
    }

    private void rank(Grid grid, Vec3 eye, List<ApiLight> lights) {
        for (int i = 0; i < grid.count; i++) {
            Cell c = grid.active[i];
            double d = c.distance(eye.x,eye.y,eye.z);
            if (!(d < RANGE*RANGE && c.energy >= .055)) continue;
            boolean duplicate = false;
            for (var light : lights) {
                if (c.distance(light.x(), light.y(), light.z()) < 2.25) { duplicate = true; break; }
            }
            if (duplicate) continue;
            c.score = Math.min(2, c.energy) / (4+d);
            for (Cell old : previous) {
                if (old.energy > 0 && old.distance(c.x,c.y,c.z) < 1) { c.score *= 1.25; break; }
            }
            for (int j = 0; j < best.length; j++) {
                Cell other = best[j];
                if (other == null) break;
                if (other.distance(c.x,c.y,c.z) < 2.25) {
                    if (other.score >= c.score) { duplicate = true; break; }
                    System.arraycopy(best,j+1,best,j,best.length-j-1);
                    best[best.length-1] = null;
                    j--;
                }
            }
            if (duplicate) continue;
            int j = best.length;
            while (j > 0 && (best[j-1] == null || best[j-1].score < c.score)) j--;
            if (j == best.length) continue;
            System.arraycopy(best,j,best,j+1,best.length-j-1);
            best[j] = c;
        }
    }

    void appendTo(List<ApiLight> lights, Vec3 eye, int scene, long now) {
        if (!enabled) return;
        if (this.scene != scene) {
            for (Cell p : previous) p.clear();
            if (this.scene != 0) sprites.clear();
            this.scene = scene;
        }
        Arrays.fill(best, null);
        Arrays.fill(used, false);
        rank(bodies, eye, lights);
        if (now - particleTime < 150_000_000L) rank(sprites, eye, lights);
        for (Cell c : best) {
            if (c == null || lights.size() >= 16) break;
            int slot = -1;
            double nearest = 2.25;
            for (int j = 0; j < previous.length; j++) {
                if (used[j]) continue;
                Cell p = previous[j];
                double d = p.distance(c.x,c.y,c.z);
                if (p.energy > 0 && d < nearest) { slot = j; nearest = d; }
            }
            boolean matched = slot >= 0;
            if (!matched) {
                for (int j = 0; j < previous.length; j++)
                    if (!used[j] && (slot < 0 || previous[j].energy == 0)) slot = j;
            }
            used[slot] = true;
            Cell p = previous[slot];
            double f = matched ? .55 : 1;
            p.x += (c.x-p.x)*f; p.y += (c.y-p.y)*f; p.z += (c.z-p.z)*f;
            p.energy += (Math.min(c.energy, 2)-p.energy)*f;
            double max = Math.max(c.r,Math.max(c.g,c.b));
            int rgb = ((int)Math.round(255*c.r/max)<<16) | ((int)Math.round(255*c.g/max)<<8)
                    | (int)Math.round(255*c.b/max);
            double fade = Math.min(1, (RANGE - Math.sqrt(c.distance(eye.x,eye.y,eye.z)))/3);
            lights.add(new ApiLight(0xc0000000 + slot, 0, Light.INVERSE_SQUARED, rgb, 0,
                    p.x,p.y,p.z,(float)(320*Math.sqrt(p.energy)*fade), (float)(2+Math.sqrt(p.energy)), 18,
                    (byte)0,(byte)0,(byte)0,0,0));
        }
        for (int i = 0; i < used.length; i++) if (!used[i]) previous[i].clear();
        bodies.clear();
        bodyBudget = 0;
    }
}
