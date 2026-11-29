package dev.minecraftue.bridge;

import com.mojang.blaze3d.GpuFormat;
import com.mojang.blaze3d.buffers.GpuBuffer;
import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.textures.GpuTexture;
import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.mixin.TextureAtlasAccessor;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.AbstractTexture;
import net.minecraft.client.renderer.texture.DynamicTexture;
import net.minecraft.client.renderer.texture.ReloadableTexture;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.resources.Identifier;
import net.minecraft.util.ARGB;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

import static dev.minecraftue.bridge.BridgeWire.*;

final class DynamicTextureStream {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int PACKETS_PER_FRAME = 4;
    private final Map<Identifier, TextureEntry> textures = new HashMap<>();
    private final Set<TextureEntry> lru = new LinkedHashSet<>();
    private final Set<TextureEntry> requested = new LinkedHashSet<>();
    private final ArrayDeque<Integer> freeIds = new ArrayDeque<>(MAX_DYNAMIC_TEXTURES);
    private final List<TextureEntry> retiring = new ArrayList<>(PACKETS_PER_FRAME);
    private final BitSet protectedTextures = new BitSet(MAX_DYNAMIC_TEXTURES + 2);
    private final AtlasPatchStream patches = new AtlasPatchStream();
    private long captureTime;
    private int scenePixels;
    private boolean needsId;
    private Upload uploading;
    private boolean preferPatch = true;
    private boolean preferIdEviction = true;

    DynamicTextureStream() {
        resetIds();
    }

    void reset() {
        if (uploading != null) {
            uploading.discard();
            uploading = null;
        }
        textures.clear();
        lru.clear();
        requested.clear();
        retiring.clear();
        protectedTextures.clear();
        patches.reset();
        resetIds();
        scenePixels = 0;
        needsId = false;
        preferPatch = true;
        preferIdEviction = true;
    }

    private void resetIds() {
        freeIds.clear();
        for (int id = DYNAMIC_BLOCK_ATLAS + 1; id < MAX_DYNAMIC_TEXTURES + 2; id++) {
            freeIds.addLast(id);
        }
    }

    BitSet beginCapture(LocalTransport.Connection connection, long now) {
        if (connection.canQueueDynamic(DYNAMIC_TEXTURE_TRANSFER)) {
            finishTransfer();
        }
        captureTime = now;
        protectedTextures.clear();
        needsId = false;
        return protectedTextures;
    }

    void trackBlockAtlas(TextureAtlas blocks) {
        patches.track(DYNAMIC_BLOCK_ATLAS, blocks, blocks.getTexture().getMipLevels());
    }

    void atlasAnimated(TextureAtlas atlas) {
        patches.atlasAnimated(atlas);
    }

    int use(Minecraft minecraft, Identifier location) {
        if (location == null) {
            return DYNAMIC_WHITE;
        }
        if (location.equals(TextureAtlas.LOCATION_BLOCKS)) {
            return DYNAMIC_BLOCK_ATLAS;
        }
        AbstractTexture texture = minecraft.getTextureManager().getTexture(location);
        GpuTexture gpu = texture.getTexture();
        TextureEntry entry = textures.get(location);
        boolean gpuOpen = gpu != null && !gpu.isClosed();
        if (entry != null && (!gpuOpen || texture != entry.source || gpu != entry.gpu)) {
            // A new GPU object can have different UVs. Previous snapshots keep their old lease.
            textures.remove(location);
            requested.remove(entry);
            patches.forget(entry.id);
            entry = null;
        }
        if (!gpuOpen) {
            return -1;
        }
        int revision = texture instanceof DynamicTextureRevision versioned ? versioned.minecraftUe$textureRevision() : 0;
        if (entry == null) {
            int width = gpu.getWidth(0);
            int height = gpu.getHeight(0);
            if (width <= 0 || height <= 0 || width > MAX_ATLAS_EDGE || height > MAX_ATLAS_EDGE
                    || width * height > MAX_DYNAMIC_TEXTURE_PIXELS || !canExport(texture, gpu)) {
                return -1;
            }
            if (freeIds.isEmpty()) {
                needsId = true;
                return -1;
            }
            entry = new TextureEntry(location, freeIds.removeFirst(), texture, gpu, width, height, revision);
            textures.put(location, entry);
        } else if (revision != entry.revision) {
            patches.forget(entry.id);
            entry.revision = revision;
        }
        lru.remove(entry);
        lru.add(entry);
        protectedTextures.set(entry.id);
        if (entry.needsUpload() && entry.retry.ready(captureTime)
                && (uploading == null || uploading.entry != entry || uploading.revision != revision)) {
            requested.add(entry);
        }
        return entry.pixels > 0 ? entry.id : -1;
    }

