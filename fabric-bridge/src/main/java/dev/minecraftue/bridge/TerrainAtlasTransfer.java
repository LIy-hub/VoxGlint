package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;
import org.slf4j.Logger;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.function.BooleanSupplier;
import java.util.function.Predicate;

final class TerrainAtlasTransfer implements AutoCloseable {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int MAX_PACKETS_PER_TICK = 32;
    private static final long CACHE_REPLY_TIMEOUT_NS = TimeUnit.SECONDS.toNanos(15);
    private static final long CACHE_PREPARE_TIMEOUT_NS = TimeUnit.SECONDS.toNanos(180);
    private static final Executor ROW_READER = Executors.newSingleThreadExecutor(
            task -> BridgeThreads.daemon("Minecraft UE atlas row transfer", task));

    private final TerrainAtlasCache.Entry entry;
    private final TerrainAtlasCache.Layout exportLayout;
    private final int legacyDownscaleShift;
    private final ArrayBlockingQueue<ByteBuffer> pendingRows = new ArrayBlockingQueue<>(MAX_PACKETS_PER_TICK * 2);
    private long offeredAt;
    private boolean boundsHandled;
    private boolean rowTransfer;
    private boolean cacheAccepted;
    private boolean boundsSent;
    private volatile boolean closed;
    private volatile boolean rowsRead;
    private volatile IOException readFailure;

    TerrainAtlasTransfer(TextureAtlas atlas, ResourceManager resources, boolean supportsExtendedAtlas) {
        this(preparedAtlas(atlas, resources), supportsExtendedAtlas);
    }

    private static TerrainAtlasCache.Entry preparedAtlas(TextureAtlas atlas, ResourceManager resources) {
        var prepared = ((TerrainAtlasCache.Prepared) atlas).minecraftUe$getPreparedAtlas();
        if (prepared == null) {
            try {
                prepared = TerrainAtlasCache.prepareOnDemand(atlas, resources);
            } catch (IOException failure) {
                throw new IllegalStateException("No prepared block atlas for this resource generation", failure);
            }
        }
        var texture = McAtlas.size(atlas);
        if (texture.width() != prepared.size.sourceWidth() || texture.height() != prepared.size.sourceHeight()
                || texture.mips() != prepared.size.sourceMips()) {
            throw new IllegalStateException("Prepared block atlas dimensions differ from the current texture");
        }
        return prepared;
    }

    TerrainAtlasTransfer(TerrainAtlasCache.Entry prepared, boolean supportsExtendedAtlas) {
        entry = prepared.retain();
        int maxEdge = supportsExtendedAtlas ? BridgeWire.MAX_ATLAS_EDGE : BridgeWire.LEGACY_MAX_ATLAS_EDGE;
        int maxMips = supportsExtendedAtlas ? BridgeWire.MAX_ATLAS_MIPS : BridgeWire.LEGACY_MAX_ATLAS_MIPS;
        int shift = 0;
        while ((prepared.size.width() >> shift) > maxEdge || (prepared.size.height() >> shift) > maxEdge) {
            shift++;
        }
        legacyDownscaleShift = shift;
        int exportW = Math.max(1, prepared.size.width() >> shift);
        int exportH = Math.max(1, prepared.size.height() >> shift);
        int exportMips = BridgeMath.clamp(prepared.size.mips() - shift, 1, maxMips);
        while (exportMips > 1 && (Math.min(exportW, exportH) >> (exportMips - 1)) == 0) {
            exportMips--;
        }
        exportLayout = new TerrainAtlasCache.Layout(exportW, exportH, exportMips,
                prepared.size.sourceWidth(), prepared.size.sourceHeight(), prepared.size.sourceMips(),
                prepared.size.scaleShift() + shift);
    }

    TerrainAtlasCache.Layout layout() {
        return exportLayout;
    }

    Map<Identifier, TerrainEmission.Color> emissionColors() {
        return entry.emissionColors;
    }

