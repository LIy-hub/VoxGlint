package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.MeshData;
import com.mojang.logging.LogUtils;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.util.ARGB;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import net.minecraft.world.phys.Vec3;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicLong;
import org.slf4j.Logger;


final class SectionMeshEncoder {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final boolean TRACE_FLUIDS = Boolean.getBoolean("minecraftue.fluidTrace");
    private static final AtomicLong LAST_LIMIT_WARN_NS = new AtomicLong();

    private SectionMeshEncoder() {}

    private static void warnThrottled(String message, Object... args) {
        long now = System.nanoTime();
        long prev = LAST_LIMIT_WARN_NS.get();
        if (now - prev >= 5_000_000_000L && LAST_LIMIT_WARN_NS.compareAndSet(prev, now)) {
            LOGGER.warn(message, args);
        }
    }

    static ByteBuffer encode(SectionPos pos, Map<ChunkSectionLayer, MeshData> layers, SectionCapture capture) {
        return encode(pos, layers, capture, null);
    }

    static ByteBuffer encode(SectionPos pos, Map<ChunkSectionLayer, MeshData> layers, SectionCapture capture,
                             ByteBuffer volume) {
        long rawTotal = 0;
        for (var entry : layers.entrySet()) {
            var state = entry.getValue().drawState();
            if (!McLayers.quads(state) || state.vertexCount() % 4 != 0) {
                throw new IllegalArgumentException("Unsupported section topology " + state);
            }
            rawTotal += state.vertexCount();
        }
        boolean trimmed = rawTotal > BridgeWire.MAX_SECTION_VERTICES;
        int[] layerQuadLimits = new int[McLayers.COUNT];
        long total = 0;
        if (trimmed) {
            warnThrottled("Section {} has {} vertices (limit {}); trimming excess geometry instead of falling back",
                    pos, rawTotal, BridgeWire.MAX_SECTION_VERTICES);
            long remaining = BridgeWire.MAX_SECTION_VERTICES;
            for (var entry : layers.entrySet()) {
                int vertices = entry.getValue().drawState().vertexCount();
                int allowed = (int) Math.min(vertices, remaining);
                allowed -= allowed % 4;
                layerQuadLimits[McLayers.index(entry.getKey())] = allowed / 4;
                remaining -= allowed;
                total += allowed;
            }
        } else {
            for (var entry : layers.entrySet()) {
                layerQuadLimits[McLayers.index(entry.getKey())] = entry.getValue().drawState().vertexCount() / 4;
            }
            total = rawTotal;
        }

        int[] counts = new int[BridgeWire.TERRAIN_BUCKETS];
        byte[][] sourceBuckets = new byte[McLayers.COUNT][];
        byte[][] sourceLevels = new byte[sourceBuckets.length][];
        for (var entry : layers.entrySet()) {
            var layer = entry.getKey();
            var mesh = entry.getValue();
            int rawVertices = mesh.drawState().vertexCount();
            int ordinal = McLayers.index(layer);
            sourceLevels[ordinal] = new byte[rawVertices / 4];
            if (!trimmed) {
                sourceBuckets[ordinal] = capture.bucketsFor(layer, rawVertices, counts, sourceLevels[ordinal]);
            } else {
                sourceBuckets[ordinal] = capture.bucketsFor(layer, rawVertices,
                        new int[BridgeWire.TERRAIN_BUCKETS], sourceLevels[ordinal]);
                countTrimmedQuads(mesh, layerQuadLimits[ordinal], sourceBuckets[ordinal], counts);
            }
        }

        int waterCount = counts[BridgeWire.WATER] / 4;
        int geometryBytes = BridgeWire.SECTION_HEADER_BYTES + (int) (total / 4) * BridgeWire.SECTION_QUAD_BYTES;
        int baseBytes = geometryBytes + BridgeWire.SECTION_WATER_HEADER_BYTES + waterCount * BridgeWire.WATER_FACE_BYTES;
        // The optional volume shares the mesh lease, cancellation and atomic edit batch.
        // An oversized legacy body always takes priority over the optional extension.
        int volumeBytes = volume != null && baseBytes + volume.remaining() < BridgeWire.MAX_SECTION_FRAME_BYTES
                ? volume.remaining() : 0;
        ByteBuffer frame = BridgeWire.frame(BridgeWire.SECTION_MESH, baseBytes + volumeBytes);
        frame.putInt(pos.x()).putInt(pos.y()).putInt(pos.z());
        for (int count : counts) {
            frame.putInt(count);
        }

        ByteBuffer[] targets = new ByteBuffer[BridgeWire.TERRAIN_BUCKETS];
        int offset = frame.position();
        for (int bucket = 0; bucket < counts.length; bucket++) {
            int bytes = counts[bucket] / 4 * BridgeWire.SECTION_QUAD_BYTES;
            if (bytes != 0) {
                targets[bucket] = frame.slice(offset, bytes);
                offset += bytes;
            }
        }
        frame.position(offset);
        frame.putInt(waterCount).putInt(0);
        ByteBuffer waterFaces = frame.slice(frame.position(), waterCount * BridgeWire.WATER_FACE_BYTES);
        var shores = new ArrayList<Shore>();
        for (var entry : layers.entrySet()) {
            var layer = entry.getKey();
            int ordinal = McLayers.index(layer);
            encodeLayer(targets, entry.getValue(), layerQuadLimits[ordinal], sourceBuckets[ordinal],
                    capture.water(), capture.waterRuns(layer), pos.origin(), waterFaces, shores, capture, layer, sourceLevels[ordinal]);
        }
        frame.position(5 + baseBytes);
        if (volumeBytes != 0) frame.put(volume.duplicate());
        frame.flip();
        if (shores.isEmpty()) {
            return finish(capture, frame, geometryBytes, volumeBytes);
        }

        int maxShores = Math.max(0, (BridgeWire.MAX_SECTION_FRAME_BYTES - 1 - baseBytes) / BridgeWire.SHORE_SEGMENT_BYTES);
        int shoreCount = Math.min(shores.size(), maxShores);
        if (shoreCount < shores.size()) {
            warnThrottled("Section {} shore records ({}) exceed frame limit; truncating to {}",
                    pos, shores.size(), shoreCount);
        }
        if (shoreCount == 0) {
            return finish(capture, frame, geometryBytes, volumeBytes);
        }
        int payloadSize = Math.addExact(baseBytes, Math.multiplyExact(shoreCount, BridgeWire.SHORE_SEGMENT_BYTES));
        if (payloadSize + volumeBytes >= BridgeWire.MAX_SECTION_FRAME_BYTES) volumeBytes = 0;
        ByteBuffer complete = BridgeWire.frame(BridgeWire.SECTION_MESH, payloadSize + volumeBytes);
        frame.position(5).limit(5 + baseBytes);
        complete.put(frame);
        complete.putInt(5 + geometryBytes + Integer.BYTES, shoreCount);
        for (int i = 0; i < shoreCount; i++) {
            Shore shore = shores.get(i);
            shore.segment().write(complete, shore.bucket(), shore.quad());
        }
        if (volumeBytes != 0) complete.put(volume.duplicate());
        return finish(capture, complete.flip(), geometryBytes, volumeBytes);
    }

