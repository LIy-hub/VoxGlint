package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.blaze3d.textures.GpuTexture;
import com.mojang.logging.LogUtils;
import dev.minecraftue.api.DynamicTexture.Rect;
import dev.minecraftue.bridge.translator.DirtyRectMerger;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.AbstractTexture;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.resources.Identifier;
import net.minecraft.util.ARGB;
import org.slf4j.Logger;

import java.io.IOException;
import java.lang.ref.WeakReference;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.BitSet;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.Function;
import java.util.function.Predicate;

import static dev.minecraftue.bridge.BridgeWire.*;

final class DynamicTextureStream {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int PACKETS_PER_FRAME = 16;
    private static final int MAX_EVICTIONS_PER_TURN = 32;
    private final TextureAccess<AbstractTexture> sourceAccess = new TextureAccess<>(McTextures::gpu);
    private final Map<Identifier, TextureEntry> textures = new HashMap<>();
    private final Map<dev.minecraftue.api.DynamicTexture, TextureEntry> managed = new LinkedHashMap<>();
    private final TextureEntry[] entriesById = new TextureEntry[MAX_DYNAMIC_TEXTURES + 2];
    private final Set<TextureEntry> lru = new LinkedHashSet<>();
    private final Set<TextureEntry> requested = new LinkedHashSet<>();
    private final ArrayDeque<Integer> freeIds = new ArrayDeque<>(MAX_DYNAMIC_TEXTURES);
    private final List<TextureEntry> retiring = new ArrayList<>(MAX_EVICTIONS_PER_TURN);
    private final BitSet protectedTextures = new BitSet(MAX_DYNAMIC_TEXTURES + 2);
    private final AtlasPatchStream patches = new AtlasPatchStream();
    private int maxIds = MAX_DYNAMIC_TEXTURES;
    private int maxEdge = MAX_ATLAS_EDGE;
    private long maxTexturePixels = MAX_DYNAMIC_TEXTURE_PIXELS;
    private long maxScenePixels = MAX_DYNAMIC_SCENE_PIXELS;
    private long captureTime;
    private long scenePixels;
    private long nextLease = 1;
    private long unavailableUses;
    private boolean needsId;
    private Upload uploading;
    private boolean preferPatch = true;
    private boolean preferManagedPatch = true;
    private boolean preferIdEviction = true;

    DynamicTextureStream() {
        resetIds();
    }

    void configure(boolean extendedAtlas) {
        maxIds = extendedAtlas ? MAX_DYNAMIC_TEXTURES : LEGACY_MAX_DYNAMIC_TEXTURES;
        maxEdge = extendedAtlas ? MAX_ATLAS_EDGE : LEGACY_MAX_ATLAS_EDGE;
        maxTexturePixels = extendedAtlas ? MAX_DYNAMIC_TEXTURE_PIXELS : LEGACY_MAX_DYNAMIC_TEXTURE_PIXELS;
        maxScenePixels = extendedAtlas ? MAX_DYNAMIC_SCENE_PIXELS : LEGACY_MAX_DYNAMIC_SCENE_PIXELS;
        if (textures.isEmpty() && managed.isEmpty() && retiring.isEmpty() && uploading == null) {
            resetIds();
        }
    }

    static int computeScaleShift(int width, int height, int maxEdge, long maxPixels) {
        int shift = 0;
        while (scaledEdge(width, shift) > maxEdge || scaledEdge(height, shift) > maxEdge
                || (long) scaledEdge(width, shift) * scaledEdge(height, shift) > maxPixels) {
            shift++;
        }
        return shift;
    }

    static int scaledEdge(int edge, int shift) {
        return Math.max(1, (edge + (1 << shift) - 1) >> shift);
    }

    // Approximate colour from the last complete upload. Animated atlas patches
    // still change the rendered sprite, but don't require a new light readback.
    EmissionClusters.Swatch emissionSwatch(int id) {
        TextureEntry e = entryById(id);
        return e == null || e.needsUpload() ? null : e.swatch;
    }

