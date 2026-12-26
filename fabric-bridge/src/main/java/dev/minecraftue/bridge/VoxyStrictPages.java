package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.LongArrayList;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongSet;

import java.util.function.LongConsumer;

/** Discovers only native pages needed for the strict circle, independently of the regular walk. */
final class VoxyStrictPages {
    private static final int PAGES_BEFORE_REGULAR = 4;

    final LongLinkedOpenHashSet pending = new LongLinkedOpenHashSet();
    private final LongArrayList walk = new LongArrayList();
    private final int detail;
    private final int limit;
    private final int radius;
    private final int minY, maxY;
    private final LongConsumer promote;
    private int centerX, centerZ;
    private int consecutive;
    private boolean discover = true;

    VoxyStrictPages(ExternalLodProvider.View view, int limit, LongConsumer promote) {
        detail = view.voxyStrictDetail();
        this.limit = limit;
        this.promote = promote;
        radius = view.radius() * 16;
        minY = view.minY();
        maxY = minY + view.height();
        move(view.x(), view.z());
    }

    void move(int x, int z) {
        // Coverage is measured at an integer chunk origin on the receiver.
        int chunkX = x & ~15, chunkZ = z & ~15;
        if (chunkX == centerX && chunkZ == centerZ) return;
        centerX = chunkX;
        centerZ = chunkZ;
        discover = true;
    }

    void restart() {
        pending.clear();
        walk.clear();
        requestDiscovery();
    }

    void requestDiscovery() { discover = true; }

    void indexMerged(int level) {
        if (level == detail) restart();
        else if (level < detail) requestDiscovery();
    }

    boolean requires(VoxyLodIndex index, long key) {
        return VoxyLodProvider.requiredNativeDetail(index, detail, key) && intersects(key);
    }

    void offer(long key) {
        if (pending.size() < limit) {
            if (pending.add(key)) promote.accept(key);
        } else requestDiscovery();
    }

    int discover(VoxyLodIndex index, LongSet sent, int budget) {
        if (pending.size() >= limit) return 0;
        if (walk.isEmpty() && discover) {
            discover = false;
            index.roots(walk);
            walk.unstableSort((a, b) -> Integer.compare(distance(b), distance(a)));
        }
        int tested = 0;
        while (tested < budget && pending.size() < limit && !walk.isEmpty()) {
            tested++;
            long key = walk.removeLong(walk.size() - 1);
            if (!intersects(key)) continue;
            int level = VoxyLodProvider.detail(key);
            if (level <= detail) {
                if (!VoxyLodProvider.requiredNativeDetail(index, detail, key) || sent.contains(key)) continue;
                if (index.presence(key) != 0) {
                    offer(key);
                    continue;
                }
            }
            if (level == 0) continue;
            int children = index.children(key);
            for (int i = 7; i >= 0; i--) {
                if ((children & (1 << i)) != 0) walk.add(VoxyLodIndex.child(key, i));
            }
        }
        return tested;
    }

    boolean prefersRequired(boolean sentAnyPage) {
        return sentAnyPage && !pending.isEmpty() && consecutive < PAGES_BEFORE_REGULAR;
    }

    void choseRequired() { consecutive = Math.min(consecutive + 1, PAGES_BEFORE_REGULAR); }

    void choseRegular() { consecutive = 0; }

    private int distance(long key) {
        int width = VoxyLodProvider.EDGE << VoxyLodProvider.detail(key);
        return Math.max(axisDistance(centerX, VoxyLodProvider.x(key), width),
                axisDistance(centerZ, VoxyLodProvider.z(key), width));
    }

    private boolean intersects(long key) {
        int width = VoxyLodProvider.EDGE << VoxyLodProvider.detail(key);
        int bottom = VoxyLodProvider.y(key) * width;
        if (bottom >= maxY || bottom + width <= minY) return false;
        int dx = axisDistance(centerX, VoxyLodProvider.x(key), width);
        int dz = axisDistance(centerZ, VoxyLodProvider.z(key), width);
        return (long) dx * dx + (long) dz * dz <= (long) radius * radius;
    }

    private static int axisDistance(int center, int coordinate, int width) {
        int first = coordinate * width;
        return Math.max(0, Math.max(first - center, center - (first + width - 1)));
    }
}
