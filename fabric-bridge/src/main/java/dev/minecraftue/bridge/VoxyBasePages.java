package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.LongArrayList;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongSet;

import dev.minecraftue.bridge.ExternalLodProvider.View;

/** A bounded DFS for the requested tiers, followed by their movement margin.
 * A full margin queue must never stall discovery of a later requested branch. */
final class VoxyBasePages {
    private static final long REFINING = 1L; // Not part of a storage key.
    final LongLinkedOpenHashSet initial = new LongLinkedOpenHashSet();
    final LongLinkedOpenHashSet extra = new LongLinkedOpenHashSet();
    final LongLinkedOpenHashSet prefetch = new LongLinkedOpenHashSet();
    private final LongArrayList walk = new LongArrayList();
    private final int limit;
    private final int extraLimit;
    private VoxyLodProjection walkProjection;
    private boolean requested = true;
    private boolean viewChanged;
    private boolean marginPass;
    private boolean marginRequested;
    long extraDeferred;
    long walked;
    long marginWalked;

    VoxyBasePages(int limit, int extraLimit) {
        this.limit = limit;
        this.extraLimit = extraLimit;
    }

    void restart() {
        initial.clear();
        extra.clear();
        prefetch.clear();
        walk.clear();
        requestDiscovery();
    }

    void requestDiscovery() { requested = true; }
    void viewChanged() { viewChanged = true; }
    int remaining() { return walk.size(); }
    boolean prefetchReady() {
        // At the end of a complete nominal walk the front FIFO can serve
        // one page even when a soft camera update is already waiting.
        return !requested && (marginPass || marginRequested && walk.isEmpty()) && initial.isEmpty() && extra.isEmpty();
    }

    // Reserve the head of the existing optional FIFO for native pages just
    // ahead of the eye. They still wait for the requested tiers and credit.
    void offerFront(long key) {
        if (prefetch.size() < limit / 4) prefetch.add(key);
    }

    void promoteDeferred(long key) {
        if (initial.size() >= limit && !initial.contains(key)) {
            initial.removeLastLong();
            requestDiscovery(); // The displaced key remains indexed, including its dirty bit.
        }
        extra.remove(key);
        prefetch.remove(key);
        initial.addAndMoveToFirst(key);
    }

    void changedFront() {
        prefetch.clear();
        requestDiscovery();
    }

    void remove(long key) {
        initial.remove(key);
        extra.remove(key);
        prefetch.remove(key);
    }

    void retry(long key, boolean nominal, boolean base) {
        var queue = nominal ? initial : base ? prefetch : extra;
        if (queue.size() < (base ? limit : extraLimit)) queue.add(key);
        else requestDiscovery();
    }

    void discover(View view, VoxyLodProjection projection, VoxyLodIndex index, LongSet sent,
                  VoxyStrictPages strict, int budget, boolean extraRoom) {
        if (!extraRoom && !extra.isEmpty()) {
            extraDeferred += extra.size();
            extra.clear();
        }
        if (viewChanged && (marginPass || walk.isEmpty())) requested = true;
        if (requested && marginPass) walk.clear();
        if (walk.isEmpty()) {
            if (requested) {
                requested = false;
                viewChanged = false;
                marginPass = false;
                marginRequested = true;
            } else if (marginRequested && initial.isEmpty() && extra.isEmpty()) {
                marginRequested = false;
                marginPass = true;
            } else return;
            walkProjection = marginPass ? null : projection;
            index.roots(walk);
            walk.unstableSort((a, b) -> Integer.compare(VoxyLodProvider.legacyDistance(view, b),
                    VoxyLodProvider.legacyDistance(view, a)));
            if (walkProjection != null) {
                for (int i = 0; i < walk.size(); i++) walk.set(i, walk.getLong(i) | REFINING);
            }
        }
        int margin = marginPass ? View.MOVE_BLOCKS : 0;
        for (int tested = 0; tested < budget && !walk.isEmpty(); tested++) {
            if ((marginPass ? prefetch : initial).size() >= limit || strict == null && extra.size() >= extraLimit) break;
            if (marginPass) marginWalked++;
            else walked++;
            long entry = walk.removeLong(walk.size() - 1);
            long key = entry & ~REFINING;
            int detail = VoxyLodProvider.detail(key);
            int distance = VoxyLodProvider.legacyDistance(view, key);
            boolean published = sent.contains(key);
            boolean present = published || index.presence(key) != 0;
            double area = (entry & REFINING) != 0 && VoxyLodProvider.projectedRange(view, key, walkProjection, 0)
                    ? walkProjection.area(key) : -1;
            if (!published && present && (strict == null || !strict.requires(index, key))) {
                boolean nominal = VoxyLodProvider.baseRange(view, projection, index, key, 0);
                if (!marginPass && nominal) initial.add(key);
                else if (!nominal && (marginPass || area >= 0)) {
                    // The movement band already belongs to base coverage.
                    // It must not consume the separate projected-page quota.
                    if (VoxyLodProvider.baseRange(view, projection, index, key, View.MOVE_BLOCKS)) {
                        if (marginPass) prefetch.add(key);
                    } else if (!marginPass) {
                        if (extraRoom && extra.size() < extraLimit) extra.add(key);
                        else extraDeferred++;
                    }
                }
            }
            boolean split = area >= 0 && walkProjection.splits(area);
            if (detail == 0 || !split && distance > view.reach(detail - 1, VoxyLodIndex.ROOT_DETAIL) + margin
                    && !VoxyLodProvider.strictDescend(view, projection, index, key, present)) continue;
            int children = index.children(key);
            for (int i = 7; i >= 0; i--) {
                if ((children & (1 << i)) != 0) walk.add(VoxyLodIndex.child(key, i) | (split ? REFINING : 0));
            }
        }
    }
}
