package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.Long2ObjectOpenHashMap;
import it.unimi.dsi.fastutil.longs.LongArrayList;

import java.util.BitSet;

/** Bounded spatial index of observed section keys. A branch can exist without its parent being stored. */
final class VoxyLodIndex {
    static final int ROOT_DETAIL = 4;
    static final int ROOT_EDGE = 512;
    private static final int[] LEVEL_START = {0, 1, 9, 73, 585};
    private final Long2ObjectOpenHashMap<Root> roots = new Long2ObjectOpenHashMap<>();

    record Scope(int x, int z, int radius, int minY, int maxY) {
        boolean accepts(long key) {
            int detail = VoxyLodProvider.detail(key);
            if (detail > ROOT_DETAIL) return false;
            int edge = VoxyLodProvider.EDGE << detail;
            int y = VoxyLodProvider.y(key) * edge;
            return y < maxY && y + edge > minY && within(key, x, z, radius);
        }
    }

    static boolean within(long key, double x, double z, int radius) {
        int edge = VoxyLodProvider.EDGE << VoxyLodProvider.detail(key);
        int left = VoxyLodProvider.x(key) * edge, front = VoxyLodProvider.z(key) * edge;
        double dx = Math.max(0, Math.max(left - x, x - (left + edge)));
        double dz = Math.max(0, Math.max(front - z, z - (front + edge)));
        return dx * dx + dz * dz <= (double) radius * radius;
    }

    boolean add(long key, boolean stored) {
        Root root = roots.computeIfAbsent(root(key), ignored -> new Root());
        int depth = ROOT_DETAIL - VoxyLodProvider.detail(key);
        int path = path(key, depth);
        int at = LEVEL_START[depth] + path;
        if (stored) root.stored.set(at);
        if (root.present.get(at)) return false;
        root.present.set(at);
        for (; depth >= 0 && !root.branches.get(LEVEL_START[depth] + path); depth--, path >>>= 3) {
            root.branches.set(LEVEL_START[depth] + path);
        }
        return true;
    }

    void merge(VoxyLodIndex scanned) {
        for (var entry : scanned.roots.long2ObjectEntrySet()) {
            Root target = roots.get(entry.getLongKey());
            Root incoming = entry.getValue();
            if (target == null) {
                roots.put(entry.getLongKey(), incoming);
            } else {
                target.present.or(incoming.present);
                target.stored.or(incoming.stored);
                target.branches.or(incoming.branches);
            }
        }
    }

    void forget(long key) {
        long rootKey = root(key);
        Root root = roots.get(rootKey);
        if (root == null) return;
        int depth = ROOT_DETAIL - VoxyLodProvider.detail(key);
        int path = path(key, depth);
        int at = LEVEL_START[depth] + path;
        root.present.clear(at);
        root.stored.clear(at);
        if (root.deferred != null) root.deferred.clear(at);
        for (; depth >= 0; depth--, path >>>= 3) {
            at = LEVEL_START[depth] + path;
            if (root.present.get(at) || children(root, depth, path) != 0) break;
            root.branches.clear(at);
        }
        if (!root.branches.get(0)) roots.remove(rootKey);
    }

    void trim(Scope scope) {
        var rootsIterator = roots.keySet().iterator();
        while (rootsIterator.hasNext()) {
            if (!scope.accepts(rootsIterator.nextLong())) rootsIterator.remove();
        }
    }

    void roots(LongArrayList output) {
        output.clear();
        output.addAll(roots.keySet());
    }

    int size() { return roots.size(); }

    int presence(long key) {
        Root root = roots.get(root(key));
        if (root == null) return 0;
        int depth = ROOT_DETAIL - VoxyLodProvider.detail(key);
        int at = LEVEL_START[depth] + path(key, depth);
        if (root.stored.get(at)) return ExternalLodEncoder.DB;
        return root.present.get(at) ? -1 : 0;
    }

    // Overflow from the unpublished FIFO stays in the existing spatial
    // index, at one bit per section. A live change supersedes stored data.
    void deferDirty(long key) {
        Root root = roots.get(root(key));
        int depth = ROOT_DETAIL - VoxyLodProvider.detail(key);
        if (root.deferred == null) root.deferred = new BitSet();
        root.deferred.set(LEVEL_START[depth] + path(key, depth));
    }

    boolean takeDirty(long key) {
        Root root = roots.get(root(key));
        if (root == null || root.deferred == null) return false;
        int depth = ROOT_DETAIL - VoxyLodProvider.detail(key);
        int at = LEVEL_START[depth] + path(key, depth);
        if (!root.deferred.get(at)) return false;
        root.deferred.clear(at);
        return true;
    }

    int children(long key) {
        Root root = roots.get(root(key));
        int depth = ROOT_DETAIL - VoxyLodProvider.detail(key);
        return root == null ? 0 : children(root, depth, path(key, depth));
    }

    private static int children(Root root, int depth, int path) {
        if (depth == ROOT_DETAIL) return 0;
        int first = LEVEL_START[depth + 1] + (path << 3);
        int mask = 0;
        for (int bit = root.branches.nextSetBit(first); bit >= 0 && bit < first + 8; bit = root.branches.nextSetBit(bit + 1)) {
            mask |= 1 << (bit - first);
        }
        return mask;
    }

    static long parent(long key) {
        return VoxyLodProvider.position(VoxyLodProvider.detail(key) + 1,
                VoxyLodProvider.x(key) >> 1, VoxyLodProvider.y(key) >> 1, VoxyLodProvider.z(key) >> 1);
    }

    static long child(long key, int child) {
        return VoxyLodProvider.position(VoxyLodProvider.detail(key) - 1,
                VoxyLodProvider.x(key) * 2 + (child & 1), VoxyLodProvider.y(key) * 2 + ((child >>> 2) & 1),
                VoxyLodProvider.z(key) * 2 + ((child >>> 1) & 1));
    }

    private static long root(long key) {
        int depth = ROOT_DETAIL - VoxyLodProvider.detail(key);
        return VoxyLodProvider.position(ROOT_DETAIL, VoxyLodProvider.x(key) >> depth,
                VoxyLodProvider.y(key) >> depth, VoxyLodProvider.z(key) >> depth);
    }

    private static int path(long key, int depth) {
        int x = VoxyLodProvider.x(key), y = VoxyLodProvider.y(key), z = VoxyLodProvider.z(key);
        int path = 0;
        for (int bit = depth - 1; bit >= 0; bit--) {
            int child = ((x >>> bit) & 1) | (((z >>> bit) & 1) << 1) | (((y >>> bit) & 1) << 2);
            path = (path << 3) | child;
        }
        return path;
    }

    private static final class Root {
        BitSet deferred;
        final BitSet present = new BitSet();
        final BitSet stored = new BitSet();
        final BitSet branches = new BitSet();
    }
}
