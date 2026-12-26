package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.blockentity.BeaconRenderer;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.block.entity.BeaconBlockEntity;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import static dev.minecraftue.bridge.BridgeWire.*;

final class BeaconSceneStream {
    private Map<BlockPos, List<Segment>> published = Map.of();
    private long nextScanNs;

    void reset() {
        published = Map.of();
        nextScanNs = 0;
    }

    void tick(LocalTransport.Connection connection, int scene, ClientLevel level) {
        long now = System.nanoTime();
        if (now - nextScanNs < 0 || !connection.controlShm.supports(ControlSharedMemory.CAP_BEACON_BEAMS)
                || !connection.canQueueDynamic(BEACON_TRANSFER)) {
            return;
        }
        nextScanNs = now + 100_000_000L;
        Map<BlockPos, List<Segment>> current = collect(level);
        List<ByteBuffer> updates = new ArrayList<>();
        current.forEach((pos, segments) -> {
            if (!segments.equals(published.get(pos))) {
                updates.add(encode(scene, pos, segments));
            }
        });
        for (BlockPos pos : published.keySet()) {
            if (!current.containsKey(pos)) {
                updates.add(encode(scene, pos, List.of()));
            }
        }
        if (!updates.isEmpty() && connection.sendDynamic(BEACON_TRANSFER, updates)) {
            published = current;
        }
    }

    private static Map<BlockPos, List<Segment>> collect(ClientLevel level) {
        Map<BlockPos, List<Segment>> beams = new HashMap<>();
        var cache = level.getChunkSource();
        var chunks = cache.storage.chunks;
        for (int slot = 0; slot < chunks.length(); ++slot) {
            var chunk = chunks.get(slot);
            if (chunk == null || chunk.getBlockEntities().isEmpty()) {
                continue;
            }
            var pos = chunk.getPos();
            // The storage can still hold an entry from before a view-center update.
            if (McChunks.loaded(cache, pos) != chunk) {
                continue;
            }
            for (var block : chunk.getBlockEntities().values()) {
                if (block instanceof BeaconBlockEntity beacon && !beacon.isRemoved()) {
                    var beam = beacon.getBeamSections();
                    if (beam.isEmpty()) {
                        continue;
                    }
                    List<Segment> segments = new ArrayList<>(beam.size());
                    for (int i = 0; i < beam.size(); ++i) {
                        var part = beam.get(i);
                        int height = i + 1 == beam.size() ? BeaconRenderer.MAX_RENDER_Y : part.getHeight();
                        segments.add(new Segment(height, beamRgb(part.getColor())));
                    }
                    beams.put(beacon.getBlockPos(), segments);
                }
            }
        }
        return beams;
    }

    private static int beamRgb(int argb) { return argb & 0xFFFFFF; }

    // The old beacon renderer consumes linear combinations of dye RGB triples.
    private static int beamRgb(float[] channels) {
        return Math.round(channels[0] * 255) << 16 | Math.round(channels[1] * 255) << 8
                | Math.round(channels[2] * 255);
    }

    private static ByteBuffer encode(int scene, BlockPos base, List<Segment> segments) {
        ByteBuffer update = frame(BEACON_BEAM, BEACON_BEAM_HEADER_BYTES + segments.size() * BEACON_SEGMENT_BYTES)
                .putInt(scene).putInt(base.getX()).putInt(base.getY()).putInt(base.getZ()).putShort((short) segments.size());
        for (Segment segment : segments) {
            update.putShort((short) segment.height).putInt(segment.rgb);
        }
        return update.flip();
    }

    private record Segment(int height, int rgb) {}
}