    private static boolean canExport(AbstractTexture source, GpuTexture gpu) {
        return source instanceof TextureAtlas || source instanceof DynamicTexture dynamic && dynamic.getPixels() != null
                || gpu.getDepthOrLayers() == 1 && (source instanceof ReloadableTexture || canReadback(gpu));
    }

    private static boolean canReadback(GpuTexture gpu) {
        return (gpu.usage() & GpuTexture.USAGE_COPY_SRC) != 0
                && (gpu.getFormat() == GpuFormat.RGBA8_UNORM || gpu.getFormat() == GpuFormat.R8_UNORM);
    }

    private boolean isCurrent(TextureEntry entry) {
        return textures.get(entry.location) == entry && !entry.gpu.isClosed() && entry.source.getTexture() == entry.gpu;
    }

    private void finishTransfer() {
        for (TextureEntry victim : retiring) {
            scenePixels -= victim.pixels;
            freeIds.addLast(victim.id);
        }
        retiring.clear();
        if (uploading != null && uploading.row == uploading.entry.height) {
            // TCP ordered the last row before any mesh that can now reference the ID.
            TextureEntry entry = uploading.entry;
            int pixels = entry.width * entry.height;
            scenePixels += pixels - entry.pixels;
            entry.pixels = pixels;
            entry.publishedRevision = uploading.revision;
            entry.retry.reset();
            if (entry.source instanceof TextureAtlas atlas && isCurrent(entry) && uploading.revision == entry.revision) {
                patches.track(entry.id, atlas, 1);
            }
            uploading.discard();
            uploading = null;
        }
    }

    void flush(Minecraft minecraft, LocalTransport.Connection connection, int scene, long now) {
        if (!connection.canQueueDynamic(DYNAMIC_TEXTURE_TRANSFER)) {
            return;
        }
        finishTransfer();
        if (uploading != null && (uploading.failure != null || !isCurrent(uploading.entry))) {
            Upload upload = uploading;
            if (!abortUpload(connection, scene, now, upload.failure) || upload.row != 0) {
                return;
            }
        }
        // Continuous ID pressure must leave transfer turns for textures that already have a lease.
        if (preferIdEviction && evictForId(connection, scene)) {
            return;
        }
        // Rows, patches and evictions all use one transfer slot. A patch cannot overtake its base or eviction.
        if (preferPatch && patches.publish(connection)) {
            preferPatch = false;
            preferIdEviction = true;
        } else if (flushRows(minecraft, connection, scene, now)) {
            preferPatch = true;
            preferIdEviction = true;
            if (retiring.isEmpty()) {
                patches.capture(scene, now);
            }
        } else if (!evictForId(connection, scene)) {
            patches.capture(scene, now);
            if (patches.publish(connection)) {
                preferPatch = false;
                preferIdEviction = true;
            }
        }
    }

    private boolean evictForId(LocalTransport.Connection connection, int scene) {
        if (!needsId || !freeIds.isEmpty() || !evict(connection, scene, 0, null)) {
            return false;
        }
        preferIdEviction = false;
        return true;
    }

    private boolean canEvict(TextureEntry entry) {
        return !protectedTextures.get(entry.id) && (uploading == null || uploading.entry != entry)
                && !patches.hasReadback(entry.id);
    }

    private int recoverablePixels() {
        int pixels = 0;
        for (TextureEntry entry : lru) {
            if (canEvict(entry)) {
                pixels += entry.pixels;
            }
        }
        return pixels;
    }

    private boolean evict(LocalTransport.Connection connection, int scene, int requiredPixels, TextureEntry incoming) {
        List<TextureEntry> victims = new ArrayList<>(PACKETS_PER_FRAME);
        int availablePixels = 0;
        for (TextureEntry entry : lru) {
            if (entry == incoming || !canEvict(entry) || (requiredPixels > 0 && entry.pixels == 0)) {
                continue;
            }
            if (victims.size() < PACKETS_PER_FRAME) {
                victims.add(entry);
            }
            availablePixels += entry.pixels;
            if (availablePixels >= requiredPixels) {
                List<ByteBuffer> frames = new ArrayList<>(victims.size());
                for (TextureEntry victim : victims) {
                    frames.add(frame(DYNAMIC_TEXTURE_EVICT, Integer.BYTES * 2).putInt(scene).putInt(victim.id).flip());
                }
                if (!connection.sendDynamic(DYNAMIC_TEXTURE_TRANSFER, frames)) {
                    return false;
                }
                for (TextureEntry victim : victims) {
                    textures.remove(victim.location, victim);
                    lru.remove(victim);
                    requested.remove(victim);
                    patches.forget(victim.id);
                }
                retiring.addAll(victims);
                return true;
            }
        }
        return false;
    }