    private static ByteBuffer finish(SectionCapture capture, ByteBuffer frame, int geometry, int voxelBytes) {
        if (capture == null || capture.fluidRuns == null) return frame;
        var extended = capture.fluidRuns.finish(frame, geometry, voxelBytes, BridgeWire.MAX_SECTION_FRAME_BYTES);
        if (extended != null) {
            if (TRACE_FLUIDS && extended != frame) {
                LOGGER.info("Fluid faces section=({},{},{}) bytes={} encoding={} id@bucket=count{}",
                        frame.getInt(5), frame.getInt(9), frame.getInt(13), extended.remaining() - frame.remaining(),
                        extended.getInt(extended.limit() - 12) < 0 ? "dense" : "runs", capture.fluidRuns.describe());
            }
            return extended;
        }
        warnThrottled("Fluid profile metadata exceeds section capacity, retaining complete legacy mesh");
        return frame;
    }

    private static void countTrimmedQuads(MeshData mesh, int quadLimit, byte[] buckets, int[] counts) {
        var state = mesh.drawState();
        ByteBuffer indices = mesh.indexBuffer();
        if (indices != null) {
            indices.order(ByteOrder.nativeOrder());
        }
        for (int quad = 0; quad < quadLimit; quad++) {
            int first = quad * 4;
            if (indices != null) {
                first = McLayers.shortIndices(state)
                        ? Short.toUnsignedInt(indices.getShort(quad * 6 * Short.BYTES))
                        : indices.getInt(quad * 6 * Integer.BYTES);
            }
            if (first < 0 || first % 4 != 0 || first >= state.vertexCount()) {
                throw new IllegalArgumentException("Invalid sorted quad vertex " + first);
            }
            int bucket = buckets[first / 4] & SectionCapture.BUCKET_MASK;
            counts[bucket] += 4;
        }
    }

