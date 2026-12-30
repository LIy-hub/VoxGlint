package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import java.util.function.LongPredicate;

/** Producer-side scheduling only. The receiver owns all actual byte accounting. */
final class VoxyResidency {
    private static final long R = ExternalLodRing.VOXY_PAGE_RESERVE;
    private static final int RETURN_BAND = 2 * VoxyLodProvider.EDGE;
    final LongLinkedOpenHashSet sent = new LongLinkedOpenHashSet();
    final LongLinkedOpenHashSet removals = new LongLinkedOpenHashSet();
    private final LongPredicate keep;
    private int remaining;
    private int x, z;
    private boolean pressure;
    private boolean softPending;
    private long nextSoftScan;
    boolean prefetch;
    long free = -1;
    long checked, evicted, cancelled;

    VoxyResidency(LongPredicate keep) { this.keep = keep; }

    void admission(ExternalLodRing.VoxyFlow flow, long rawFree, long available) {
        if (flow == ExternalLodRing.VoxyFlow.CONFIGURING) return;
        boolean legacy = flow == ExternalLodRing.VoxyFlow.LEGACY;
        free = legacy ? -1 : rawFree;
        // In-flight records can temporarily spend all credit. Throttle the
        // optional band immediately, but never use that debit as an eviction signal.
        prefetch = legacy || flow == ExternalLodRing.VoxyFlow.READY && available >= 10 * R;
        boolean next = !legacy && rawFree < (pressure ? 8 : 6) * R;
        if (pressure != next) {
            pressure = next;
            requestScan();
        }
    }

    int keepMargin() { return pressure ? RETURN_BAND : ExternalLodProvider.View.KEEP_BLOCKS; }

    void move(int nextX, int nextZ) {
        int step = pressure ? RETURN_BAND / 2 : ExternalLodProvider.View.MOVE_BLOCKS;
        if (Math.abs(x - nextX) < step && Math.abs(z - nextZ) < step) return;
        x = nextX;
        z = nextZ;
        requestScan();
    }

    void requestScan() {
        remaining = sent.size();
        softPending = false;
    }

    // A completed visible walk can adopt every new projection without ever
    // needing a heap reset. Retention depends on the live frustum regardless.
    void viewChanged() {
        if (pressure) softPending = true;
    }

    // A saved hash iterator would be invalid after a publish. Rotate the
    // linked keys instead so repeated movement cannot starve the tail.
    void scan(int budget, long now) {
        if (softPending && remaining == 0 && (nextSoftScan == 0 || now - nextSoftScan >= 0)) {
            requestScan();
            nextSoftScan = now + 200_000_000L;
        }
        remaining = Math.min(remaining, sent.size());
        int count = Math.min(budget, remaining);
        remaining -= count;
        checked += count;
        for (int i = 0; i < count; i++) {
            long key = sent.firstLong();
            sent.addAndMoveToLast(key);
            if (!keep.test(key)) removals.add(key);
        }
    }

    boolean valid(long key) {
        if (sent.contains(key) && !keep.test(key)) return true;
        cancelled++;
        return false;
    }
}
