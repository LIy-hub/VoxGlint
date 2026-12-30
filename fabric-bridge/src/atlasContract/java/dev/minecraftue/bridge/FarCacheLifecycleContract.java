package dev.minecraftue.bridge;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

public final class FarCacheLifecycleContract {
    private static int assertions;
    private static void check(boolean condition, String message) {
        ++assertions;
        if (!condition) throw new AssertionError(message);
    }

    public static void main(String[] args) throws InterruptedException {
        Object lock = new Object();
        List<String> events = new ArrayList<>();
        boolean accepted = FarCacheLifecycle.enqueueWorldLocked(lock, () -> {
            check(Thread.holdsLock(lock), "enqueue holds cache monitor");
            events.add("enqueue");
            return true;
        }, () -> events.add("pending"), () -> events.add("dirty-clear"),
                () -> events.add("unbind"), () -> {
                    check(Thread.holdsLock(lock), "bind holds cache monitor");
                    events.add("bind");
                });
        check(accepted && events.equals(List.of("enqueue","bind")), "success binds, no reject/clear/unbind");

        events.clear();
        accepted = FarCacheLifecycle.enqueueWorldLocked(lock, () -> {
            check(Thread.holdsLock(lock), "reject enqueue holds cache monitor");
            events.add("enqueue"); return false;
        }, () -> {
            check(Thread.holdsLock(lock), "pending holds cache monitor");
            events.add("pending");
        }, () -> {
            check(Thread.holdsLock(lock), "dirty clear holds cache monitor");
            events.add("dirty-clear");
        }, () -> {
            check(Thread.holdsLock(lock), "unbind holds cache monitor");
            events.add("unbind");
        }, () -> events.add("bind"));
        check(!accepted && events.equals(List.of("enqueue","pending","dirty-clear","unbind")), "reject order");
        check(!Thread.holdsLock(lock), "monitor released on reject");

        events.clear();
        var failure = new IllegalStateException("encoder failed");
        try {
            FarCacheLifecycle.enqueueWorldLocked(lock, () -> { throw failure; },
                    () -> events.add("pending"), () -> events.add("dirty-clear"),
                    () -> events.add("unbind"), () -> events.add("bind"));
            throw new AssertionError("expected exception");
        } catch (IllegalStateException actual) {
            check(actual == failure && events.isEmpty() && !Thread.holdsLock(lock), "send exception preserved and lock released");
        }

        // Deterministic competing worker cannot acquire the cache monitor until
        // the World enqueue and binding both complete. A real worker uses
        // the RemoteChunkCache monitor; this test isolates that serialization.
        CountDownLatch entered = new CountDownLatch(1);
        CountDownLatch finished = new CountDownLatch(1);
        AtomicBoolean workerSawBind = new AtomicBoolean();
        AtomicBoolean bound = new AtomicBoolean();
        Thread worker = new Thread(() -> {
            entered.countDown();
            synchronized (lock) { workerSawBind.set(bound.get()); }
            finished.countDown();
        });
        accepted = FarCacheLifecycle.enqueueWorldLocked(lock, () -> {
            worker.start();
            try {
                check(entered.await(5, TimeUnit.SECONDS), "worker started");
            } catch (InterruptedException e) { throw new AssertionError(e); }
            check(finished.getCount() == 1, "worker cannot finish during enqueue");
            return true;
        }, () -> { throw new AssertionError("unexpected reject"); },
                () -> { throw new AssertionError("unexpected clear"); },
                () -> { throw new AssertionError("unexpected unbind"); }, () -> {
                    check(finished.getCount() == 1, "worker cannot finish before bind");
                    bound.set(true);
                });
        check(accepted && finished.await(5, TimeUnit.SECONDS), "worker resumed after accepted transaction");
        worker.join(5000);
        check(workerSawBind.get() && !worker.isAlive(), "worker observes binding before notice handling");
        System.out.println("FarCacheLifecycleContract PASS: " + assertions + " assertions");
    }
}