    private boolean abortUpload(LocalTransport.Connection connection, int scene, long now, RuntimeException failure) {
        Upload upload = uploading;
        if (upload.row > 0) {
            ByteBuffer cancel = frame(DYNAMIC_TEXTURE_ROWS, DYNAMIC_TEXTURE_HEADER_BYTES)
                    .putInt(scene).putInt(upload.entry.id).putLong(0).flip();
            if (!connection.sendDynamic(DYNAMIC_TEXTURE_TRANSFER, List.of(cancel))) {
                return false;
            }
        }
        if (failure != null) {
            recordFailure(upload.entry, now, failure);
        }
        upload.discard();
        uploading = null;
        return true;
    }

    private boolean flushRows(Minecraft minecraft, LocalTransport.Connection connection, int scene, long now) {
        if (uploading == null) {
            var candidates = requested.iterator();
            int recoverable = -1;
            while (candidates.hasNext()) {
                TextureEntry entry = candidates.next();
                if (!isCurrent(entry) || !entry.needsUpload() || !entry.retry.ready(now)) {
                    candidates.remove();
                    continue;
                }
                int needed = scenePixels - entry.pixels + entry.width * entry.height - MAX_DYNAMIC_SCENE_PIXELS;
                if (needed > 0) {
                    if (recoverable < 0) {
                        recoverable = recoverablePixels();
                    }
                    int otherPixels = recoverable - (canEvict(entry) ? entry.pixels : 0);
                    if (needed <= otherPixels && evict(connection, scene, needed, entry)) {
                        return true;
                    }
                    continue;
                }
                candidates.remove();
                try {
                    uploading = beginUpload(minecraft, entry);
                } catch (IOException | RuntimeException failure) {
                    recordFailure(entry, now, failure);
                }
                break;
            }
        }
        if (uploading == null || uploading.rows == null) {
            return false;
        }
        Upload upload = uploading;
        int width = upload.entry.width;
        int height = upload.entry.height;
        PixelRows rows = upload.rows;
        try {
            List<ByteBuffer> packets = new ArrayList<>(PACKETS_PER_FRAME);
            int row = upload.row;
            for (int packet = 0; row < height && packet < PACKETS_PER_FRAME; packet++) {
                int count = Math.min(height - row, ATLAS_PACKET_BYTES / (width * Integer.BYTES));
                int size = DYNAMIC_TEXTURE_HEADER_BYTES + width * count * Integer.BYTES;
                ByteBuffer frame = frame(DYNAMIC_TEXTURE_ROWS, size).putInt(scene).putInt(upload.entry.id)
                        .putShort((short) width).putShort((short) height)
                        .putShort((short) row).putShort((short) count);
                rows.write(frame.order(ByteOrder.LITTLE_ENDIAN), row, count);
                packets.add(frame.order(ByteOrder.BIG_ENDIAN).position(frame.capacity()).flip());
                row += count;
            }
            if (connection.sendDynamic(DYNAMIC_TEXTURE_TRANSFER, packets)) {
                upload.row = row;
                return true;
            }
        } catch (RuntimeException failure) {
            upload.failure = failure;
            return abortUpload(connection, scene, now, failure) && upload.row > 0;
        }
        return false;
    }

