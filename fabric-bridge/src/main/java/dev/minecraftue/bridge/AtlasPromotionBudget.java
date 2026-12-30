package dev.minecraftue.bridge;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** Deterministic admission for optional 16px -> 64px built-in PBR tiles.
 * The caller supplies a real stitch dry run, using the same mip/padding/edge.
 * This class never scales any other texture or claims GPU allocation sizes.
 */
final class AtlasPromotionBudget {
    static final long MIB = 1024L * 1024;
    static final long DEFAULT_GPU_BYTES = 128 * MIB;
    static final int MAX_TRIALS = 20;
    record Sprite(String name, int width, int height, boolean eligible, int priority) {
        Sprite {
            if (name == null || name.isEmpty() || width <= 0 || height <= 0
                    || eligible && (width != 16 || height != 16)) throw new IllegalArgumentException("Invalid sprite");
        }
        Sprite promoted() { return new Sprite(name, 64, 64, false, priority); }
    }
    record Fit(int width, int height, int mipCount) {
        Fit {
            if (width <= 0 || height <= 0 || mipCount <= 0 || mipCount > 15
                    || (Math.min(width, height) >> (mipCount - 1)) == 0)
                throw new IllegalArgumentException("Invalid stitch dimensions");
        }
        long threePlaneBytes() {
            long total = 0;
            for (int i=0; i<mipCount; i++)
                total = Math.addExact(total, Math.multiplyExact(12L,
                        Math.multiplyExact((long)Math.max(1,width >> i),Math.max(1,height >> i))));
            return total;
        }
    }
    interface Probe {
        // Return null only for a known stitch capacity rejection. Unexpected
        // failures propagate to abort optional promotion, never imply success.
        Fit pack(List<Sprite> sprites);
    }
    record Plan(Set<String> promoted, Fit base, Fit admitted, long budget, int trials, String reason) {}
    private AtlasPromotionBudget() {}

    static long configuredBudget(String value) {
        if (value == null || value.isBlank()) return DEFAULT_GPU_BYTES;
        try {
            long result = Long.parseLong(value);
            // A zero disables optional promotion; invalid values use safe default.
            if (result >= 0 && result <= 4096) return result*MIB;
        } catch (NumberFormatException ignored) {}
        return DEFAULT_GPU_BYTES;
    }

    static Plan plan(List<Sprite> sprites, int maxEdge, long budget, Probe probe) {
        if (maxEdge < 1 || budget < 0 || probe == null) throw new IllegalArgumentException("Invalid budget or probe");
        var names = new HashSet<String>();
        var candidates = new ArrayList<Sprite>();
        for (Sprite sprite : sprites) {
            if (!names.add(sprite.name())) throw new IllegalArgumentException("Duplicate sprite: " + sprite.name());
            if (sprite.eligible()) candidates.add(sprite);
        }
        // Existing family priorities precede new names; ties stable irrespective of source list iteration.
        candidates.sort(Comparator.comparingInt(Sprite::priority).reversed().thenComparing(Sprite::name));
        Fit base = probe.pack(sprites);
        if (!fits(base, maxEdge, budget)) return new Plan(Set.of(), base, base, budget, 1, "baseline exceeds budget or edge");
        if (candidates.isEmpty()) return new Plan(Set.of(), base, base, budget, 1, "no eligible textures");
        if (budget == 0 || maxEdge < 64) return new Plan(Set.of(), base, base, budget, 1, "optional promotion disabled");
        int tested = 2;
        Set<String> all = selected(candidates, candidates.size());
        Fit full = probe.pack(apply(sprites, all));
        if (fits(full,maxEdge,budget))
            return new Plan(all, base, full, budget, tested, "all eligible admitted");
        // Native packing need not be monotonic in every prefix. Only return a
        // prefix that was actually accepted. Binary search is an effort bound,
        // not proof that no other larger combination could possibly fit.
        int low = 0, high = candidates.size(), best = 0;
        Fit accepted = base;
        while (high - low > 1 && tested < MAX_TRIALS) {
            int mid = low + (high - low) / 2;
            Fit candidate = probe.pack(apply(sprites, selected(candidates, mid)));
            tested++;
            if (fits(candidate,maxEdge,budget)) { low=mid; best=mid; accepted=candidate; }
            else high=mid;
        }
        return new Plan(selected(candidates, best), base, accepted, budget, tested, "optional tiles limited");
    }

    private static boolean fits(Fit fit, int edge, long budget) {
        return fit != null && fit.width() <= edge && fit.height() <= edge && fit.threePlaneBytes() <= budget;
    }
    private static Set<String> selected(List<Sprite> candidates, int count) {
        var names = new HashSet<String>();
        for (int i=0; i<count; i++) names.add(candidates.get(i).name());
        return Set.copyOf(names);
    }
    private static List<Sprite> apply(List<Sprite> source, Set<String> promotion) {
        var result = new ArrayList<Sprite>(source.size());
        for (Sprite sprite : source) result.add(promotion.contains(sprite.name()) ? sprite.promoted() : sprite);
        return result;
    }
}
