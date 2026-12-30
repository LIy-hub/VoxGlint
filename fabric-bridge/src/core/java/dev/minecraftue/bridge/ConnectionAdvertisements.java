package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.function.Predicate;
import java.util.function.Supplier;

/** Client-thread state for reliable settings already accepted by the current peer's queues.
 * Does not own the peer, read game options, publish World, or grant write authority.
 */
final class ConnectionAdvertisements<FarSettings> {
    record Video(int viewDistance, int fpsLimit, int flags, int filtering, int anisotropy) {}

    private Video video;
    private FarSettings far;
    private int input = -1;
    private int fullscreen = -1;
    private boolean window;

    void resetForConnection() {
        input = -1;
        fullscreen = -1;
        window = false;
        video = null;
        far = null;
    }

    boolean hasWindow() { return window; }
    Video video() { return video; }
    boolean hasFarSettings() { return far != null; }
    boolean videoChanged(Video value) { return !value.equals(video); }
    boolean fullscreenChanged(int value) { return fullscreen != value; }
    boolean inputChanged(int value) { return input != value; }
    boolean farChanged(FarSettings value) { return !value.equals(far); }

    boolean publishWindow(int x, int y, int width, int height, boolean singleWindow,
                          Predicate<ByteBuffer> send) {
        if (window) return true;
        window = send.test(BridgeWire.frame(BridgeWire.WINDOW, 13)
                .putInt(x).putInt(y).putShort((short) width).putShort((short) height)
                .put((byte) (singleWindow ? 1 : 0)).flip());
        return window;
    }

    void publishVideo(Video value, Predicate<ByteBuffer> send) {
        if (videoChanged(value) && send.test(
                BridgeWire.frame(BridgeWire.VIDEO_SETTINGS, BridgeWire.VIDEO_SETTINGS_BYTES)
                        .put((byte) value.viewDistance()).putShort((short) value.fpsLimit())
                        .put((byte) value.flags()).put((byte) value.filtering()).put((byte) value.anisotropy()).flip())) {
            video = value;
        }
    }

    void publishFullscreen(int value, Predicate<ByteBuffer> send) {
        if (fullscreenChanged(value) && send.test(BridgeWire.frame(BridgeWire.WINDOW_MODE, 1)
                .put((byte) value).flip())) {
            fullscreen = value;
        }
    }

    void publishInput(int value, Predicate<ByteBuffer> send) {
        if (inputChanged(value) && send.test(BridgeWire.frame(BridgeWire.INPUT_AVAILABILITY, 1)
                .put((byte) value).flip())) {
            input = value;
        }
    }

    boolean publishFar(FarSettings value, Supplier<ByteBuffer> encode, Predicate<ByteBuffer> send) {
        if (!farChanged(value)) return true;
        if (!send.test(encode.get())) return false;
        far = value;
        return true;
    }
}
