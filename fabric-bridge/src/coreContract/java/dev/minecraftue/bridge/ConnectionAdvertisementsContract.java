package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;

public final class ConnectionAdvertisementsContract {
    private record Far(int radius) {
        ByteBuffer encode() { return BridgeWire.frame(76, 4).putInt(radius).flip(); }
    }
    private static int assertions;

    private static void require(boolean condition, String message) {
        assertions++;
        if (!condition) throw new AssertionError(message);
    }

    private static byte[] bytes(ByteBuffer buffer) {
        byte[] result = new byte[buffer.remaining()];
        buffer.duplicate().get(result);
        return result;
    }

    private static void exact(ByteBuffer actual, ByteBuffer expected, String label) {
        require(Arrays.equals(bytes(actual), bytes(expected)), label);
    }

    public static void main(String[] args) {
        var cache = new ConnectionAdvertisements<Far>();
        var first = new ConnectionAdvertisements.Video(32, 60, 3, 2, 16);
        var second = new ConnectionAdvertisements.Video(28, 0, 1, 1, 1);
        var far1 = new Far(8);
        var far2 = new Far(16);
        var sent = new ArrayList<ByteBuffer>();
        var accepted = new boolean[]{false};
        java.util.function.Predicate<ByteBuffer> send = frame -> {
            sent.add(frame);
            return accepted[0];
        };
        require(!cache.hasWindow() && cache.video() == null && !cache.hasFarSettings(), "empty connection");
        require(!cache.publishWindow(-100, 200, 1920, 1080, true, send), "rejected window");
        require(!cache.hasWindow(), "no false window publication");
        exact(sent.get(0), ByteBuffer.wrap(new byte[]{0,0,0,14,12,-1,-1,-1,-100,0,0,0,(byte)200,7,(byte)128,4,56,1}), "literal v30 window bytes");
        accepted[0] = true;
        require(cache.publishWindow(-100, 200, 1920, 1080, true, send), "retry accepted window");
        require(cache.hasWindow(), "window now published");
        require(cache.publishWindow(0, 0, 640, 480, false, send) && sent.size() == 2, "published window not repeated");

        accepted[0] = false;
        cache.publishVideo(first, send);
        require(cache.video() == null && cache.videoChanged(first), "rejected video remains retryable");
        cache.publishFullscreen(1, send);
        require(cache.fullscreenChanged(1), "rejected fullscreen remains retryable");
        cache.publishInput(0, send);
        require(cache.inputChanged(0), "rejected input remains retryable");
        exact(sent.get(2), ByteBuffer.wrap(new byte[]{0,0,0,7,16,32,0,60,3,2,16}), "literal v30 video bytes");
        exact(sent.get(3), ByteBuffer.wrap(new byte[]{0,0,0,2,14,1}), "literal v30 fullscreen bytes");
        exact(sent.get(4), ByteBuffer.wrap(new byte[]{0,0,0,2,9,0}), "literal v30 input bytes");

        accepted[0] = true;
        cache.publishVideo(first, send);
        cache.publishFullscreen(1, send);
        cache.publishInput(0, send);
        require(cache.video().equals(first) && !cache.fullscreenChanged(1) && !cache.inputChanged(0), "accepted settings cached");
        int count = sent.size();
        cache.publishVideo(new ConnectionAdvertisements.Video(32, 60, 3, 2, 16), send);
        cache.publishFullscreen(1, send);
        cache.publishInput(0, send);
        require(sent.size() == count, "duplicate settings suppressed");

        accepted[0] = false;
        cache.publishVideo(second, send);
        require(cache.video().equals(first), "rejected video update retains accepted old value");
        cache.publishFullscreen(0, send);
        cache.publishInput(1, send);
        require(!cache.fullscreenChanged(1) && !cache.inputChanged(0), "old accepted control settings retained");
        require(!cache.publishFar(far1, far1::encode, send), "far rejection returns false and caller can stop before World");
        require(!cache.hasFarSettings(), "rejected far settings not cached");
        accepted[0] = true;
        require(cache.publishFar(far1, far1::encode, send), "far settings accepted");
        exact(sent.get(sent.size() - 1), far1.encode(), "far bytes preserved from caller");
        require(cache.hasFarSettings(), "far accepted");
        count = sent.size();
        require(cache.publishFar(new Far(8), () -> { throw new AssertionError("unchanged far reencoded"); }, send),
                "equal far cached");
        require(sent.size() == count, "far duplicate suppressed");
        accepted[0] = false;
        require(!cache.publishFar(far2, far2::encode, send) && !cache.farChanged(far1), "far rejection retains previous accepted value");

        cache.resetForConnection();
        require(!cache.hasWindow() && cache.video() == null && !cache.hasFarSettings(), "new connection clears all publications");
        require(cache.fullscreenChanged(1) && cache.inputChanged(0) && cache.videoChanged(first) && cache.farChanged(far1), "same values re-advertised after reconnect");
        accepted[0] = true;
        cache.publishWindow(0, 0, 800, 600, false, send);
        cache.publishVideo(second, send);
        cache.publishFullscreen(0, send);
        cache.publishInput(1, send);
        require(cache.publishFar(far2, far2::encode, send) && cache.video().equals(second), "new peer accepts latest settings");
        // Existing transport exceptions propagate without claiming accepted state.
        cache.resetForConnection();
        var exception = new IllegalStateException("send failed");
        java.util.function.Predicate<ByteBuffer> throwing = frame -> { throw exception; };
        try { cache.publishWindow(1,2,3,4,false,throwing); throw new AssertionError("expected failure"); }
        catch (IllegalStateException observed) { require(observed == exception && !cache.hasWindow(), "window exception not accepted"); }
        try { cache.publishVideo(first,throwing); throw new AssertionError("expected failure"); }
        catch (IllegalStateException observed) { require(observed == exception && cache.video() == null, "video exception not accepted"); }
        try { cache.publishFullscreen(1,throwing); throw new AssertionError("expected failure"); }
        catch (IllegalStateException observed) { require(observed == exception && cache.fullscreenChanged(1), "fullscreen exception not accepted"); }
        try { cache.publishInput(0,throwing); throw new AssertionError("expected failure"); }
        catch (IllegalStateException observed) { require(observed == exception && cache.inputChanged(0), "input exception not accepted"); }
        try { cache.publishFar(far1,far1::encode,throwing); throw new AssertionError("expected failure"); }
        catch (IllegalStateException observed) { require(observed == exception && !cache.hasFarSettings(), "far exception not accepted"); }
        try { cache.publishFar(far1,() -> { throw exception; },send); throw new AssertionError("expected failure"); }
        catch (IllegalStateException observed) { require(observed == exception && !cache.hasFarSettings(), "encoding exception not accepted"); }
        System.out.println("ConnectionAdvertisementsContract PASS: " + assertions + " assertions");
    }
}
