package dev.minecraftue.bridge;

import it.unimi.dsi.fastutil.longs.LongHeapPriorityQueue;
import it.unimi.dsi.fastutil.longs.LongLinkedOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongSet;

/** A bounded, focus-first walk for one visible native tier. The ordinary walk
 * still supplies parents, off-screen sections and the movement margin. */
final class VoxyVisiblePages {
    final LongLinkedOpenHashSet pending = new LongLinkedOpenHashSet();
    private final LongHeapPriorityQueue walk = new LongHeapPriorityQueue(this::compare);
    private final int limit;
    private final int detail;
    private final int radius;
    private final int bottom, top;
    private final int focus;
    private double lead, focusX, focusY, focusZ;
    private VoxyLodProjection anchor;
    private VoxyLodProjection projection;
    private boolean discover;
    private int consecutive;
    long rebases;

    VoxyVisiblePages(ExternalLodProvider.View view, int limit) {
        this(view, limit, 0);
    }

    VoxyVisiblePages(ExternalLodProvider.View view, int limit, int detail) {
        this.detail = detail;
        radius = view.reach(detail, VoxyLodIndex.ROOT_DETAIL);
        // Aim at the near/far transition; d1 follows one of its own pages
        // farther out. The near mask is not guaranteed, so never exclude a
        // closer page or change the actual read radius on that assumption.
        focus = view.near() * 16 + detail * (2 * VoxyLodProvider.EDGE);
        bottom = Math.floorDiv(view.minY(), VoxyLodIndex.ROOT_EDGE);
        top = Math.floorDiv(view.minY() + view.height() - 1, VoxyLodIndex.ROOT_EDGE);
        this.limit = limit;
    }

    void restart(VoxyLodProjection next) {
        walk.clear();
        pending.clear();
        anchor = projection = next;
        discover = true;
    }

    // The heap comparator must not move underneath an unfinished traversal.
    // Recheck leaves at the live eye, and coalesce small changes into one
    // follow-up walk. A large turn or translation starts at the new front.
    boolean move(VoxyLodProjection next) {
        var b = next.camera();
        var previous = projection == null ? b : projection.camera();
        double forward = (b.x() - previous.x()) * b.fx() + (b.z() - previous.z()) * b.fz();
        // Compensate for an old heap anchor only while travelling forward.
        // Four blocks is the usual projection update, 64 the rebase limit.
        lead = previous.teleport() == b.teleport() ? Math.min(64, Math.max(0, forward * 16)) : 0;
        projection = next;
        discover = true;
        if (anchor != null) {
            var a = anchor.camera();
            double dx = b.x() - a.x(), dy = b.y() - a.y(), dz = b.z() - a.z();
            if (a.teleport() == b.teleport() && a.viewport() == b.viewport()
                    && dx * dx + dy * dy + dz * dz < 64 * 64
                    && a.fx() * b.fx() + a.fy() * b.fy() + a.fz() * b.fz() > 0.9
                    && a.ux() * b.ux() + a.uy() * b.uy() + a.uz() * b.uz() > 0.9
                    && Math.abs(a.scaleX() - b.scaleX()) < a.scaleX() * 0.2
                    && Math.abs(a.scaleY() - b.scaleY()) < a.scaleY() * 0.2) return false;
        }
        restart(next);
        rebases++;
        return true;
    }

    boolean visible(long key) {
        var eye = projection.camera();
        return VoxyLodIndex.within(key, eye.x(), eye.z(), radius) && projection.area(key) >= 0;
    }

    void requestDiscovery() { discover = true; }

    boolean prefersVisible(boolean sentAnyPage) {
        return prefersVisible(sentAnyPage, false);
    }

    boolean prefersVisible(boolean sentAnyPage, boolean otherPending) {
        return sentAnyPage && consecutive < 3 && (otherPending || !pending.isEmpty());
    }

    void choseVisible() { consecutive = Math.min(consecutive + 1, 3); }

    void choseRegular() { consecutive = 0; }

    int discover(VoxyLodIndex index, LongSet sent, int budget) {
        return discover(index, sent, budget, null);
    }

    int discover(VoxyLodIndex index, LongSet sent, int budget, VoxyBasePages base) {
        if (projection == null || pending.size() >= limit || budget <= 0) return 0;
        int reach = radius + (base == null ? 0 : 2 * VoxyLodProvider.EDGE);
        if (walk.isEmpty() && discover) {
            discover = false;
            anchor = projection;
            var eye = anchor.camera();
            double distance = Math.min(radius, focus + lead);
            focusX = eye.x() + distance * eye.fx();
            focusY = eye.y() + distance * eye.fy();
            focusZ = eye.z() + distance * eye.fz();
            int edge = VoxyLodIndex.ROOT_EDGE;
            // Do not enumerate the whole configured far circle to find the
            // small set of roots touching the native cut. Include both faces
            // of an exact root boundary (also at negative coordinates).
            int minX = (int) Math.ceil((eye.x() - reach) / edge) - 1;
            int minZ = (int) Math.ceil((eye.z() - reach) / edge) - 1;
            int maxX = (int) Math.floor((eye.x() + reach) / edge);
            int maxZ = (int) Math.floor((eye.z() + reach) / edge);
            for (int z = minZ; z <= maxZ; z++)
                for (int x = minX; x <= maxX; x++)
                    for (int y = bottom; y <= top; y++) {
                        long root = VoxyLodProvider.position(VoxyLodIndex.ROOT_DETAIL, x, y, z);
                        if (index.children(root) != 0) offer(root, reach);
                    }
        }
        int tested = 0;
        while (tested < budget && !walk.isEmpty() && pending.size() < limit) {
            long key = walk.dequeueLong();
            ++tested;
            if (VoxyLodProvider.detail(key) == detail) {
                if (!sent.contains(key) && index.presence(key) != 0) {
                    if (visible(key)) pending.add(key);
                    else if (base != null && projection.wants(key, reach)) base.offerFront(key);
                }
                continue;
            }
            // A branch can have stored leaves even when its own key is absent.
            int children = index.children(key);
            for (int i = 0; i < 8; ++i) {
                if ((children & (1 << i)) == 0) continue;
                long child = VoxyLodIndex.child(key, i);
                if (VoxyLodProvider.detail(child) != detail || !sent.contains(child) && index.presence(child) != 0)
                    offer(child, reach);
            }
        }
        return tested;
    }

    private void offer(long key, int reach) {
        var eye = anchor.camera();
        if (VoxyLodIndex.within(key, eye.x(), eye.z(), reach) && anchor.area(key) >= 0) walk.enqueue(key);
    }

    private int compare(long a, long b) {
        int order = Double.compare(distanceSquared(a), distanceSquared(b));
        return order == 0 ? Long.compareUnsigned(a, b) : order;
    }

    private double distanceSquared(long key) {
        int edge = VoxyLodProvider.EDGE << VoxyLodProvider.detail(key);
        double dx = distance(focusX, VoxyLodProvider.x(key) * edge, edge);
        double dy = distance(focusY, VoxyLodProvider.y(key) * edge, edge);
        double dz = distance(focusZ, VoxyLodProvider.z(key) * edge, edge);
        return dx * dx + dy * dy + dz * dz;
    }

    private static double distance(double eye, int origin, int edge) {
        return Math.max(0, Math.max(origin - eye, eye - (origin + edge)));
    }
}
