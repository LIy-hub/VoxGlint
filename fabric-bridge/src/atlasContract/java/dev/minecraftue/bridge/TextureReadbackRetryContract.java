package dev.minecraftue.bridge;

import com.mojang.blaze3d.textures.GpuTexture;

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
        checkTextureAccess();
        System.out.println("Dynamic texture readback retry contract passed");
    }

    private static final class Source {
        GpuTexture gpu;
        int calls;
        GpuTexture getTexture() {
            ++calls;
            if (gpu == null) throw new IllegalStateException("Texture does not exist, can't get it before something initializes it");
            return gpu;
        }
    }

    private static void checkTextureAccess() {
        var access = new DynamicTextureStream.TextureAccess<Source>(Source::getTexture);
        var id = McResources.parse("example:textures/test.png");
        var source = new Source();
        long ms = TimeUnit.MILLISECONDS.toNanos(1);
        check(access.open(id, source, 0) == null, "uninitialized texture waits without a lease");
        check(access.open(id, source, 250 * ms - 1) == null && source.calls == 1, "no per-frame getter exceptions");
        source.gpu = TestTextures.allocation();
        TestTextures.release(source.gpu);
        check(access.open(id, source, 250 * ms) == null && source.calls == 2, "closed GPU allocation triggers next delay");
        source.gpu = TestTextures.allocation();
        check(access.open(id, source, 750 * ms - 1) == null && source.calls == 2, "closed source shares readback backoff");
        check(access.open(id, source, 750 * ms) == source.gpu, "reinitialized GPU handle becomes usable");
        TestTextures.release(source.gpu);
        check(access.open(id, source, 751 * ms) == null, "closed handle invalidates an existing allocation");
        source.gpu = TestTextures.allocation();
        check(access.open(id, source, 1001 * ms) == source.gpu, "successful access resets the cooldown");
        source.gpu = null;
        check(access.open(id, source, 1002 * ms) == null, "closed and cleared handle becomes unavailable");
        var replacement = new Source();
        replacement.gpu = TestTextures.allocation();
        check(access.open(id, replacement, 1002 * ms) == replacement.gpu, "new source bypasses old cooldown");
        check(access.open(id, source, 1003 * ms) == null, "missing original source remains unavailable");
        access.reset();
        source.gpu = TestTextures.allocation();
        check(access.open(id, source, 1003 * ms) == source.gpu, "world reset drops all pending failures");

        var unexpected = new IllegalStateException("unrelated renderer error");
        var custom = new DynamicTextureStream.TextureAccess<Source>(ignored -> { throw unexpected; });
        try {
            custom.open(id, source, 0);
            throw new AssertionError("unexpected texture errors must propagate");
        } catch (IllegalStateException actual) {
            check(actual == unexpected, "unexpected errors retain their original identity");
        }
    }

    private static void check(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }
}
