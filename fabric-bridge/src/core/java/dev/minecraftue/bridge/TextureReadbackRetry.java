package dev.minecraftue.bridge;

import java.util.concurrent.TimeUnit;

final class TextureReadbackRetry {
    private static final int INITIAL_DELAY_MS = 250;
    private static final int MAX_DELAY_MS = 8_000;

    private int delayMs;
    private long retryAt;

    boolean ready(long now) {
        return delayMs == 0 || now - retryAt >= 0;
    }

    int fail(long now) {
        delayMs = delayMs == 0 ? INITIAL_DELAY_MS : Math.min(delayMs * 2, MAX_DELAY_MS);
        retryAt = now + TimeUnit.MILLISECONDS.toNanos(delayMs);
        return delayMs;
    }

    void reset() {
        delayMs = 0;
    }
}
