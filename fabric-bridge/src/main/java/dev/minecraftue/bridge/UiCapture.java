package dev.minecraftue.bridge;

import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.logging.LogUtils;
import org.slf4j.Logger;

import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.util.UUID;

/** Publishes full-resolution pixels through acknowledged shared-memory slots. */
public final class UiCapture {
    public static final UiCapture INSTANCE = new UiCapture();
    private static final Logger LOGGER = LogUtils.getLogger();

    private final HudReadback[] readbacks = {new McGpu.Readback(), new McGpu.Readback(), new McGpu.Readback()};
    private final java.util.ArrayDeque<HudReadback> pending = new java.util.ArrayDeque<>(3);
    private int nextReadback;
    private final GpuUiCapture gpu = new GpuUiCapture();
    private Source source;
    private boolean waitingForPeer;
    private McGpu.Fence retirementFence;

    private UiCapture() {}

    String diagnosticPath() {
        return source == null ? "inactive" : gpu.active() ? "GPU" : "CPU";
    }

    static boolean supportsSize(int width, int height) {
        return width > 0 && height > 0 && width <= BridgeWire.MAX_UI_EDGE && height <= BridgeWire.MAX_UI_EDGE
                && (long) width * height <= BridgeWire.MAX_UI_PIXELS;
    }

    void setConnection(LocalTransport.Connection connection) {
        if (waitingForPeer || (source == null ? null : source.connection) == connection) {
            return;
        }
        gpu.reset();
        if (source != null) {
            source.close();
        }
        source = null;
        if (connection != null) {
            try {
                source = new Source(connection);
            } catch (RuntimeException failure) {
                LOGGER.error("Could not allocate Minecraft UE interface buffers", failure);
                connection.invalidate();
            }
        }
    }

    public void capture(RenderTarget target) {
        Source current = source;
        int width = target.width;
        int height = target.height;
        if (waitingForPeer || current == null || !supportsSize(width, height)) {
            return;
        }
        int generation = BridgePresentation.viewportGeneration(current.connection, width, height);
        if (BridgePresentation.hasHandedOff(current.connection) && generation == 0) {
            return;
        }
        boolean opaque = !WorldBridge.INSTANCE.isSceneBridged();
        long now = System.nanoTime();
        var timing = BridgeLatencyCapture.current(current.connection);
        long contentAt = timing == null ? 0 : FrameStamp.counterNow();
        if (generation != 0 && gpu.capture(current.connection, target, generation, opaque, now, timing, contentAt)) {
            current.lastSlot = -1;
            return;
        }
        if (!current.connection.hasFreeUiSlot()) {
            if (timing != null) timing.event("hudCpuNoSlot", 0, 0, 0);
            return;
        }
        pollReadbacks();
        if (pending.size() < readbacks.length) {
            HudReadback readback = readbacks[nextReadback];
            readback.request(target, pixels -> {
                if (!waitingForPeer && source == current && !gpu.active()) {
                    publish(current, pixels, width, height, generation, opaque, now, timing, contentAt);
                }
            });
            pending.addLast(readback);
            nextReadback = (nextReadback + 1) % readbacks.length;
            return;
        }
        if (timing != null) timing.event("hudCpuReadbacksBusy", 0, 0, 0);
    }

    public void afterFrameSubmit() {
        gpu.afterFrameSubmit();
        pollReadbacks();
    }

    private void pollReadbacks() {
        while (!pending.isEmpty() && !pending.getFirst().pollPending()) pending.removeFirst();
    }

    private void publish(Source current, ByteBuffer pixels, int width, int height, int generation,
                         boolean opaque, long captureTime, BridgeLatencyCapture.Session timing, long contentAt) {
        int dimensions = (width << 16) | height;
        if (current.lastSlot >= 0 && current.dimensions == dimensions
                && current.generation == generation && current.opaque == opaque
                && pixels.mismatch(current.pixels(current.lastSlot, pixels.remaining())) < 0) {
            if (timing != null) timing.event("hudCpuUnchanged", 0, 0, 0);
            return;
        }
        int slot = current.connection.reserveUiSlot();
        if (slot < 0) {
            if (timing != null) timing.event("hudCpuNoSlot", 0, 0, 0);
            return;
        }
        current.pixels(slot, pixels.remaining()).put(pixels);
        VarHandle.fullFence();
        current.dimensions = dimensions;
        current.generation = generation;
        current.lastSlot = slot;
        current.opaque = opaque;
        int readbackMicros = (int) Math.min(Integer.MAX_VALUE, (System.nanoTime() - captureTime) / 1_000);
        if (timing != null) {
            long detail = (Integer.toUnsignedLong(generation) << 32) | Integer.toUnsignedLong(readbackMicros);
            long key = current.id.getMostSignificantBits() ^ slot;
            timing.eventAt(contentAt, "hudCpuContent", key, detail, 0);
            timing.event("hudCpuPublished", key, detail, 0);
        }
        current.connection.sendUi(BridgeWire.frame(BridgeWire.UI, BridgeWire.UI_NOTICE_BYTES)
                .putLong(current.id.getMostSignificantBits()).putLong(current.id.getLeastSignificantBits())
                .putInt(dimensions).put((byte) slot).put((byte) (opaque ? 1 : 0)).putInt(readbackMicros)
                .putInt(generation).flip());
    }

    void holdForPeerRelease() {
        waitingForPeer = true;
    }

    void retireSession() {
        boolean usedGpu = source != null;
        waitingForPeer = false;
        setConnection(null);
        for (HudReadback readback : readbacks) readback.release();
        if (usedGpu) {
            retirementFence = McGpu.fence();
        }
    }

    boolean sessionRetired() {
        if (!gpu.retired()) {
            return false;
        }
        pollReadbacks();
        if (!pending.isEmpty()) return false;
        if (retirementFence != null) {
            if (!retirementFence.ready()) {
                return false;
            }
            retirementFence.close();
            retirementFence = null;
        }
        return true;
    }

    public void close() {
        waitingForPeer = false;
        setConnection(null);
        for (HudReadback readback : readbacks) {
            readback.release();
        }
        if (retirementFence != null) {
            retirementFence.close();
            retirementFence = null;
        }
    }

    private static final class Source implements AutoCloseable {
        private static final int MAPPING_BYTES = BridgeWire.UI_SLOTS * BridgeWire.UI_SLOT_BYTES;
        final LocalTransport.Connection connection;
        final UUID id = UUID.randomUUID();
        final SharedMemory mapping;
        int dimensions;
        int generation;
        int lastSlot = -1;
        boolean opaque;

        Source(LocalTransport.Connection connection) {
            this.connection = connection;
            mapping = SharedMemory.create(id, MAPPING_BYTES);
        }

        ByteBuffer pixels(int slot, int bytes) {
            return mapping.buffer().slice(slot * BridgeWire.UI_SLOT_BYTES, bytes);
        }

        @Override
        public void close() {
            mapping.close();
        }
    }
}
