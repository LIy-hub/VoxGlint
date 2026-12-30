package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.function.BooleanSupplier;
import java.util.function.Predicate;

/** Optional, one-shot generation, bounded independent producer. Never runs on a
 * base-atlas worker or waits for capacity on the client thread. */
final class HeightTransfer implements AutoCloseable {
    static final int GENERATION = 1;
    static final long MAX_PLANE_BYTES = 32L * 1024 * 1024;
    static final String PROPERTY = "minecraftue.experimentalTerrainHeight";
    static boolean enabled() {
        String override = System.getProperty(PROPERTY);
        return override != null ? Boolean.parseBoolean(override) : "1".equals(System.getenv("VOXGLINT_POM"));
    }
    // Same v30 negotiated meaning as TerrainAtlasTransfer's bounds guard.
    static final long CAP_BOUNDS = 1L << 33, CAP_LAVA = 1L << 35, CAP_LAVA_FLOW = 1L << 36;
    static boolean allowed(long caps) {
        return enabled() && (caps & HeightWire.CAP_TERRAIN_HEIGHT_R8) != 0 && (caps & CAP_BOUNDS) != 0
                && ((caps & CAP_LAVA) == 0 || (caps & CAP_LAVA_FLOW) != 0);
    }

    private final int scene;
    private final ArrayBlockingQueue<ByteBuffer> pending = new ArrayBlockingQueue<>(2);
    private final Thread producer;
    private volatile boolean closed, finished;
    private volatile RuntimeException failure;

    private HeightTransfer(int scene, HeightWire.Begin begin, TerrainHeightPlane plane) {
        this.scene = scene;
        producer = new Thread(() -> produce(begin, plane), "Minecraft UE optional height rows");
        producer.setDaemon(true);
        producer.start();
    }

    static HeightTransfer create(int scene, byte[] key, TerrainHeightPlane plane) {
        if (scene == 0 || key == null || key.length != HeightWire.KEY_BYTES || plane == null
                || plane.sampleRects().isEmpty()) return null;
        long bytes = 0;
        for (int i = 0; i < plane.mips(); i++) bytes += (long)(plane.width() >> i) * (plane.height() >> i);
        if (bytes > MAX_PLANE_BYTES) return null;
        var begin = HeightWire.offer(scene, GENERATION, key, plane);
        HeightWire.encode(begin); // Validate metadata before starting optional work.
        return new HeightTransfer(scene, begin, plane);
    }

    private static ByteBuffer frame(int type, byte[] payload) {
        return ByteBuffer.allocate(5 + payload.length).putInt(1 + payload.length)
                .put((byte) type).put(payload).flip();
    }

    private boolean offer(int type, byte[] payload) throws InterruptedException {
        var packet = frame(type, payload);
        while (!closed) {
            if (pending.offer(packet, 100, TimeUnit.MILLISECONDS)) {
                if (closed) pending.clear();
                return !closed;
            }
        }
        return false;
    }

    private void produce(HeightWire.Begin begin, TerrainHeightPlane plane) {
        try {
            var verifier = new HeightWire.Verifier(begin);
            if (!offer(HeightWire.BEGIN, HeightWire.encode(begin))) return;
            for (int m = 0; m < plane.mips() && !closed; m++) {
                int w = plane.width() >> m, h = plane.height() >> m;
                int batch = Math.max(1, TerrainHeightPlane.MAX_ROW_PACKET_BYTES / w);
                for (int y = 0; y < h && !closed; ) {
                    int count = Math.min(batch, h-y);
                    var rows = new HeightWire.Rows(scene, GENERATION, m, y, count, plane.rows(m,y,count));
                    verifier.accept(rows);
                    if (!offer(HeightWire.ROWS, HeightWire.encode(rows,begin))) return;
                    y += count;
                }
            }
            if (!closed) offer(HeightWire.COMMIT, HeightWire.encode(
                    new HeightWire.Commit(scene, GENERATION, verifier.finishDigest())));
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        } catch (RuntimeException ex) {
            failure = ex;
        } finally {
            finished = true;
        }
    }

    // Returns true when no more optional work remains. A scene switch needs no
    // ABORT: the subsequent WORLD declaration on the same FIFO invalidates it.
    // A producer failure sends an optional abort if there is still capacity.
    boolean flush(int activeScene, boolean allowed, BooleanSupplier canQueue, Predicate<ByteBuffer> send) {
        if (closed) return true;
        if (scene != activeScene || !allowed) { close(); return true; }
        if (!canQueue.getAsBoolean()) return false;
        if (failure != null) {
            if (!send.test(frame(HeightWire.ABORT, HeightWire.encode(new HeightWire.Abort(scene,GENERATION)))))
                return false;
            close();
            return true;
        }
        var packet = pending.peek();
        if (packet != null && send.test(packet.duplicate())) pending.poll();
        if (finished && pending.isEmpty()) { close(); return true; }
        return false;
    }

    @Override public void close() {
        closed = true;
        producer.interrupt();
        pending.clear();
    }
}
