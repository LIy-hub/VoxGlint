package dev.minecraftue.bridge;

import java.util.concurrent.TimeUnit;

final class TextureReadbackRetryContract {
    public static void main(String[] args) {
        var retry = new TextureReadbackRetry();
        long now = Long.MAX_VALUE - TimeUnit.MILLISECONDS.toNanos(80);
        check(retry.ready(now), "fresh readback can start");
        for (int delay : new int[]{250, 500, 1000, 2000, 4000, 8000, 8000}) {
            check(retry.fail(now) == delay, "expected bounded backoff of " + delay + " ms");
            now += TimeUnit.MILLISECONDS.toNanos(delay);
            check(!retry.ready(now - 1), "same source stays blocked for the entire delay");
            check(retry.ready(now), "same source becomes retryable at the deadline");
        }
        retry.fail(now);
        retry.reset();
        check(retry.ready(now), "successful readback clears the remaining cooldown");
        check(retry.fail(now) == 250, "a failure after success starts with the initial delay");
        System.out.println("Dynamic texture readback retry contract passed");
    }

    private static void check(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }
}
