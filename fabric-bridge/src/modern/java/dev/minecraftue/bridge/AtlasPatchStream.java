package dev.minecraftue.bridge;

import com.mojang.blaze3d.GpuFormat;
import com.mojang.blaze3d.buffers.GpuBuffer;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.textures.GpuTexture;
import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.mixin.AnimationFrameAccessor;
import dev.minecraftue.bridge.mixin.TextureAtlasAccessor;
import dev.minecraftue.bridge.mixin.TextureAtlasSpriteAccessor;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;

import static dev.minecraftue.bridge.BridgeWire.*;

final class AtlasPatchStream extends AtlasPatchCodec {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final Runnable COPY_COMPLETED = () -> {};
    private final Map<Integer, Atlas> atlases = new HashMap<>();
    private final LinkedHashSet<Atlas> dirty = new LinkedHashSet<>();
    private volatile Readback readback;
    // Only a completed, unmapped transfer may enter this slot. In-flight buffers
    // remain owned by their callbacks even across scene changes and atlas reloads.
    private GpuBuffer idleStaging;

    synchronized void reset() {
        readback = null;
        if (idleStaging != null) {
            idleStaging.close();
            idleStaging = null;
        }
        dirty.clear();
        atlases.clear();
    }

    private synchronized GpuBuffer takeStaging(int bytes) {
        GpuBuffer buffer = idleStaging;
        idleStaging = null;
        if (buffer != null && !buffer.isClosed()) {
            if (buffer.size() >= bytes) return buffer;
            buffer.close();
        }
        int capacity = Integer.highestOneBit(Math.max(1, bytes - 1)) << 1;
        return RenderSystem.getDevice().createBuffer(() -> "Minecraft UE atlas patch readback",
                GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, capacity);
    }

    void forget(int id) {
        Atlas atlas = atlases.remove(id);
        if (atlas == null) {
            return;
        }
        dirty.remove(atlas);
        if (readback != null && readback.atlas == atlas) {
            readback = null;
        }
    }

    boolean hasReadback(int id) {
        return readback != null && readback.atlas.id == id && readback.failure == null;
    }

    void track(int id, TextureAtlas source, int mipCount) {
        track(id, source, mipCount, 0);
    }

    void track(int id, TextureAtlas source, int mipCount, int scaleShift) {
        forget(id);
        var accessor = (TextureAtlasAccessor) source;
        var animations = accessor.minecraftUe$getAnimationStates();
        if (animations.isEmpty()) {
            return;
        }
        var gpu = McTextureHandles.atlas(source);
        if (gpu.isClosed() || gpu.getFormat() != GpuFormat.RGBA8_UNORM || (gpu.usage() & GpuTexture.USAGE_COPY_SRC) == 0) {
            return;
        }
        // TextureAtlas creates its animation states in the same order as its animated sprites.
        var sprites = accessor.minecraftUe$getSprites().stream().filter(TextureAtlasSprite::isAnimated).toList();
        if (sprites.size() != animations.size()) {
            LOGGER.warn("Cannot match Minecraft UE atlas animation states for {}", source.location());
            return;
        }
        int gpuMips = Math.max(1, gpu.getMipLevels());
        int atlasW = Math.max(1, gpu.getWidth(0) >> scaleShift);
        int atlasH = Math.max(1, gpu.getHeight(0) >> scaleShift);
        var atlas = new Atlas(id, source, gpu);
        for (int i = 0; i < sprites.size(); i++) {
            var sprite = sprites.get(i);
            int padding = ((TextureAtlasSpriteAccessor) sprite).minecraftUe$getPadding();
            List<Region> regions = regions(sprite.getX(), sprite.getY(), sprite.contents().width(),
                    sprite.contents().height(), padding, atlasW, atlasH, gpuMips, mipCount, scaleShift);
            atlas.slots.add(new Slot(animations.get(i), regions));
            if (id == DYNAMIC_BLOCK_ATLAS) {
                var clock = (AnimationFrameAccessor) (Object) animations.get(i);
                atlas.aux.track(sprite, regions, scaleShift, clock::minecraftUe$frame, true);
            }
            // The base atlas upload uses the first frame. Bring it to the current frame once.
            atlas.dirty.addAll(regions);
        }
        atlases.put(id, atlas);
        dirty.add(atlas);
    }

    void atlasAnimated(TextureAtlas source) {
        for (Atlas atlas : atlases.values()) {
            if (atlas.source != source || !atlas.isCurrent()) {
                continue;
            }
            for (Slot slot : atlas.slots) {
                if (slot.animation().needsToDraw()) {
                    atlas.dirty.addAll(slot.regions());
                }
            }
            if (!atlas.dirty.isEmpty()) {
                dirty.add(atlas);
            }
        }
    }

