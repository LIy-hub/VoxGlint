package dev.minecraftue.bridge;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

/** Bounded work for one capture. Offscreen objects stay warm for camera turns in UE. */
final class DynamicSelection<T extends DynamicSelection.Candidate> {
    static final int WORLD_RANGE = 64;
    private static final double TIER0_MAX_DIST_SQ = 24.0 * 24.0;
    private static final double TIER1_MAX_DIST_SQ = 40.0 * 40.0;
    static final int LIMIT = 192;
    static final int PROBES = 24;
    private static final int FRONT_PER_TURN = 7;

    interface Candidate {
        boolean visible();
        boolean hookOnly();
        double priority();
    }

    private static final Comparator<Candidate> BY_PRIORITY = Comparator.comparingDouble(Candidate::priority);
    private static final Comparator<Candidate> BY_VIEW = Comparator.comparing(Candidate::visible).reversed()
            .thenComparing(BY_PRIORITY);
    private final List<T> front = new ArrayList<>(), rear = new ArrayList<>(), probes = new ArrayList<>();
    private int size;

    static int samplingStrideForDistanceSq(double distanceSq) {
        if (distanceSq <= TIER0_MAX_DIST_SQ) return 1;
        if (distanceSq <= TIER1_MAX_DIST_SQ) return 2;
        return 4;
    }

    static boolean shouldSampleThisTick(long tick, int stablePhaseHash, int stride, boolean hasValidCache) {
        // Packed block positions can share their low bits across an entire floor.
        int hash = stablePhaseHash;
        hash = (hash ^ (hash >>> 16)) * 0x7feb352d;
        hash = (hash ^ (hash >>> 15)) * 0x846ca68b;
        hash ^= hash >>> 16;
        return !hasValidCache || (tick & (stride - 1)) == (hash & (stride - 1));
    }

    static double priority(double distanceSq, boolean targeted, boolean player) {
        // Keep nearby players ahead of incidental item piles. More distant players get a 2x distance advantage.
        if (targeted) return -2;
        if (player && distanceSq <= TIER0_MAX_DIST_SQ) return -1 + distanceSq / (TIER0_MAX_DIST_SQ + 1);
        return player ? distanceSq * 0.25 : distanceSq;
    }

    void add(T item) {
        ++size;
        if (item.hookOnly()) probes.add(item);
        else (item.visible() ? front : rear).add(item);
    }

    int size() { return size; }

    /** Call once after gathering. Empty wildcard callbacks cannot displace known renderers or claims. */
    List<T> ordered() {
        int probeLimit = Math.min(probes.size(), Math.max(PROBES, LIMIT - front.size() - rear.size()));
        if (probes.size() > probeLimit) probes.sort(BY_VIEW);
        for (int i = 0; i < probeLimit; ++i) {
            T item = probes.get(i);
            (item.visible() ? front : rear).add(item);
        }
        front.sort(BY_PRIORITY);
        rear.sort(BY_PRIORITY);
        if (rear.isEmpty()) return front;
        if (front.isEmpty()) return rear;
        int count = Math.min(front.size() + rear.size(), LIMIT + PROBES);
        var result = new ArrayList<T>(count);
        int f = 0, r = 0;
        while (result.size() < count) {
            for (int j = 0; j < FRONT_PER_TURN && f < front.size() && result.size() < count; ++j) {
                result.add(front.get(f++));
            }
            if (r < rear.size() && result.size() < count) result.add(rear.get(r++));
        }
        return result;
    }
}
