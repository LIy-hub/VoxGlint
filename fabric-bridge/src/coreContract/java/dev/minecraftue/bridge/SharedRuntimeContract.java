package dev.minecraftue.bridge;

import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/** Semantics relied on by low-level queues, atlas arithmetic and daemon workers across Java runtimes. */
public final class SharedRuntimeContract {
    public static void main(String[] args) throws InterruptedException {
        check(BridgeMath.clamp(Long.MAX_VALUE, 1, 17) == 17);
        check(BridgeMath.clamp(Long.MIN_VALUE, 1L, 17L) == 1L);
        check(Float.isNaN(BridgeMath.clamp(Float.NaN, 0, 1)));
        check(Double.compare(-0.0, BridgeMath.clamp(-1.0, -0.0, 1.0)) == 0);
        check(Double.compare(+0.0, BridgeMath.clamp(-0.0, 0.0, 1.0)) == 0);
        invalid(() -> BridgeMath.clamp(1.0, 0.0, -0.0));
        invalid(() -> BridgeMath.clamp(1.0f, Float.NaN, 2.0f));
        invalid(() -> BridgeMath.clamp(1, 2, 1));
        check(BridgeMath.ceilDiv(11, 3) == 4 && BridgeMath.ceilDiv(12, 3) == 4);
        check(BridgeMath.ceilDiv(-11, 3) == -3 && BridgeMath.ceilDiv(-11, -3) == 4);
        check(BridgeMath.ceilDiv(Long.MAX_VALUE, 2L) == (1L << 62));
        check(BridgeMath.ceilDiv(Long.MIN_VALUE, 2L) == -(1L << 62));
        var cache = new LinkedHashMap<Integer, String>(4, 0.75f, true);
        cache.put(1, "old");
        cache.put(2, "new");
        cache.get(1);
        check(OrderedEntries.removeFirst(cache).equals("new") && cache.size() == 1);
        var dirty = new LinkedHashSet<>(List.of(3, 2, 1));
        check(OrderedEntries.removeFirst(dirty) == 3 && dirty.size() == 2);
        var ran = new AtomicBoolean();
        var worker = BridgeThreads.daemon("bridge-test", () -> ran.set(true));
        check(worker.isDaemon() && !worker.isAlive() && worker.getName().equals("bridge-test"));
        worker.start();
        worker.join();
        check(ran.get());
        System.out.println("SharedRuntimeContract OK (bounds, division, cache order, worker lifecycle)");
    }

    private static void invalid(Runnable call) {
        try {
            call.run();
            throw new AssertionError("Invalid bounds accepted");
        } catch (IllegalArgumentException expected) {
            // Bounds must be rejected before clamping the value.
        }
    }

    private static void check(boolean success) {
        if (!success) throw new AssertionError();
    }
}