    void capture(int scene, long now) {
        if (readback != null && !readback.atlas.isCurrent()) {
            forget(readback.atlas.id);
        }
        if (readback != null && readback.failure != null) {
            failed(readback, now, readback.failure);
        }
        if (readback == null) {
            Atlas atlas = pollDirty(now);
            if (atlas == null) {
                return;
            }
            List<Region> regions = new ArrayList<>();
            List<Region> sources = new ArrayList<>();
            int pixelBytes = 0;
            int stagingBytes = 0;
            var pending = atlas.dirty.iterator();
            while (pending.hasNext() && regions.size() < MAX_ATLAS_PATCH_REGIONS) {
                Region region = pending.next();
                int headers = ATLAS_PATCH_HEADER_BYTES + (regions.size() + 1) * ATLAS_PATCH_REGION_BYTES;
                int gpuMipW = atlas.gpu.getWidth(region.srcMip());
                int gpuMipH = atlas.gpu.getHeight(region.srcMip());
                Region source = region.source(gpuMipW, gpuMipH);
                int regionStaging = source.pixelBytes();
                if (!regions.isEmpty() && (headers + pixelBytes + region.pixelBytes() > ATLAS_PACKET_BYTES
                        || stagingBytes + regionStaging > MAX_STAGING_READBACK_BYTES)) {
                    break;
                }
                regions.add(region);
                sources.add(source);
                pixelBytes += region.pixelBytes();
                stagingBytes += regionStaging;
                pending.remove();
            }
            if (!atlas.dirty.isEmpty()) {
                dirty.add(atlas);
            }
            readback = new Readback(atlas, regions);
            readback.aux = atlas.aux.snapshot(scene, regions);
            try {
                readback.copy(scene, pixelBytes, plan(sources, stagingBytes));
            } catch (RuntimeException failure) {
                failed(readback, now, failure);
            }
        }
    }

    private Atlas pollDirty(long now) {
        var pending = dirty.iterator();
        while (pending.hasNext()) {
            Atlas atlas = pending.next();
            if (!atlas.isCurrent()) {
                pending.remove();
                atlases.remove(atlas.id);
            } else if (atlas.retry.ready(now)) {
                pending.remove();
                return atlas;
            }
        }
        return null;
    }

    boolean publish(LocalTransport.Connection connection) {
        if (readback == null || readback.failure != null || readback.frame == null || !readback.atlas.isCurrent()
                || !connection.sendDynamic(DYNAMIC_TEXTURE_TRANSFER, AnimatedPbr.group(readback.frame, readback.aux,
                        connection.controlShm.peerCapabilities()))) {
            return false;
        }
        readback.atlas.retry.reset();
        readback = null;
        return true;
    }

    private void failed(Readback attempt, long now, RuntimeException failure) {
        readback = null;
        Atlas atlas = attempt.atlas;
        atlas.dirty.addAll(attempt.regions);
        dirty.add(atlas);
        int delayMs = atlas.retry.fail(now);
        LOGGER.warn("Could not read back Minecraft UE atlas patches for {} (retry in {} ms)",
                atlas.source.location(), delayMs, failure);
    }

    private record Slot(SpriteContents.AnimationState animation, List<Region> regions) {}

    private static final class Atlas {
        final int id;
        final TextureAtlas source;
        final GpuTexture gpu;
        final AnimatedPbr aux = new AnimatedPbr();
        final List<Slot> slots = new ArrayList<>();
        final LinkedHashSet<Region> dirty = new LinkedHashSet<>();
        final TextureReadbackRetry retry = new TextureReadbackRetry();

        Atlas(int id, TextureAtlas source, GpuTexture gpu) {
            this.id = id;
            this.source = source;
            this.gpu = gpu;
        }

        boolean isCurrent() { return !gpu.isClosed() && gpu == McTextureHandles.atlas(source); }
    }

    private final class Readback {
        final Atlas atlas;
        final List<Region> regions;
        List<ByteBuffer> aux;
        volatile ByteBuffer frame;
        volatile RuntimeException failure;

        Readback(Atlas atlas, List<Region> regions) {
            this.atlas = atlas;
            this.regions = regions;
        }

        void copy(int scene, int pixelBytes, ReadPlan plan) {
            var device = RenderSystem.getDevice();
            GpuBuffer staging = takeStaging(plan.bytes());
            try {
                var encoder = device.createCommandEncoder();
                for (int i = 0; i < plan.copies().size(); i++) {
                    Region copy = plan.copies().get(i);
                    // Copies on the same encoder complete in order. Map once after the last copy.
                    Runnable completed = i + 1 < plan.copies().size() ? COPY_COMPLETED
                            : () -> finish(staging, scene, plan, pixelBytes);
                    McReadback.read(encoder, atlas.gpu, staging, plan.offsets()[i], completed,
                            copy.mip(), copy.x(), copy.y(), copy.width(), copy.height());
                }
            } catch (RuntimeException failure) {
                staging.close();
                throw failure;
            }
        }

        private void finish(GpuBuffer staging, int scene, ReadPlan plan, int pixelBytes) {
            if (staging.isClosed()) {
                return;
            }
            boolean recycled = false;
            try {
                if (readback != this) return;
                ByteBuffer encoded;
                try (var mapped = staging.map(0, plan.bytes(), true, false)) {
                    encoded = encode(scene, atlas.id, regions, pixelBytes, mapped.data(), plan);
                }
                synchronized (AtlasPatchStream.this) {
                    if (readback != this) return;
                    idleStaging = staging;
                    recycled = true;
                    frame = encoded;
                }
            } catch (RuntimeException failure) {
                this.failure = failure;
            } finally {
                if (!recycled) staging.close();
            }
        }
    }
}