    boolean flush(LocalTransport.Connection connection, int scene) {
        return flush(scene, connection.controlShm.peerCapabilities(), connection.atlasReply,
                connection::canQueueTerrain, connection::sendTerrain);
    }

    boolean flush(int scene, long capabilities, long reply, BooleanSupplier canQueue, Predicate<ByteBuffer> send) {
        // One transfer belongs to one scene. A rejected cache reference reuses the same layout for row streaming.
        if (!boundsHandled) {
            // The pre-merge voxel renderer used bit 33 for lava flow and rejects message 58.
            // It always advertised that bit with lava (35), before flow moved to bit 36.
            boolean boundsAdvertised = (capabilities & ControlSharedMemory.CAP_ATLAS_SPRITE_BOUNDS) != 0;
            if (boundsAdvertised && (capabilities & ControlSharedMemory.CAP_LAVA) != 0
                    && (capabilities & ControlSharedMemory.CAP_LAVA_FLOW) == 0) {
                LOGGER.warn("Ambiguous v30 lava/atlas capabilities (bits 33+35 without 36). "
                        + "Skipping atlas bounds for scene {}. Use the matching VoxGlint renderer.", scene);
            } else if (boundsAdvertised) {
                if (!canQueue.getAsBoolean()) return false;
                var bounds = spriteBounds(scene, exportLayout, entry.spriteBounds);
                if (bounds != null) {
                    int bytes = bounds.remaining();
                    if (!send.test(bounds)) return false;
                    boundsSent = true;
                    LOGGER.info("Minecraft UE atlas sprite bounds sent scene={} ({}x{}, mips={}, bytes={})",
                            scene, exportLayout.width(), exportLayout.height(), exportLayout.mips(), bytes);
                }
            }
            boundsHandled = true;
        }
        if (!rowTransfer) {
            boolean cacheLayoutCompatible = legacyDownscaleShift == 0 && exportLayout.mips() == entry.size.mips();
            if (!entry.shared || !cacheLayoutCompatible) {
                startRows(scene);
            } else if (offeredAt == 0) {
                var request = BridgeWire.frame(BridgeWire.ATLAS_REFERENCE,
                                4 + TerrainAtlasCache.KEY_BYTES + TerrainAtlasCache.HASH_BYTES)
                        .putInt(scene).put(entry.key).put(entry.checksum).flip();
                if (send.test(request)) {
                    offeredAt = System.nanoTime();
                }
                return false;
            } else {
                int status = (int) (reply & 255);
                boolean matchingScene = (int) (reply >>> 8) == scene;
                if (matchingScene && status == BridgeWire.ATLAS_CACHE_READY) {
                    cacheAccepted = send.test(BridgeWire.frame(BridgeWire.ATLAS_USE, 4).putInt(scene).flip());
                    return cacheAccepted;
                }
                long timeout = matchingScene && status == BridgeWire.ATLAS_CACHE_PREPARING
                        ? CACHE_PREPARE_TIMEOUT_NS : CACHE_REPLY_TIMEOUT_NS;
                if ((matchingScene && status == BridgeWire.ATLAS_CACHE_REJECTED)
                        || System.nanoTime() - offeredAt >= timeout) {
                    startRows(scene);
                } else {
                    return false;
                }
            }
        }

        if (readFailure != null) {
            throw new UncheckedIOException("Could not stream terrain atlas fallback", readFailure);
        }
        for (int i = 0; i < MAX_PACKETS_PER_TICK && canQueue.getAsBoolean(); i++) {
            var frame = pendingRows.peek();
            if (frame == null || !send.test(frame)) {
                break;
            }
            pendingRows.remove();
        }
        return rowsRead && pendingRows.isEmpty();
    }

    HeightTransfer takeHeightTransfer(int scene, long capabilities) {
        if (!cacheAccepted || !boundsSent || !HeightTransfer.allowed(capabilities) || legacyDownscaleShift != 0
                || exportLayout.mips() != entry.size.mips() || entry.height == null) return null;
        try {
            return HeightTransfer.create(scene, entry.key, entry.height);
        } catch (RuntimeException failure) {
            LOGGER.warn("Ignoring optional terrain height transfer", failure);
            return null;
        }
    }