    TextureAtlas atlas(Minecraft client, int id) {
        if (id == DYNAMIC_BLOCK_ATLAS) return McAtlas.blocks(client);
        TextureEntry entry = entryById(id);
        return entry == null || entry.managed != null ? null : McTextureSource.atlasOf(entry.source);
    }

    void reset() {
        if (uploading != null) {
            uploading.discard();
            uploading = null;
        }
        textures.clear();
        sourceAccess.reset();
        managed.clear();
        Arrays.fill(entriesById, null);
        lru.clear();
        requested.clear();
        retiring.clear();
        protectedTextures.clear();
        patches.reset();
        resetIds();
        scenePixels = 0;
        needsId = false;
        preferPatch = true;
        preferManagedPatch = true;
        preferIdEviction = true;
    }

    private void resetIds() {
        freeIds.clear();
        for (int id = DYNAMIC_BLOCK_ATLAS + 1; id < maxIds + 2; id++) {
            freeIds.addLast(id);
        }
    }

    BitSet beginCapture(LocalTransport.Connection connection, long now) {
        captureTime = now;
        if (connection.canQueueDynamic(DYNAMIC_TEXTURE_TRANSFER)) {
            finishTransfer();
        }
        protectedTextures.clear();
        needsId = false;
        return protectedTextures;
    }

    void trackBlockAtlas(TextureAtlas blocks, int exportMipCount, int scaleShift) {
        patches.track(DYNAMIC_BLOCK_ATLAS, blocks, exportMipCount, scaleShift);
    }

    void atlasAnimated(TextureAtlas atlas) {
        patches.atlasAnimated(atlas);
    }

    boolean isTextureIdLive(int id) {
        if (id == DYNAMIC_WHITE || id == DYNAMIC_BLOCK_ATLAS) {
            return true;
        }
        TextureEntry entry = entryById(id);
        return entry != null && entry.pixels > 0 && isCurrent(entry);
    }

    long textureLease(int id) {
        if (id == DYNAMIC_WHITE || id == DYNAMIC_BLOCK_ATLAS) {
            return 1;
        }
        TextureEntry entry = entryById(id);
        return entry == null ? 0 : entry.lease;
    }

    private TextureEntry entryById(int id) {
        return id > DYNAMIC_BLOCK_ATLAS && id < entriesById.length ? entriesById[id] : null;
    }

    void touchLiveTexture(int id) {
        if (id > DYNAMIC_BLOCK_ATLAS && !protectedTextures.get(id) && isTextureIdLive(id)) {
            touch(entriesById[id]);
        }
    }

    long unavailableUses() {
        return unavailableUses;
    }

    private void touch(TextureEntry entry) {
        lru.remove(entry);
        lru.add(entry);
        protectedTextures.set(entry.id);
    }

    private int unavailableTexture() {
        unavailableUses++;
        return -1;
    }

    /** A registered source can lose its GPU allocation across reloads, even before it has an export lease. */
    static final class TextureAccess<S> {
        private record Pending<S>(WeakReference<S> source, TextureReadbackRetry retry) {}
        private final LinkedHashMap<Identifier, Pending<S>> pending = new LinkedHashMap<>();
        private final Function<S, GpuTexture> resolve;

        TextureAccess(Function<S, GpuTexture> resolve) { this.resolve = resolve; }