    private record Shore(int bucket, int quad, WaterCapture.Segment segment) {}

    private static WaterCapture.Cell findWaterCell(List<WaterCapture.Run> runs, int sourceQuad) {
        int low = 0;
        int high = runs.size();
        while (low < high) {
            int middle = (low + high) >>> 1;
            if (runs.get(middle).firstQuad() <= sourceQuad) {
                low = middle + 1;
            } else {
                high = middle;
            }
        }
        if (low == 0) throw new IllegalStateException("Missing fluid source for quad " + sourceQuad);
        return runs.get(low - 1).cell();
    }

    private static void encodeLayer(ByteBuffer[] targets, MeshData mesh, int quadLimit, byte[] buckets,
                                    WaterCapture water, List<WaterCapture.Run> runs, BlockPos base,
                                    ByteBuffer waterFaces, List<Shore> shores, SectionCapture capture, ChunkSectionLayer layer, byte[] levels) {
        var state = mesh.drawState();
        var faces = new McSectionVertices(mesh, layer);
        ByteBuffer indices = mesh.indexBuffer();
        if (indices != null) {
            indices.order(ByteOrder.nativeOrder());
        }
        for (int quad = 0; quad < quadLimit; quad++) {
            int first = quad * 4;
            if (indices != null) {
                // Minecraft sorts the translucent layer by emitting six indices per quad.
                first = McLayers.shortIndices(state)
                        ? Short.toUnsignedInt(indices.getShort(quad * 6 * Short.BYTES))
                        : indices.getInt(quad * 6 * Integer.BYTES);
            }
            // The sort changes quad order, not the source vertices to which the metadata belongs.
            if (first < 0 || first % 4 != 0 || first >= state.vertexCount()) {
                throw new IllegalArgumentException("Invalid sorted quad vertex " + first);
            }
            int entry = buckets[first / 4] & 0xff;
            int bucket = entry & SectionCapture.BUCKET_MASK;
            int faceFlags = entry & (BridgeWire.FACE_VEGETATION | BridgeWire.FACE_EMISSION_MASK);
            int sourceLevel = levels[first/4];
            if (sourceLevel > 0) faceFlags |= 0x40;
            ByteBuffer target = targets[bucket];
            int targetQuad = target.position() / BridgeWire.SECTION_QUAD_BYTES;
            if (capture.fluidRuns != null)
                capture.fluidRuns.emit(McLayers.index(layer), first / 4, bucket, targetQuad);
            var vertices = faces.select(first);
            int face = faceIndex(vertices.data, vertices.position, vertices.stride);
            WaterCapture.Cell waterCell = bucket == BridgeWire.WATER ? findWaterCell(runs, first / 4) : null;
            boolean waterTop = waterCell != null && (face == Direction.UP.get3DDataValue()
                    || face == BridgeWire.GEOMETRIC_NORMAL
                    || face == Direction.DOWN.get3DDataValue()
                    && vertices.y(0) - (waterCell.pos().getY() & 15) > 0.003f);
            int faceOffset = target.position();
            target.put((byte) (face | faceFlags));
            int lava = capture.lavaOwner(layer,first/4);
            int[] lavaUV = lava >= 0 ? new int[4] : null;
            Vec3[] geometry = lava >= 0 || bucket == BridgeWire.WATER || (bucket != BridgeWire.FOLIAGE && !(bucket == BridgeWire.CUTOUT_NO_SHADOW && (faceFlags & BridgeWire.FACE_VEGETATION) != 0))
                    && face != BridgeWire.GEOMETRIC_NORMAL && face != Direction.DOWN.get3DDataValue() ? new Vec3[4] : null;
            int skyLight = 0;
            for (int vertex = first; vertex < first + 4; vertex++) {
                int corner = vertex - first;
                float x = vertices.x(corner);
                float y = vertices.y(corner);
                float z = vertices.z(corner);
                if (waterCell != null) y = WaterCapture.exportedVertexY(waterCell, x, y, z);
                if (geometry != null) geometry[vertex - first] = new Vec3(x, y, z);
                float u = vertices.u(corner), v = vertices.v(corner);
                if (lavaUV != null) lavaUV[vertex-first] = Math.round(BridgeMath.clamp(u,0,1)*65535) << 16 | Math.round(BridgeMath.clamp(v,0,1)*65535);
                target.putFloat(x).putFloat(y).putFloat(z)
                        .putFloat(u).putFloat(v);
                int tint = vertices.color(corner);
                if (capture.exportLavaFlow && bucket == BridgeWire.SOLID && (faceFlags & BridgeWire.FACE_VEGETATION) != 0) {
                    int motion = capture.lavaCorner(base, x, y, z);
                    tint = Integer.rotateRight(motion, 8); // Packed RGBA to the shared ARGB vertex format.
                } else if (waterTop) {
                    tint = water.surfaceColor(waterCell.pos(), x, z, tint);
                }
                target.put((byte) ARGB.red(tint)).put((byte) ARGB.green(tint))
                        .put((byte) ARGB.blue(tint)).put((byte) ARGB.alpha(tint));
                // The lamp's own vanilla propagated light would otherwise make even its handle self-lit.
                int block = sourceLevel > 0 ? sourceLevel : lava < 0 && (entry & SectionCapture.MATERIAL_LIGHT_BIT) == 0
                        ? vertices.block(corner) >>> 4 & 15 : 0;
                int sky = vertices.sky(corner) >>> 4 & 15;
                skyLight = Math.max(skyLight, sky);
                target.put((byte) ((sky << 4) | block));
            }
            if (lavaUV != null) target.put(faceOffset,(byte)(face | (faceFlags & 0xc0) | capture.addLavaFace(lava,geometry,lavaUV,face) << 3));
            if (waterCell != null) {
                water.writeFace(waterFaces, waterCell, geometry, skyLight);
            } else if (geometry != null) {
                for (var contact : water.contacts(base, geometry, face)) {
                    shores.add(new Shore(bucket, targetQuad, contact));
                }
            }
        }
    }