    static ByteBuffer spriteBounds(int scene, TerrainAtlasCache.Layout layout, List<TerrainAtlas.SpriteBounds> sprites) {
        var unique = new LongLinkedOpenHashSet(Math.min(sprites.size(), BridgeWire.MAX_ATLAS_SPRITES));
        for (var sprite : sprites) {
            var rect = sprite.project(layout.width(), layout.height(), layout.scaleShift());
            if (rect.empty()) continue;
            // The four u16 fields are already in big-endian wire order.
            unique.add((long) rect.minX() << 48 | (long) rect.minY() << 32 | (long) rect.maxX() << 16 | rect.maxY());
            if (unique.size() > BridgeWire.MAX_ATLAS_SPRITES) {
                LOGGER.warn("Scene {} exceeds the {} sprite limit, sending the atlas without sprite bounds",
                        scene, BridgeWire.MAX_ATLAS_SPRITES);
                return null;
            }
        }
        if (unique.isEmpty()) {
            LOGGER.warn("Scene {} has no nonempty sprite rectangles, sending the atlas without sprite bounds", scene);
            return null;
        }
        var frame = BridgeWire.frame(BridgeWire.ATLAS_SPRITE_BOUNDS, BridgeWire.ATLAS_SPRITE_BOUNDS_HEADER_BYTES
                + unique.size() * BridgeWire.ATLAS_SPRITE_BOUNDS_ENTRY_BYTES);
        frame.putInt(scene).putShort((short) layout.width()).putShort((short) layout.height())
                .putShort((short) layout.mips()).putShort((short) 0).putInt(unique.size());
        for (var it = unique.iterator(); it.hasNext();) frame.putLong(it.nextLong());
        return frame.flip();
    }

    private void startRows(int scene) {
        rowTransfer = true;
        var data = entry.retain();
        LOGGER.info("Minecraft UE terrain atlas row transfer scene={} ({}x{}, mips={}, legacyShift={})",
                scene, exportLayout.width(), exportLayout.height(), exportLayout.mips(), legacyDownscaleShift);
        ROW_READER.execute(() -> {
            try (data) {
                streamRows(data);
            } catch (IOException failure) {
                readFailure = failure;
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            } finally {
                rowsRead = true;
            }
        });
    }