        GpuTexture open(Identifier location, S source, long now) {
            var previous = pending.get(location);
            boolean same = previous != null && previous.source().get() == source;
            if (same && !previous.retry().ready(now)) return null;
            GpuTexture gpu;
            try {
                gpu = resolve.apply(source);
            } catch (IllegalStateException failure) {
                // In 26.2 AbstractTexture.getTexture throws only for a null handle. Preserve errors from mod overrides.
                if (!"Texture does not exist, can't get it before something initializes it".equals(failure.getMessage())) {
                    throw failure;
                }
                gpu = null;
            }
            if (gpu != null && !gpu.isClosed()) {
                if (previous != null) pending.remove(location);
                return gpu;
            }
            var retry = same ? previous.retry() : new TextureReadbackRetry();
            if (!same) {
                pending.put(location, new Pending<>(new WeakReference<>(source), retry));
                if (pending.size() > MAX_DYNAMIC_TEXTURES) OrderedEntries.removeFirst(pending);
            }
            LOGGER.warn("Dynamic texture {} has {} (retry in {} ms)", location,
                    gpu == null ? "no GPU allocation" : "a closed GPU allocation", retry.fail(now));
            return null;
        }

        void reset() { pending.clear(); }
    }

    int use(Minecraft minecraft, Identifier location) {
        return use(minecraft, location, false);
    }

    int useApiResource(Minecraft minecraft, Identifier location) {
        return use(minecraft, location, true);
    }

    private int use(Minecraft minecraft, Identifier location, boolean explicitResource) {
        if (location == null) {
            return DYNAMIC_WHITE;
        }
        if (location.equals(TextureAtlas.LOCATION_BLOCKS)) {
            return DYNAMIC_BLOCK_ATLAS;
        }
        AbstractTexture texture = minecraft.getTextureManager().getTexture(location);
        // Vanilla creates a SimpleTexture containing the missing-image pixels when the resource is absent.
        // That substitute must not make an explicit Translator claim replace the native model.
        if (explicitResource && McTextures.missing(minecraft, location, texture)) {
            unavailableTexture();
            return DynamicAdmission.RESOURCE_ABSENT;
        }
        GpuTexture gpu = sourceAccess.open(location, texture, captureTime);
        TextureEntry entry = textures.get(location);
        if (entry != null && (texture != entry.source || gpu != entry.gpu)) {
            // A new GPU object can have different UVs. Previous snapshots keep their old lease.
            textures.remove(location);
            requested.remove(entry);
            patches.forget(entry.id);
            entry = null;
        }
        if (gpu == null) {
            return unavailableTexture();
        }
        int revision = texture instanceof DynamicTextureRevision versioned ? versioned.minecraftUe$textureRevision() : 0;
        if (entry == null) {
            int srcWidth = gpu.getWidth(0);
            int srcHeight = gpu.getHeight(0);
            if (srcWidth <= 0 || srcHeight <= 0 || !McTextures.canExport(texture, gpu)) {
                return unavailableTexture();
            }
            if (freeIds.isEmpty()) {
                needsId = true;
                return unavailableTexture();
            }
            int scaleShift = computeScaleShift(srcWidth, srcHeight, maxEdge, maxTexturePixels);
            int width = scaledEdge(srcWidth, scaleShift);
            int height = scaledEdge(srcHeight, scaleShift);
            entry = new TextureEntry(location, freeIds.removeFirst(), ++nextLease, texture, gpu,
                    srcWidth, srcHeight, width, height, scaleShift, revision);
            textures.put(location, entry);
            entriesById[entry.id] = entry;
        } else if (revision != entry.revision) {
            patches.forget(entry.id);
            entry.revision = revision;
        }
        touch(entry);
        if (entry.needsUpload() && entry.retry.ready(captureTime)
                && (uploading == null || uploading.entry != entry || uploading.revision != revision)) {
            requested.add(entry);
        }
        return entry.pixels > 0 ? entry.id : unavailableTexture();
    }

    int useManaged(dev.minecraftue.api.DynamicTexture texture) {
        TextureEntry entry = managed.get(texture);
        if (entry == null) {
            if (freeIds.isEmpty()) {
                needsId = true;
                return unavailableTexture();
            }
            entry = new TextureEntry(freeIds.removeFirst(), ++nextLease, texture);
            managed.put(texture, entry);
            entriesById[entry.id] = entry;
        }
        touch(entry);
        if (entry.pixels == 0 && (uploading == null || uploading.entry != entry)) requested.add(entry);
        return entry.pixels > 0 ? entry.id : unavailableTexture();
    }

