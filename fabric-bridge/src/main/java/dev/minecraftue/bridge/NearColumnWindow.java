package dev.minecraftue.bridge;

import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.phys.Vec3;

import java.util.Set;

/** Client thread. Exact row spans of the vanilla footprint and the one-column sampling border. */
final class NearColumnWindow {
    static boolean canRefill(boolean refillEnabled, boolean rescan, boolean urgent, boolean announcedBatch) {
        return !rescan && !urgent && (refillEnabled || !announcedBatch);
    }

    private int[] spans = new int[0];

    private int span(int radius, int row) {
        if (Math.abs(row) > radius) return -1;
        if (spans.length != radius + 1) {
            spans = new int[radius + 1];
            int half = radius;
            for (int z = 0; z <= radius; z++) {
                while (half >= 0 && !McChunks.inView(0, 0, radius, half, z)) half--;
                spans[z] = half;
            }
        }
        return spans[Math.abs(row)];
    }

    void difference(ChunkPos from, ChunkPos to, int radius, Set<ChunkPos> touched) {
        if (from.equals(to)) return;
        addOutside(from, to, radius, true, touched);
        addOutside(to, from, radius, true, touched);
        addOutside(from, to, radius, false, touched);
        addOutside(to, from, radius, false, touched);
    }

    // Add A minus B. Only the two ends of each intersecting row can differ.
    void addOutside(ChunkPos a, ChunkPos b, int radius, boolean border, Set<ChunkPos> result) {
        int extent = border ? radius + 1 : radius;
        for (int dz = -extent; dz <= extent; dz++) {
            int z = McWorld.z(a) + dz;
            int half = border ? extent : span(radius, dz);
            int other = border ? (Math.abs(z - McWorld.z(b)) <= extent ? extent : -1) : span(radius, z - McWorld.z(b));
            int first = McWorld.x(a) - half;
            int last = McWorld.x(a) + half;
            if (other < 0) {
                for (int x = first; x <= last; x++) result.add(new ChunkPos(x, z));
            } else {
                int stop = Math.min(last, McWorld.x(b) - other - 1);
                for (int x = first; x <= stop; x++) result.add(new ChunkPos(x, z));
                for (int x = Math.max(first, McWorld.x(b) + other + 1); x <= last; x++) result.add(new ChunkPos(x, z));
            }
        }
    }

    static ChunkPos predict(ChunkPos center, Vec3 before, Vec3 eye, int radius) {
        if (before == null) return center;
        double x = eye.x - before.x;
        double z = eye.z - before.z;
        double speed = Math.hypot(x, z);
        if (speed < 0.6 || speed > 12.0) return center;
        double scale = Math.min(12.0, 16.0 * Math.min(3, radius / 2) / speed);
        return new ChunkPos((int) Math.floor((eye.x + x * scale) / 16.0),
                (int) Math.floor((eye.z + z * scale) / 16.0));
    }
}