    private void streamRows(TerrainAtlasCache.Entry data) throws IOException, InterruptedException {
        var cachedSize = data.size;
        long textureStride = cachedSize.textureBytes();
        for (int typeIndex = 0; typeIndex < TerrainAtlas.TEXTURES.length; typeIndex++) {
            int type = TerrainAtlas.TEXTURES[typeIndex];
            long textureBase = TerrainAtlasCache.HEADER_BYTES + (long) typeIndex * textureStride;
            for (int exportMip = 0; exportMip < exportLayout.mips() && !closed; exportMip++) {
                int exportW = exportLayout.width() >> exportMip;
                int exportH = exportLayout.height() >> exportMip;
                int targetSrcMip = exportMip + legacyDownscaleShift;
                int actualSrcMip = Math.min(targetSrcMip, cachedSize.mips() - 1);
                int extraShift = targetSrcMip - actualSrcMip;
                long mipOffset = textureBase + cachedSize.textureBytes(actualSrcMip);
                int srcW = cachedSize.width() >> actualSrcMip;
                if (extraShift == 0) {
                    long offset = mipOffset;
                    for (int row = 0; row < exportH && !closed;) {
                        int rows = Math.min(exportH - row, Math.max(1, BridgeWire.ATLAS_PACKET_BYTES / (exportW * 4)));
                        var frame = TerrainAtlas.rowHeader(type, exportMip, exportLayout.mips(), exportW, exportH, row, rows);
                        TerrainAtlasCache.read(data.channel, frame, offset);
                        offset += (long) exportW * rows * 4;
                        row += rows;
                        frame.flip();
                        offerFrame(frame);
                    }
                    continue;
                }
                int scale = 1 << extraShift;
                int srcH = cachedSize.height() >> actualSrcMip;
                ByteBuffer srcBand = ByteBuffer.allocate(srcW * scale * Integer.BYTES).order(ByteOrder.LITTLE_ENDIAN);
                for (int row = 0; row < exportH && !closed;) {
                    int maxRows = Math.max(1, BridgeWire.ATLAS_PACKET_BYTES / (exportW * 4));
                    int rows = Math.min(exportH - row, maxRows);
                    var frame = TerrainAtlas.rowHeader(type, exportMip, exportLayout.mips(), exportW, exportH, row, rows);
                    int pixelStart = frame.position();
                    frame.order(ByteOrder.LITTLE_ENDIAN);
                    for (int r = 0; r < rows && !closed; r++) {
                        int sy = Math.min((row + r) * scale, srcH - scale);
                        srcBand.clear();
                        TerrainAtlasCache.read(data.channel, srcBand, mipOffset + (long) sy * srcW * Integer.BYTES);
                        int dstOffset = pixelStart + r * exportW * Integer.BYTES;
                        for (int x = 0; x < exportW; x++) {
                            int sx = x * scale;
                            int packed = downsampleBlock(type, srcBand, srcW, sx, scale);
                            frame.putInt(dstOffset + x * Integer.BYTES, packed);
                        }
                    }
                    frame.order(ByteOrder.BIG_ENDIAN).position(frame.capacity()).flip();
                    offerFrame(frame);
                    row += rows;
                }
            }
        }
    }

    private static int downsampleBlock(int type, ByteBuffer srcBand, int srcW, int sx, int scale) {
        int currentW = scale;
        if (scale == 2) {
            int p00 = srcBand.getInt(sx * Integer.BYTES);
            int p10 = srcBand.getInt((sx + 1) * Integer.BYTES);
            int p01 = srcBand.getInt((srcW + sx) * Integer.BYTES);
            int p11 = srcBand.getInt((srcW + sx + 1) * Integer.BYTES);
            return reduce4(type, p00, p10, p01, p11);
        }
        int[] scratch = new int[scale * scale];
        for (int y = 0; y < scale; y++) {
            for (int x = 0; x < scale; x++) {
                scratch[y * scale + x] = srcBand.getInt((y * srcW + sx + x) * Integer.BYTES);
            }
        }
        while (currentW > 1) {
            int nextW = currentW / 2;
            for (int y = 0; y < nextW; y++) {
                for (int x = 0; x < nextW; x++) {
                    int p00 = scratch[(y * 2) * currentW + (x * 2)];
                    int p10 = scratch[(y * 2) * currentW + (x * 2 + 1)];
                    int p01 = scratch[(y * 2 + 1) * currentW + (x * 2)];
                    int p11 = scratch[(y * 2 + 1) * currentW + (x * 2 + 1)];
                    scratch[y * nextW + x] = reduce4(type, p00, p10, p01, p11);
                }
            }
            currentW = nextW;
        }
        return scratch[0];
    }

    private static int reduce4(int type, int p00, int p10, int p01, int p11) {
        if (type == BridgeWire.ATLAS_ROWS) {
            return TerrainAtlas.averageArgb4(p00, p10, p01, p11);
        }
        return type == BridgeWire.NORMAL_ATLAS_ROWS
                ? LabPbr.averageNormal(p00, p10, p01, p11)
                : LabPbr.averagePacked(p00, p10, p01, p11);
    }

    private void offerFrame(ByteBuffer frame) throws InterruptedException {
        while (!closed && !pendingRows.offer(frame, 100, TimeUnit.MILLISECONDS)) {
            // Stop waiting if a new scene has replaced this stream.
        }
    }

    @Override
    public void close() {
        closed = true;
        entry.close();
    }
}