    private boolean isCurrent(TextureEntry entry) {
        if (entry.managed != null) return managed.get(entry.managed) == entry;
        return textures.get(entry.location) == entry
                && sourceAccess.open(entry.location, entry.source, captureTime) == entry.gpu;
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
            long pixels = (long) entry.width * entry.height;
            scenePixels += pixels - entry.pixels;
            entry.pixels = pixels;
            entry.publishedRevision = uploading.revision;
            entry.swatch = uploading.swatch;
            entry.retry.reset();
            TextureAtlas atlas = McTextureSource.atlasOf(entry.source);
            if (atlas != null && isCurrent(entry) && uploading.revision == entry.revision) {
                patches.track(entry.id, atlas, 1, entry.scaleShift);
            }
            uploading.discard();
            uploading = null;
        }
    }

    void flush(Minecraft minecraft, LocalTransport.Connection connection, int scene, long now,
               Predicate<dev.minecraftue.api.DynamicTexture> ownsTexture) {
        if (!connection.canQueueDynamic(DYNAMIC_TEXTURE_TRANSFER)) {
            return;
        }
        finishTransfer();
        if (uploading != null && (uploading.failure != null || !isCurrent(uploading.entry)
                || (uploading.entry.managed != null && !ownsTexture.test(uploading.entry.managed)))) {
            Upload upload = uploading;
            if (!abortUpload(connection, scene, now, upload.failure) || upload.row != 0) {
                return;
            }
        }
        if (evictReleased(connection, scene, ownsTexture)) return;
        // Continuous ID pressure must leave transfer turns for textures that already have a lease.
        if (preferIdEviction && evictForId(connection, scene)) {
            return;
        }
        // Rows, patches and evictions all use one transfer slot. A patch cannot overtake its base or eviction.
        if (preferPatch && publishPatch(connection, scene)) {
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
            if (publishPatch(connection, scene)) {
                preferPatch = false;
                preferIdEviction = true;
            }
        }
    }

    private boolean publishPatch(LocalTransport.Connection connection, int scene) {
        if (preferManagedPatch && publishManagedPatch(connection, scene)) {
            preferManagedPatch = false;
            return true;
        }
        if (patches.publish(connection)) {
            preferManagedPatch = true;
            return true;
        }
        return publishManagedPatch(connection, scene);
    }

    private boolean publishManagedPatch(LocalTransport.Connection connection, int scene) {
        TextureEntry sent = null;
        for (TextureEntry entry : managed.values()) {
            if (entry.pixels == 0) continue;
            if (entry.pending.isEmpty()) {
                entry.pending.addAll(DirtyRectMerger.merge(entry.width, entry.height, entry.managed.takeDirtyRects()));
            }
            if (entry.pending.isEmpty()) continue;
            var next = new ArrayDeque<>(entry.pending);
            var slice = DirtyRectMerger.takeSlice(next);
            int bytes = slice.stream().mapToInt(rect -> ATLAS_PATCH_REGION_BYTES + rect.width() * rect.height() * 4).sum();
            ByteBuffer packet = frame(ATLAS_PATCH, ATLAS_PATCH_HEADER_BYTES + bytes)
                    .putInt(scene).putInt(entry.id).putShort((short) slice.size());
            synchronized (entry.managed) {
                for (Rect rect : slice) {
                    packet.putShort((short) 0).putShort((short) rect.x()).putShort((short) rect.y())
                            .putShort((short) rect.width()).putShort((short) rect.height());
                    entry.managed.copyBgra(rect, packet);
                }
            }
            if (!connection.sendDynamic(DYNAMIC_TEXTURE_TRANSFER, List.of(packet.flip()))) return false;
            entry.pending = next;
            sent = entry;
            break;
        }
        if (sent == null) return false;
        managed.remove(sent.managed);
        managed.put(sent.managed, sent);
        return true;
    }

    private boolean evictReleased(LocalTransport.Connection connection, int scene,
                                  Predicate<dev.minecraftue.api.DynamicTexture> ownsTexture) {
        if (managed.isEmpty()) return false;
        List<TextureEntry> released = new ArrayList<>();
        for (TextureEntry entry : managed.values()) {
            if (!ownsTexture.test(entry.managed) && canEvict(entry)) {
                released.add(entry);
                if (released.size() == MAX_EVICTIONS_PER_TURN) break;
            }
        }
        return retire(connection, scene, released);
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

    private long recoverablePixels() {
        long pixels = 0;
        for (TextureEntry entry : lru) {
            if (canEvict(entry)) {
                pixels += entry.pixels;
            }
        }
        return pixels;
    }

    private boolean evict(LocalTransport.Connection connection, int scene, long requiredPixels, TextureEntry incoming) {
        List<TextureEntry> victims = new ArrayList<>(MAX_EVICTIONS_PER_TURN);
        long availablePixels = 0;
        for (TextureEntry entry : lru) {
            if (entry == incoming || !canEvict(entry) || (requiredPixels > 0 && entry.pixels == 0)) {
                continue;
            }
            victims.add(entry);
            availablePixels += entry.pixels;
            if (availablePixels >= requiredPixels || victims.size() >= MAX_EVICTIONS_PER_TURN) {
                break;
            }
        }
        return availablePixels >= requiredPixels && retire(connection, scene, victims);
    }

    private boolean retire(LocalTransport.Connection connection, int scene, List<TextureEntry> victims) {
        if (victims.isEmpty()) return false;
        List<ByteBuffer> frames = new ArrayList<>(victims.size());
        for (TextureEntry victim : victims) {
            frames.add(frame(DYNAMIC_TEXTURE_EVICT, Integer.BYTES * 2).putInt(scene).putInt(victim.id).flip());
        }
        if (!connection.sendDynamic(DYNAMIC_TEXTURE_TRANSFER, frames)) return false;
        for (TextureEntry victim : victims) {
            if (victim.managed != null) managed.remove(victim.managed);
            else textures.remove(victim.location, victim);
            entriesById[victim.id] = null;
            lru.remove(victim);
            requested.remove(victim);
            patches.forget(victim.id);
        }
        retiring.addAll(victims);
        return true;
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
            long recoverable = -1;
            while (candidates.hasNext()) {
                TextureEntry entry = candidates.next();
                if (!isCurrent(entry) || !entry.needsUpload() || !entry.retry.ready(now)) {
                    candidates.remove();
                    continue;
                }
                long needed = scenePixels - entry.pixels + (long) entry.width * entry.height - maxScenePixels;
                if (needed > 0) {
                    if (recoverable < 0) {
                        recoverable = recoverablePixels();
                    }
                    long otherPixels = recoverable - (canEvict(entry) ? entry.pixels : 0);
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
            int packetLimit = upload.entry.managed == null ? PACKETS_PER_FRAME : 1;
            int packetBytes = upload.entry.managed == null ? ATLAS_PACKET_BYTES : DirtyRectMerger.PATCH_BYTES_PER_FRAME - 21;
            int maxRows = Math.max(1, packetBytes / (width * Integer.BYTES));
            for (int packet = 0; row < height && packet < packetLimit; packet++) {
                int count = Math.min(height - row, maxRows);
                int size = DYNAMIC_TEXTURE_HEADER_BYTES + width * count * Integer.BYTES;
                ByteBuffer frame = frame(DYNAMIC_TEXTURE_ROWS, size).putInt(scene).putInt(upload.entry.id)
                        .putShort((short) width).putShort((short) height)
                        .putShort((short) row).putShort((short) count);
                int dataStart = frame.position();
                rows.write(frame.order(ByteOrder.LITTLE_ENDIAN), row, count);
                if (upload.swatch != null) upload.swatch.rows(frame, dataStart, row, count);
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
        int srcW = entry.srcWidth;
        int srcH = entry.srcHeight;
        int width = entry.width;
        int height = entry.height;
        Upload upload = new Upload(entry);
        var source = McTextureSource.inspect(entry.source);
        if (entry.managed != null) {
            entry.managed.takeDirtyRects();
            upload.rows = (packet, first, count) -> entry.managed.copyBgra(new Rect(0, first, width, count), packet);
        } else if (source.atlas() != null) {
            List<TerrainAtlas.Sprite> sprites = McAtlas.sprites(source.atlas())
                    .stream().map(TerrainAtlas.Sprite::from).toList();
            upload.rows = (packet, first, count) -> {
                int start = packet.position();
                for (TerrainAtlas.Sprite sprite : sprites) {
                    sprite.writeRows(packet, start, width, height, 0, entry.scaleShift, first, first + count, null);
                }
            };
        } else if (source.pixels() != null) {
            // DynamicTexture can be replaced or rewritten while packets are being sent.
            NativeImage image = source.pixels();
            if (image.getWidth() != srcW || image.getHeight() != srcH) {
                throw new IOException("Dynamic texture CPU image dimensions changed");
            }
            int[] abgr = McTextures.abgr(image);
            if (width == srcW && height == srcH) {
                upload.rows = (packet, first, count) -> {
                    for (int index = first * width; index < (first + count) * width; index++) {
                        packet.putInt(ARGB.fromABGR(abgr[index]));
                    }
                };
            } else {
                upload.rows = (packet, first, count) -> {
                    for (int y = first; y < first + count; y++) {
                        int sy0 = BridgeMath.clamp((y * srcH) / height, 0, srcH - 1);
                        int sy1 = BridgeMath.clamp(Math.max(sy0 + 1, ((y + 1) * srcH + height - 1) / height), sy0 + 1, srcH);
                        for (int x = 0; x < width; x++) {
                            int sx0 = BridgeMath.clamp((x * srcW) / width, 0, srcW - 1);
                            int sx1 = BridgeMath.clamp(Math.max(sx0 + 1, ((x + 1) * srcW + width - 1) / width), sx0 + 1, srcW);
                            packet.putInt(averageAbgrArrayBox(abgr, srcW, sx0, sy0, sx1, sy1));
                        }
                    }
                };
            }
        } else if (McTextures.reloadable(entry.source, entry.gpu)) {
            var contents = McTextures.load(minecraft, entry.location, entry.source);
            NativeImage image = contents.image();
            if (image.getWidth() != srcW || image.getHeight() != srcH) {
                contents.close();
                throw new IOException("Reloaded texture dimensions changed");
            }
            upload.closePixels = contents::close;
            if (width == srcW && height == srcH) {
                upload.rows = (packet, first, count) -> {
                    for (int y = first; y < first + count; y++) {
                        for (int x = 0; x < width; x++) {
                            packet.putInt(McAtlas.pixel(image, x, y));
                        }
                    }
                };
            } else {
                upload.rows = (packet, first, count) -> {
                    for (int y = first; y < first + count; y++) {
                        int sy0 = BridgeMath.clamp((y * srcH) / height, 0, srcH - 1);
                        int sy1 = BridgeMath.clamp(Math.max(sy0 + 1, ((y + 1) * srcH + height - 1) / height), sy0 + 1, srcH);
                        for (int x = 0; x < width; x++) {
                            int sx0 = BridgeMath.clamp((x * srcW) / width, 0, srcW - 1);
                            int sx1 = BridgeMath.clamp(Math.max(sx0 + 1, ((x + 1) * srcW + width - 1) / width), sx0 + 1, srcW);
                            packet.putInt(TerrainAtlas.averageArgbBox(image, 0, 0, sx0, sy0, sx1, sy1));
                        }
                    }
                };
            }
        } else if (McTextures.canReadback(entry.gpu)) {
            upload.readback();
        } else {
            throw new IOException("Dynamic texture source is no longer readable");
        }
        return upload;
    }

    private static int averageAbgrArrayBox(int[] abgr, int srcW, int x0, int y0, int x1, int y1) {
        long sumA = 0, sumR = 0, sumG = 0, sumB = 0;
        long rawR = 0, rawG = 0, rawB = 0;
        int count = 0;
        for (int sy = y0; sy < y1; sy++) {
            int row = sy * srcW;
            for (int sx = x0; sx < x1; sx++) {
                int argb = ARGB.fromABGR(abgr[row + sx]);
                int a = argb >>> 24;
                int r = (argb >>> 16) & 255;
                int g = (argb >>> 8) & 255;
                int b = argb & 255;
                sumA += a;
                sumR += (long) r * a;
                sumG += (long) g * a;
                sumB += (long) b * a;
                rawR += r;
                rawG += g;
                rawB += b;
                count++;
            }
        }
        if (count == 0) {
            return 0;
        }
        int a = (int) ((sumA + count / 2) / count);
        int r, g, b;
        if (sumA > 0) {
            long half = sumA / 2;
            r = (int) ((sumR + half) / sumA);
            g = (int) ((sumG + half) / sumA);
            b = (int) ((sumB + half) / sumA);
        } else {
            long half = count / 2;
            r = (int) ((rawR + half) / count);
            g = (int) ((rawG + half) / count);
            b = (int) ((rawB + half) / count);
        }
        return (a << 24) | (r << 16) | (g << 8) | b;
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
        final dev.minecraftue.api.DynamicTexture managed;
        ArrayDeque<Rect> pending;
        final int id;
        final long lease;
        final AbstractTexture source;
        final GpuTexture gpu;
        final int srcWidth;
        final int srcHeight;
        final int width;
        final int height;
        final int scaleShift;
        final TextureReadbackRetry retry = new TextureReadbackRetry();
        int revision;
        int publishedRevision;
        EmissionClusters.Swatch swatch;
        long pixels;

        private TextureEntry(Identifier location, int id, long lease, AbstractTexture source, GpuTexture gpu,
                             int srcWidth, int srcHeight, int width, int height, int scaleShift, int revision) {
            this.location = location;
            this.managed = null;
            this.id = id;
            this.lease = lease;
            this.source = source;
            this.gpu = gpu;
            this.srcWidth = srcWidth;
            this.srcHeight = srcHeight;
            this.width = width;
            this.height = height;
            this.scaleShift = scaleShift;
            this.revision = revision;
        }

        private TextureEntry(int id, long lease, dev.minecraftue.api.DynamicTexture managed) {
            this.location = null;
            this.id = id;
            this.lease = lease;
            this.managed = managed;
            pending = new ArrayDeque<>();
            source = null;
            gpu = null;
            srcWidth = width = managed.width();
            srcHeight = height = managed.height();
            scaleShift = 0;
        }

        boolean needsUpload() {
            return pixels == 0 || revision != publishedRevision;
        }
    }

    private static final class Upload {
        final TextureEntry entry;
        final EmissionClusters.Swatch swatch;
        final int revision;
        volatile PixelRows rows;
        volatile RuntimeException failure;
        Runnable closePixels;
        volatile boolean cancelled;
        int row;

        private Upload(TextureEntry entry) {
            this.entry = entry;
            // Bound the high-resolution proxy to the single vanilla atlas.
            // Unknown mod paths receive the same small proxy as entity skins.
            int samples = entry.location == null ? 0
                    : entry.location.getPath().equals("textures/atlas/particles.png")
                    && entry.location.getNamespace().equals("minecraft") ? 512 : 32;
            swatch = samples == 0 ? null : new EmissionClusters.Swatch(entry.width, entry.height, samples);
            this.revision = entry.revision;
        }

        void readback() throws IOException {
            GpuTexture gpu = entry.gpu;
            int srcMip = Math.min(entry.scaleShift, Math.max(0, gpu.getMipLevels() - 1));
            int readW = Math.max(1, gpu.getWidth(srcMip));
            int readH = Math.max(1, gpu.getHeight(srcMip));
            int width = entry.width;
            int height = entry.height;
            boolean grayscale = McTextures.grayscale(gpu);
            int bpp = grayscale ? 1 : Integer.BYTES;
            long totalBytes = (long) readW * readH * bpp;
            if (totalBytes <= 0 || totalBytes > Integer.MAX_VALUE) {
                throw new IOException("Dynamic texture GPU readback exceeds 2 GiB: " + readW + "x" + readH);
            }
            int bytes = (int) totalBytes;
            McTextures.read(gpu, srcMip, bytes, () -> cancelled, pixels -> {
                if (readW == width && readH == height) {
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
                } else {
                    rows = (packet, first, count) -> {
                        for (int y = first; y < first + count; y++) {
                            int sy0 = BridgeMath.clamp((y * readH) / height, 0, readH - 1);
                            int sy1 = BridgeMath.clamp(Math.max(sy0 + 1, ((y + 1) * readH + height - 1) / height), sy0 + 1, readH);
                            for (int x = 0; x < width; x++) {
                                int sx0 = BridgeMath.clamp((x * readW) / width, 0, readW - 1);
                                int sx1 = BridgeMath.clamp(Math.max(sx0 + 1, ((x + 1) * readW + width - 1) / width), sx0 + 1, readW);
                                packet.putInt(averageReadbackBox(pixels, readW, grayscale, sx0, sy0, sx1, sy1));
                            }
                        }
                    };
                }
            }, error -> failure = error);
        }

        private static int averageReadbackBox(byte[] pixels, int readW, boolean grayscale,
                                              int x0, int y0, int x1, int y1) {
            if (grayscale) {
                long sumA = 0;
                int count = 0;
                for (int sy = y0; sy < y1; sy++) {
                    int row = sy * readW;
                    for (int sx = x0; sx < x1; sx++) {
                        sumA += Byte.toUnsignedInt(pixels[row + sx]);
                        count++;
                    }
                }
                int a = count > 0 ? (int) ((sumA + count / 2) / count) : 0;
                return (a << 24) | 0x00ffffff;
            }
            long sumA = 0, sumR = 0, sumG = 0, sumB = 0;
            long rawR = 0, rawG = 0, rawB = 0;
            int count = 0;
            for (int sy = y0; sy < y1; sy++) {
                int row = sy * readW;
                for (int sx = x0; sx < x1; sx++) {
                    int offset = (row + sx) * Integer.BYTES;
                    int r = Byte.toUnsignedInt(pixels[offset]);
                    int g = Byte.toUnsignedInt(pixels[offset + 1]);
                    int b = Byte.toUnsignedInt(pixels[offset + 2]);
                    int a = Byte.toUnsignedInt(pixels[offset + 3]);
                    sumA += a;
                    sumR += (long) r * a;
                    sumG += (long) g * a;
                    sumB += (long) b * a;
                    rawR += r;
                    rawG += g;
                    rawB += b;
                    count++;
                }
            }
            if (count == 0) {
                return 0;
            }
            int a = (int) ((sumA + count / 2) / count);
            int r, g, b;
            if (sumA > 0) {
                long half = sumA / 2;
                r = (int) ((sumR + half) / sumA);
                g = (int) ((sumG + half) / sumA);
                b = (int) ((sumB + half) / sumA);
            } else {
                long half = count / 2;
                r = (int) ((rawR + half) / count);
                g = (int) ((rawG + half) / count);
                b = (int) ((rawB + half) / count);
            }
            return (a << 24) | (r << 16) | (g << 8) | b;
        }

        void discard() {
            cancelled = true;
            if (closePixels != null) {
                closePixels.run();
            }
        }
    }
}
