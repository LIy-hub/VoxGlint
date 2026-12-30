package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.LongArrayList;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongSet;

/** Breadth first over the two coarsest tiers, independent of the regular DFS. */
final class VoxyCoveragePages {
    static final int MIN_DETAIL = VoxyLodIndex.ROOT_DETAIL - 1;
    final LongLinkedOpenHashSet pending = new LongLinkedOpenHashSet();
    private final LongArrayList roots = new LongArrayList();
    private final int limit;
    private int cursor;
    private boolean discover = true;
    private boolean yieldToRefinement;
    private int chunkX, chunkZ;

    VoxyCoveragePages(int limit) { this.limit = limit; }

    void move(int x, int z) {
        if (chunkX == (x >> 4) && chunkZ == (z >> 4)) return;
        chunkX = x >> 4;
        chunkZ = z >> 4;
        requestDiscovery();
    }

    void requestDiscovery() { discover = true; }

    void restart() {
        pending.clear();
        roots.clear();
        cursor = 0;
        discover = true;
    }

    boolean prefersCoverage() { return !yieldToRefinement && !pending.isEmpty(); }
    void choseCoverage() { yieldToRefinement = true; }
    void choseRefinement() { yieldToRefinement = false; }

    int discover(ExternalLodProvider.View view, VoxyLodProjection projection, VoxyLodIndex index, LongSet sent, int budget) {
        if (pending.size() >= limit) return 0;
        if (cursor >= roots.size() * 9 && discover) {
            discover = false;
            cursor = 0;
            index.roots(roots);
            roots.unstableSort((a, b) -> Integer.compare(distance(view, a), distance(view, b)));
        }
        int tested = 0;
        while (tested < budget && cursor < roots.size() * 9 && pending.size() < limit) {
            int child = cursor - roots.size();
            long key = child < 0 ? roots.getLong(cursor) : VoxyLodIndex.child(roots.getLong(child / 8), child % 8);
            ++cursor;
            ++tested;
            if (!sent.contains(key) && index.presence(key) != 0
                    && VoxyLodProvider.baseRange(view, projection, index, key, 0))
                pending.add(key);
        }
        return tested;
    }

    private static int distance(ExternalLodProvider.View view, long key) {
        int edge = VoxyLodIndex.ROOT_EDGE;
        return view.distance(VoxyLodProvider.x(key) * edge, VoxyLodProvider.z(key) * edge, edge);
    }
}