    private static int faceIndex(ByteBuffer vertices, int first, int stride) {
        // BLOCK has no normal attribute. On an axis-aligned face all four vertices share one coordinate.
        float x = vertices.getFloat(first);
        float y = vertices.getFloat(first + 4);
        float z = vertices.getFloat(first + 8);
        float ax = vertices.getFloat(first + stride) - x;
        float ay = vertices.getFloat(first + stride + 4) - y;
        float az = vertices.getFloat(first + stride + 8) - z;
        float bx = vertices.getFloat(first + stride * 2) - x;
        float by = vertices.getFloat(first + stride * 2 + 4) - y;
        float bz = vertices.getFloat(first + stride * 2 + 8) - z;
        float cx = vertices.getFloat(first + stride * 3) - x;
        float cy = vertices.getFloat(first + stride * 3 + 4) - y;
        float cz = vertices.getFloat(first + stride * 3 + 8) - z;
        float nx = ay * bz - az * by + by * cz - bz * cy;
        float ny = az * bx - ax * bz + bz * cx - bx * cz;
        float nz = ax * by - ay * bx + bx * cy - by * cx;

        if (ax == 0 && bx == 0 && cx == 0 && nx != 0) {
            return (nx > 0 ? Direction.EAST : Direction.WEST).get3DDataValue();
        }
        if (ay == 0 && by == 0 && cy == 0 && ny != 0) {
            return (ny > 0 ? Direction.UP : Direction.DOWN).get3DDataValue();
        }
        if (az == 0 && bz == 0 && cz == 0 && nz != 0) {
            return (nz > 0 ? Direction.SOUTH : Direction.NORTH).get3DDataValue();
        }
        return BridgeWire.GEOMETRIC_NORMAL;
    }
}
