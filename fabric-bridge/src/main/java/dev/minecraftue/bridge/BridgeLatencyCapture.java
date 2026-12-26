package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicReference;

/** Same-machine performance samples scoped to the negotiated connection and request. */
public final class BridgeLatencyCapture {
    // An intervening light update can invalidate the speculative compile before collection.
    static final boolean EARLY_EDITS = Boolean.parseBoolean(System.getProperty("voxglint.interactionEarlyEdit", "false"));
    private static final int LIMIT = 16_384;
    private static final int STAMP_BYTES = Integer.BYTES + Long.BYTES * 2;
    private static volatile Session active;
    private static final AtomicReference<Session> finished = new AtomicReference<>();

    public record Event(long counter, int scene, String stage, String key, String detail, int value) {}

    public record Snapshot(long requestId, String session, long frequency, long start, long end,
                           int timingDropped, int invalidClocks, int foregroundFrames, int otherFrames,
                           boolean earlyEdit, List<Event> events) {}

    static final class Session {
        private volatile Object peer;
        private final int request;
        private final long nonce;
        private final long frequency = FrameStamp.frequencyHz();
        private final long start = FrameStamp.counterNow();
        private final Event[] events = new Event[LIMIT];
        private int next;
        private long sequence;
        private int dropped;
        private int invalidClocks;
        private long end;
        private volatile int scene;
        private boolean foreground;
        private boolean hasContext;
        private int foregroundFrames;
        private int otherFrames;

        Session(Object peer, int request, long nonce, int scene) {
            this.peer = peer;
            this.request = request;
            this.nonce = nonce;
            this.scene = scene;
        }

        long nextId() { return ++sequence; } // Only the client thread creates keys.

        FrameStamp stamp() { return FrameStamp.capture(request); }

        void event(String stage, int scene, long key, long detail, int value) {
            eventAt(FrameStamp.counterNow(), stage, scene, key, detail, value);
        }

        void event(String stage, long key, long detail, int value) { event(stage, scene, key, detail, value); }

        void eventAt(long at, String stage, long key, long detail, int value) {
            eventAt(at, stage, scene, key, detail, value);
        }

        synchronized void eventAt(long at, String stage, int scene, long key, long detail, int value) {
            if (end != 0) return;
            if (at < start) {
                invalidClocks++;
                return;
            }
            if (next == LIMIT) {
                dropped++;
                return;
            }
            events[next++] = new Event(at, scene, stage, Long.toUnsignedString(key), Long.toUnsignedString(detail), value);
        }

        synchronized void frame(int scene, boolean nowForeground) {
            if (!hasContext || foreground != nowForeground || this.scene != scene) {
                event("foreground", scene, 0, 0, nowForeground ? 1 : 0);
            }
            hasContext = true;
            this.scene = scene;
            foreground = nowForeground;
            if (nowForeground) foregroundFrames++;
            else otherFrames++;
        }

        synchronized void finish() {
            end = FrameStamp.counterNow();
            peer = null;
        }

        synchronized Snapshot snapshot() {
            return new Snapshot(Integer.toUnsignedLong(request), Long.toUnsignedString(nonce), frequency, start, end,
                    dropped, invalidClocks, foregroundFrames, otherFrames, EARLY_EDITS,
                    List.of(Arrays.copyOf(events, next)));
        }
    }

    record FrameRef(Session capture, int scene, long token) {}

    static void start(LocalTransport.Connection peer, int request, int scene) {
        finished.set(null);
        active = new Session(peer, request, peer.timingSession(), scene);
    }

    static void finish(LocalTransport.Connection peer, int request) {
        Session capture = current(peer);
        if (capture == null || capture.request != request) return;
        capture.finish();
        finished.set(capture);
        active = null;
    }

    public static Object result(Map<String, Object> result) {
        Session capture = finished.get();
        Object request = result.get("requestId");
        if (capture == null || !(request instanceof Number id) || id.intValue() != capture.request) {
            return Map.of("state", "unavailable");
        }
        finished.compareAndSet(capture, null);
        return capture.snapshot();
    }

    static Session current(LocalTransport.Connection peer) {
        Session capture = active;
        return capture != null && capture.peer == peer ? capture : null;
    }

    public static boolean isCapturing() { return active != null; }

    public static void serverBlockState(long block, boolean matchesVisibleState) {
        Session capture = active;
        if (capture != null) capture.event("editServerState", block, 0, matchesVisibleState ? 1 : 0);
    }

    public static void serverBlockAcknowledged(int sequence) {
        Session capture = active;
        if (capture != null) capture.event("editServerAcknowledged", Integer.toUnsignedLong(sequence), 0, 0);
    }

    static void frameContext(LocalTransport.Connection peer, int scene, boolean managedForeground) {
        Session capture = current(peer);
        if (capture != null) capture.frame(scene, managedForeground);
    }

    static void lookConsumed(LocalTransport.Connection peer, int captureId, int serial) {
        Session capture = current(peer);
        if (capture != null) capture.event("lookConsumed", capture.scene,
                Integer.toUnsignedLong(serial), Integer.toUnsignedLong(captureId), 0);
    }

    static FrameRef terrainFrame(LocalTransport.Connection peer, ByteBuffer frame) {
        return terrainFrame(current(peer), frame);
    }

    static FrameRef terrainFrame(Session capture, ByteBuffer frame) {
        if (capture == null) return null;
        int start = frame.position();
        int size = frame.remaining();
        if ((size != 5 + BridgeWire.TERRAIN_SHM_BYTES + STAMP_BYTES
                && size != 5 + BridgeWire.TERRAIN_SHM_BATCHED_BYTES + STAMP_BYTES)
                || Byte.toUnsignedInt(frame.get(start + 4)) != BridgeWire.TERRAIN_SHM
                || frame.getInt(start + size - STAMP_BYTES) != capture.request) return null;
        return new FrameRef(capture, frame.getInt(start + 5), frame.getLong(start + 9));
    }

    static void descriptorSent(FrameRef frame) {
        if (frame != null) frame.capture.event("editDescriptorSent", frame.scene, frame.token, 0, 0);
    }

    static void shmPublished(LocalTransport.Connection peer, int scene, long token, FrameStamp stamp) {
        if (stamp == null) return;
        Session capture = current(peer);
        if (capture != null && stamp.request() == capture.request) {
            capture.event("editShmPublished", scene, token, 0, 0);
        }
    }

    private BridgeLatencyCapture() {}
}