    private Upload beginUpload(Minecraft minecraft, TextureEntry entry) throws IOException {
        int width = entry.width;
        int height = entry.height;
        Upload upload = new Upload(entry);
        if (entry.source instanceof TextureAtlas atlas) {
            List<TerrainAtlas.Sprite> sprites = ((TextureAtlasAccessor) atlas).minecraftUe$getSprites()
                    .stream().map(TerrainAtlas.Sprite::from).toList();
            upload.rows = (packet, first, count) -> {
                int start = packet.position();
                for (TerrainAtlas.Sprite sprite : sprites) {
                    sprite.writeRows(packet, start, width, 0, first, first + count, null);
                }
            };
        } else if (entry.source instanceof DynamicTexture dynamic && dynamic.getPixels() != null) {
            // DynamicTexture can be replaced or rewritten while packets are being sent.
            NativeImage image = dynamic.getPixels();
            if (image.getWidth() != width || image.getHeight() != height) {
                throw new IOException("Dynamic texture CPU image dimensions changed");
            }
            int[] abgr = image.getPixelsABGR();
            upload.rows = (packet, first, count) -> {
                for (int index = first * width; index < (first + count) * width; index++) {
                    packet.putInt(ARGB.fromABGR(abgr[index]));
                }
            };
        } else if (entry.source instanceof ReloadableTexture reloadable && entry.gpu.getDepthOrLayers() == 1) {
            var contents = reloadable.loadContents(minecraft.getResourceManager());
            NativeImage image = contents.image();
            if (image.getWidth() != width || image.getHeight() != height) {
                contents.close();
                throw new IOException("Reloaded texture dimensions changed");
            }
            upload.closePixels = contents::close;
            upload.rows = (packet, first, count) -> {
                for (int y = first; y < first + count; y++) {
                    for (int x = 0; x < width; x++) {
                        packet.putInt(image.getPixel(x, y));
                    }
                }
            };
        } else if (entry.gpu.getDepthOrLayers() == 1 && canReadback(entry.gpu)) {
            upload.readback();
        } else {
            throw new IOException("Dynamic texture source is no longer readable");
        }
        return upload;
    }

    private static void recordFailure(TextureEntry entry, long now, Exception failure) {
        int delayMs = entry.retry.fail(now);
        LOGGER.warn("Could not export dynamic texture {} (retry in {} ms)", entry.location, delayMs, failure);
    }

    @FunctionalInterface
    private interface PixelRows {
        void write(ByteBuffer packet, int first, int count);
    }

    private static final class TextureEntry {
        final Identifier location;
        final int id;
        final AbstractTexture source;
        final GpuTexture gpu;
        final int width;
        final int height;
        final TextureReadbackRetry retry = new TextureReadbackRetry();
        int revision;
        int publishedRevision;
        int pixels;

        private TextureEntry(Identifier location, int id, AbstractTexture source, GpuTexture gpu,
                             int width, int height, int revision) {
            this.location = location;
            this.id = id;
            this.source = source;
            this.gpu = gpu;
            this.width = width;
            this.height = height;
            this.revision = revision;
        }

        boolean needsUpload() {
            return pixels == 0 || revision != publishedRevision;
        }
    }

    private static final class Upload {
        final TextureEntry entry;
        final int revision;
        volatile PixelRows rows;
        volatile RuntimeException failure;
        Runnable closePixels;
        volatile boolean cancelled;
        int row;

        private Upload(TextureEntry entry) {
            this.entry = entry;
            this.revision = entry.revision;
        }

        void readback() {
            GpuTexture gpu = entry.gpu;
            int width = entry.width;
            int height = entry.height;
            boolean grayscale = gpu.getFormat() == GpuFormat.R8_UNORM;
            int bytes = width * height * (grayscale ? 1 : Integer.BYTES);
            var device = RenderSystem.getDevice();
            GpuBuffer staging = device.createBuffer(() -> "Minecraft UE dynamic texture readback",
                    GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, bytes);
            try {
                device.createCommandEncoder().copyTextureToBuffer(gpu, staging, 0, () -> {
                    byte[] pixels;
                    try (staging) {
                        if (cancelled) {
                            return;
                        }
                        pixels = new byte[bytes];
                        try (var mapped = staging.map(true, false)) {
                            mapped.data().get(pixels);
                        }
                    } catch (RuntimeException failure) {
                        if (!cancelled) {
                            this.failure = failure;
                        }
                        return;
                    }
                    rows = (packet, first, count) -> {
                        for (int index = first * width; index < (first + count) * width; index++) {
                            if (grayscale) {
                                packet.putInt((Byte.toUnsignedInt(pixels[index]) << 24) | 0x00ffffff);
                            } else {
                                int offset = index * Integer.BYTES;
                                packet.put(pixels[offset + 2]).put(pixels[offset + 1])
                                        .put(pixels[offset]).put(pixels[offset + 3]);
                            }
                        }
                    };
                }, 0);
            } catch (RuntimeException failure) {
                staging.close();
                throw failure;
            }
        }

        void discard() {
            cancelled = true;
            if (closePixels != null) {
                closePixels.run();
            }
        }
    }
}
