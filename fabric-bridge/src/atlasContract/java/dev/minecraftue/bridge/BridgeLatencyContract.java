package dev.minecraftue.bridge;

import dev.minecraftue.bridge.diag.JsonWriter;

final class BridgeLatencyContract {
    static void run() throws InterruptedException {
        var capture = new BridgeLatencyCapture.Session(new Object(), 73, -2L, 8);
        capture.frame(8, true);
        capture.frame(8, true);
        capture.frame(9, false);
        capture.eventAt(0, "invalid", 0, 0, 0);
        var source = capture.stamp();
        int size = BridgeWire.TERRAIN_SHM_BYTES + FrameStamp.bytes(source);
        var frame = BridgeWire.frame(BridgeWire.TERRAIN_SHM, size).putInt(8).putLong(155);
        frame.position(5 + BridgeWire.TERRAIN_SHM_BYTES);
        source.write(frame);
        frame.flip();
        var descriptor = BridgeLatencyCapture.terrainFrame(capture, frame);
        if (descriptor == null || descriptor.scene() != 8 || descriptor.token() != 155 || frame.position() != 0) {
            throw new AssertionError("timing trailer could not be read without changing wire position");
        }
        var other = new BridgeLatencyCapture.Session(new Object(), 74, 5, 8);
        if (BridgeLatencyCapture.terrainFrame(other, frame) != null) {
            throw new AssertionError("descriptor from an earlier request was accepted");
        }
        Thread sender = new Thread(() -> BridgeLatencyCapture.descriptorSent(descriptor), "test-descriptor");
        sender.start();
        sender.join();
        for (int index = 0; index < 16_384; index++) capture.event("capacity", index, 0, 0);
        capture.finish();
        BridgeLatencyCapture.descriptorSent(descriptor);
        var sample = capture.snapshot();
        if (sample.events().size() != 16_384 || sample.timingDropped() != 3 || sample.invalidClocks() != 1
                || sample.frequency() != source.frequency() || sample.start() > source.counter()
                || sample.end() < source.counter() || sample.foregroundFrames() != 2 || sample.otherFrames() != 1
                || !JsonWriter.encode(sample.events().get(2)).contains("\"editDescriptorSent\"")) {
            throw new AssertionError("latency capture capacity, clock, session isolation or foreground accounting failed");
        }
    }
}
