package dev.minecraftue.bridge;

import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;

import static dev.minecraftue.bridge.BridgeWire.*;

/** Read the CPU frame MC actually uploaded. No GL readback or second animation clock. */
final class AtlasPatchStream extends AtlasPatchCodec {
    private final Map<Integer, Atlas> atlases = new HashMap<>();
    private final LinkedHashSet<Atlas> dirty = new LinkedHashSet<>();
    private Atlas pending;
    private ByteBuffer packet;
    private List<ByteBuffer> aux = List.of();

    void reset() {
        packet = null;
        aux = List.of();
        pending = null;
        dirty.clear();
        atlases.clear();
    }

    void forget(int id) {
        Atlas atlas = atlases.remove(id);
        if (atlas == null) return;
        dirty.remove(atlas);
        if (pending == atlas) {
            pending = null;
            packet = null;
        }
    }

    boolean hasReadback(int id) { return pending != null && pending.id == id; }

    void track(int id, TextureAtlas source, int mipCount, int scaleShift) {
        forget(id);
        McAtlas.Size size = McAtlas.size(source);
        Atlas atlas = new Atlas(id, source);
        for (TextureAtlasSprite sprite : McAtlas.sprites(source)) {
            var contents = sprite.contents();
            var uploaded = ((UploadedSprite) contents).minecraftUe$uploadedFrame();
            if (uploaded == null) continue;
            var patches = regions(sprite.getX(), sprite.getY(), contents.width(), contents.height(), 0,
                    Math.max(1, size.width() >> scaleShift), Math.max(1, size.height() >> scaleShift),
                    uploaded.images().length, mipCount, scaleShift);
            if (!patches.isEmpty()) {
                var slot = new Slot(sprite, patches);
                atlas.slots.add(slot);
                if (id == DYNAMIC_BLOCK_ATLAS)
                    atlas.aux.track(sprite, patches, scaleShift, () -> slot.uploaded.y() / 16, false);
            }
        }
        if (atlas.slots.isEmpty()) return;
        atlases.put(id, atlas);
        atlasAnimated(source);
    }

    void atlasAnimated(TextureAtlas source) {
        for (var atlas : atlases.values()) {
            if (atlas.source != source || !atlas.current()) continue;
            for (var slot : atlas.slots) {
                var frame = ((UploadedSprite) slot.sprite.contents()).minecraftUe$uploadedFrame();
                if (frame == slot.uploaded) continue;
                slot.uploaded = frame;
                for (Region patch : slot.patches) atlas.changed.put(patch, slot);
            }
            if (!atlas.changed.isEmpty()) dirty.add(atlas);
        }
    }

    void capture(int scene, long now) {
        if (pending != null && !pending.current()) forget(pending.id);
        while (pending == null && !dirty.isEmpty()) {
            Atlas atlas = OrderedEntries.removeFirst(dirty);
            if (!atlas.current()) {
                forget(atlas.id);
                continue;
            }
            int count = 0, bytes = 0;
            for (Region patch : atlas.changed.keySet()) {
                if (count >= MAX_ATLAS_PATCH_REGIONS || ATLAS_PATCH_HEADER_BYTES + (count + 1) * ATLAS_PATCH_REGION_BYTES
                        + bytes + patch.pixelBytes() > ATLAS_PACKET_BYTES) break;
                bytes += patch.pixelBytes();
                count++;
            }
            if (count == 0) throw new IllegalStateException("Unsplittable animated atlas patch");
            ByteBuffer frame = begin(scene, atlas.id, count, bytes);
            var selected = new ArrayList<Region>(count);
            var it = atlas.changed.entrySet().iterator();
            for (int i = 0; i < count; i++) {
                var e = it.next();
                e.getValue().write(frame, e.getKey());
                selected.add(e.getKey());
                it.remove();
            }
            if (!atlas.changed.isEmpty()) dirty.add(atlas);
            aux = atlas.aux.snapshot(scene, selected);
            pending = atlas;
            packet = frame.flip();
        }
    }

    boolean publish(LocalTransport.Connection connection) {
        if (pending == null || !pending.current()
                || !connection.sendDynamic(DYNAMIC_TEXTURE_TRANSFER, AnimatedPbr.group(packet, aux,
                        connection.controlShm.peerCapabilities()))) return false;
        pending = null;
        packet = null;
        return true;
    }

    private static final class Atlas {
        final int id;
        final TextureAtlas source;
        final AnimatedPbr aux = new AnimatedPbr();
        final Object generation;
        final List<Slot> slots = new ArrayList<>();
        final LinkedHashMap<Region, Slot> changed = new LinkedHashMap<>();

        Atlas(int id, TextureAtlas source) {
            this.id = id;
            this.source = source;
            generation = McAtlas.generation(source);
        }

        boolean current() { return generation == McAtlas.generation(source); }
    }

    private static final class Slot {
        final TextureAtlasSprite sprite;
        final List<Region> patches;
        UploadedSprite.Frame uploaded;

        Slot(TextureAtlasSprite sprite, List<Region> patches) {
            this.sprite = sprite;
            this.patches = patches;
        }

        void write(ByteBuffer frame, Region patch) {
            int mip = patch.srcMip();
            var image = uploaded.images()[mip];
            int w = Math.max(1, sprite.contents().width() >> mip);
            int h = Math.max(1, sprite.contents().height() >> mip);
            int dx = BridgeMath.clamp((patch.x() << patch.downsampleShift()) - (sprite.getX() >> mip), 0, w - 1);
            int dy = BridgeMath.clamp((patch.y() << patch.downsampleShift()) - (sprite.getY() >> mip), 0, h - 1);
            int x = (uploaded.x() >> mip) + dx;
            int y = (uploaded.y() >> mip) + dy;
            int stride = image.getWidth() * Integer.BYTES;
            append(frame, patch, McAtlas.pixels(image), y * stride + x * Integer.BYTES, stride,
                    Math.min(w - dx, patch.width() << patch.downsampleShift()),
                    Math.min(h - dy, patch.height() << patch.downsampleShift()));
        }
    }
}
