package dev.minecraftue.bridge;

import static dev.minecraftue.bridge.GpuUiCapture.Stall.*;

final class HudProgressContract {
    private static final long FRAME = 100_000_000L;

    public static void main(String[] args) {
        var watchdog = new GpuUiCapture.ProgressWatchdog();
        for (long frame = 0; frame < 20; frame++) {
            check(watchdog.waiting(frame * FRAME, 0, true) == NONE, "legacy wait shorter than two seconds");
        }
        check(watchdog.waiting(20 * FRAME, 0, true) == FENCES, "legacy stall falls back after two seconds");

        watchdog.progressed();
        check(watchdog.waiting(21 * FRAME, 1, true) == NONE, "reclaimed slot resets the stall clock");
        check(watchdog.waiting(61 * FRAME, 2, true) == NONE, "a four second capture pause restarts the clock");
        for (int frame = 62; frame < 81; frame++) {
            check(watchdog.waiting(frame * FRAME, frame, true) == NONE, "capture pause does not add to the active wait");
        }
        check(watchdog.waiting(81 * FRAME, 81, true) == FENCES, "genuine stall after resume still falls back");

        // During the 26.4.1 world load, UE advanced from frame 666 to 667 in 6.389s.
        // MC submitted throughout. A subsequent poll can retire slots without rebuilding the pool.
        watchdog.progressed();
        for (int frame = 0; frame < 64; frame++) {
            check(watchdog.waiting(frame * FRAME, 666, true) == NONE, "paused UE poll is not a stuck fence");
        }
        check(watchdog.waiting(6_389_000_000L, 667, true) == NONE, "first UE poll after world load");
        for (int frame = 64; frame < 83; frame++) {
            check(watchdog.waiting(frame * FRAME, frame + 604, true) == NONE, "resume starts a fresh active wait");
        }
        check(watchdog.waiting(84 * FRAME, 688, true) == FENCES, "live consumer still detects a broken fence");

        watchdog.progressed();
        for (int frame = 0; frame < 19; frame++) {
            check(watchdog.waiting(frame * FRAME, frame + 1, true) == NONE, "pre-handoff wait");
        }
        for (int frame = 19; frame < 250; frame++) {
            check(watchdog.waiting(frame * FRAME, frame + 1, false) == NONE, "background does not spend retry budget");
        }
        for (int frame = 250; frame < 270; frame++) {
            check(watchdog.waiting(frame * FRAME, frame + 1, true) == NONE, "foreground restarts the clock");
        }
        check(watchdog.waiting(270 * FRAME, 271, true) == FENCES, "failure after focus restored");

        for (int period : new int[]{0, 9}) {
            watchdog.progressed();
            long limit = GpuUiCapture.ProgressWatchdog.MAX_BLOCKED_NS;
            for (int frame = 0; frame * FRAME <= limit; frame++) {
                int poll = period == 0 ? 1 : 1 + frame / period;
                check(watchdog.waiting(frame * FRAME, poll, true) == (frame * FRAME == limit ? CONSUMER : NONE),
                        "absent or intermittent consumer cannot suppress recovery indefinitely");
            }
        }

        watchdog.progressed();
        for (int frame = 0; frame <= 20; frame++) {
            int poll = frame < 10 ? frame - 10 : frame - 9;
            check(watchdog.waiting(frame * FRAME, poll, true) == (frame == 20 ? FENCES : NONE),
                    "unsigned poll rollover skips zero without resetting the timeout");
        }

        var retry = new GpuUiCapture.RetryPolicy();
        check(retry.ready(0L), "fresh retry policy allows immediate GPU interop");
        long backoff1 = retry.scheduleRetry(10 * FRAME);
        check(backoff1 == GpuUiCapture.RetryPolicy.INITIAL_BACKOFF_NS, "first transient stall uses initial backoff");
        check(!retry.ready(10 * FRAME + backoff1 - 1L), "GPU interop stays in cooldown before backoff expires");
        check(retry.ready(10 * FRAME + backoff1), "GPU interop retries once backoff expires");
        long backoff2 = retry.scheduleRetry(10 * FRAME + backoff1);
        check(backoff2 == backoff1 * 2L, "consecutive transient stalls double the backoff");
        retry.succeeded();
        check(!retry.hasPendingRetries() && retry.ready(0L), "reclaimed slot resets retry backoff");

        long clock = 100 * FRAME;
        for (int attempt = 0; attempt < GpuUiCapture.RetryPolicy.MAX_RETRIES; attempt++) {
            long delay = retry.scheduleRetry(clock);
            check(delay > 0L, "attempts within limit remain retryable");
            clock += delay;
        }
        check(retry.scheduleRetry(clock) == 0L && retry.exhausted() && !retry.ready(clock + 600 * FRAME),
                "exceeding retry limit permanently disables GPU interop until reconnect");
        System.out.println("HUD fence progress contract passed");
    }

    private static void check(boolean result, String message) {
        if (!result) {
            throw new AssertionError(message);
        }
    }
}
