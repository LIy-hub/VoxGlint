package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.IntSupplier;

import static dev.minecraftue.bridge.AtlasPatchCodec.*;
import static dev.minecraftue.bridge.BridgeWire.*;

/** Snapshot MC frame selection when scheduling its albedo readback. Never advance a separate clock. */
final class AnimatedPbr {
    static final long CAPABILITY = ControlSharedMemory.CAP_ANIMATED_PBR;
    static final int NORMAL = -2, PBR = -1;
    private record Binding(TerrainAtlas.Sprite sprite, IntSupplier frame, int shift, Surface[] surfaces) {}
    private record Surface(TerrainMaterialAtlas.Tile normal, TerrainMaterialAtlas.Tile pbr) {}
    private final Map<Region, Binding> patches = new HashMap<>();

    void track(TextureAtlasSprite source, List<Region> regions, int shift, IntSupplier current, boolean timeline) {
        var sprite = TerrainAtlas.Sprite.from(source);
        var entry = SpecialPbr.match(sprite, Minecraft.getInstance().getResourceManager());
        if (entry == null || !entry.changing()) return;
        bind(sprite, regions, shift, current, timeline, entry);
    }

    void bind(TerrainAtlas.Sprite sprite, List<Region> regions, int shift, IntSupplier current,
              boolean timeline, SpecialPbr.Entry entry) {
        var surfaces = new Surface[entry.frames().length];
        for (int f = 0; f < surfaces.length; f++) {
            var normal = tile();
            var pbr = tile();
            entry.frames()[f].apply(normal, pbr, 16, false, false);
            for (int mip = 1; mip <= 4; mip++) {
                int w = 16 >> mip;
                for (int y = 0; y < w; y++) for (int x = 0; x < w; x++) {
                    int i = y * w + x, p = 4 * y * w + 2 * x, q = p + 2 * w;
                    var n = normal.mips()[mip - 1];
                    var s = pbr.mips()[mip - 1];
                    normal.set(mip, i, LabPbr.averageNormal(n.get(p), n.get(p+1), n.get(q), n.get(q+1)));
                    pbr.set(mip, i, LabPbr.averagePacked(s.get(p), s.get(p+1), s.get(q), s.get(q+1)));
                }
            }
            surfaces[f] = new Surface(normal, pbr);
        }
        var binding = new Binding(sprite, timeline ? () -> entry.sequence()[current.getAsInt()] : current,
                shift, surfaces);
        for (var region : regions) patches.put(region, binding);
    }

    private static TerrainMaterialAtlas.Tile tile() {
        var mips = new IntBuffer[5];
        for (int i = 0; i < mips.length; i++) mips[i] = IntBuffer.allocate(256 >> (2 * i));
        return new TerrainMaterialAtlas.Tile(0, mips);
    }

    // A subset of the albedo packet, therefore subject to the same byte and region limits.
    List<ByteBuffer> snapshot(int scene, List<Region> selected) {
        if (patches.isEmpty()) return List.of();
        int bytes = 0, count = 0;
        for (var r : selected) if (patches.containsKey(r)) {
            bytes += r.pixelBytes();
            count++;
        }
        if (count == 0) return List.of();
        var normal = begin(scene, NORMAL, count, bytes);
        var pbr = begin(scene, PBR, count, bytes);
        for (var r : selected) {
            var b = patches.get(r);
            if (b == null) continue;
            var surface = b.surfaces[b.frame.getAsInt()];
            int level = b.shift + r.mip();
            int mip = Math.min(4, level);
            int width = 16 >> mip;
            int x0 = (b.sprite.x() >> level) + (b.sprite.padding() >> level);
            int y0 = (b.sprite.y() >> level) + (b.sprite.padding() >> level);
            header(normal, r);
            header(pbr, r);
            for (int y = 0; y < r.height(); y++) {
                int sy = BridgeMath.clamp(y + r.y() - y0, 0, width - 1);
                for (int x = 0; x < r.width(); x++) {
                    int i = sy * width + BridgeMath.clamp(x + r.x() - x0, 0, width - 1);
                    normal.putInt(Integer.reverseBytes(surface.normal.sample(mip, i)));
                    pbr.putInt(Integer.reverseBytes(surface.pbr.sample(mip, i)));
                }
            }
        }
        return List.of(normal.flip(), pbr.flip());
    }

    private static void header(ByteBuffer frame, Region region) {
        frame.putShort((short) region.mip()).putShort((short) region.x()).putShort((short) region.y())
                .putShort((short) region.width()).putShort((short) region.height());
    }

    static List<ByteBuffer> group(ByteBuffer albedo, List<ByteBuffer> aux, long capabilities) {
        if (aux.isEmpty() || (capabilities & CAPABILITY) == 0) return List.of(albedo);
        return List.of(albedo, aux.get(0), aux.get(1));
    }
}
