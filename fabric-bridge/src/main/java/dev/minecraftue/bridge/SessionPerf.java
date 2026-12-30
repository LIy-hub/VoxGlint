package dev.minecraftue.bridge;

import java.io.BufferedWriter;
import java.io.IOException;
import java.lang.management.GarbageCollectorMXBean;
import java.lang.management.ManagementFactory;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.List;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;

/** Shared session is opt-out at launch. No file access or blocking queue put on client/transport threads. */
public final class SessionPerf {
    private static final String ROOT = System.getenv("VOXGLINT_SESSION_DIR");
    public static final boolean ACTIVE = ROOT != null && !ROOT.isBlank();
    private static final ArrayBlockingQueue<String> QUEUE = new ArrayBlockingQueue<>(2048);
    private static final AtomicLong LOST = new AtomicLong();
    private static volatile boolean closing;
    private static long frame;
    static {
        if (ACTIVE) {
            Thread writer = new Thread(SessionPerf::drain, "VoxGlint session");
            writer.setDaemon(true);
            writer.start();
            Runtime.getRuntime().addShutdownHook(new Thread(() -> {
                closing = true;
                try { writer.join(800); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
            }));
        }
    }

    public static String reportPath() {
        return ACTIVE ? Path.of(ROOT, "report.html").toString() : null;
    }

    private static void put(String line) {
        if (!QUEUE.offer(line)) LOST.incrementAndGet();
    }

    static void frame(long begin, long extraction, long dynamic, long render, long now) {
        if (ACTIVE) put("F\t" + (++frame) + "\t" + begin + "\t" + extraction + "\t" + dynamic + "\t" + render + "\t" + now);
    }

    static void span(String name, long start) {
        if (ACTIVE) put("S\t" + (frame+1) + "\t" + name + "\t" + start + "\t" + System.nanoTime());
    }

    static void surroundings(int scene, net.minecraft.world.phys.Vec3 eye, org.joml.Vector3fc f,
            int total, int missing, int glass, int front, int emitters, double nearest,
            String blocks, String lights, String colors, long start) {
        put("N\t"+start+"\t"+scene+"\t"+eye.x+"\t"+eye.y+"\t"+eye.z+"\t"+f.x()+"\t"+f.y()+"\t"+f.z()
                +"\t"+total+"\t"+missing+"\t"+glass+"\t"+front+"\t"+emitters+"\t"+nearest
                +"\t"+blocks+"\t"+lights+"\t"+colors+"\t"+(System.nanoTime()-start));
    }

    static void counter(String name, long a, long b, long c) {
        if (ACTIVE) put("K\t" + System.nanoTime() + "\t" + name + "\t" + a + "\t" + b + "\t" + c);
    }

    private static void drain() {
        List<GarbageCollectorMXBean> gcs = ManagementFactory.getGarbageCollectorMXBeans();
        long prevGcCount = 0, prevGcMs = 0;
        for (GarbageCollectorMXBean gc : gcs) {
            long c = gc.getCollectionCount(), t = gc.getCollectionTime();
            if (c > 0) prevGcCount += c;
            if (t > 0) prevGcMs += t;
        }
        try (BufferedWriter out = Files.newBufferedWriter(Path.of(ROOT, "mc.tsv"),
                StandardOpenOption.CREATE, StandardOpenOption.APPEND)) {
            long next = 0, bytes = 0;
            do {
                long now = System.nanoTime();
                if (next == 0 || now >= next || closing) {
                    long wall = System.currentTimeMillis();
                    out.write("B\t" + now + "\t" + wall + "\t" + System.nanoTime() + "\t" + LOST.get() + "\t" + bytes + "\n");
                    long gcCount = 0, gcMs = 0;
                    for (GarbageCollectorMXBean gc : gcs) {
                        long c = gc.getCollectionCount(), t = gc.getCollectionTime();
                        if (c > 0) gcCount += c;
                        if (t > 0) gcMs += t;
                    }
                    Runtime rt = Runtime.getRuntime();
                    long heapUsedMB = (rt.totalMemory() - rt.freeMemory()) >> 20;
                    long heapMaxMB = rt.maxMemory() >> 20;
                    out.write("G\t" + now + "\t" + Math.max(0, gcCount - prevGcCount) + "\t"
                            + Math.max(0, gcMs - prevGcMs) + "\t" + heapUsedMB + "\t" + heapMaxMB + "\n");
                    prevGcCount = gcCount;
                    prevGcMs = gcMs;
                    out.flush();
                    next = now + 1_000_000_000L;
                }
                String row = QUEUE.poll(200, TimeUnit.MILLISECONDS);
                if (row != null) {
                    out.write(row);
                    out.write('\n');
                    bytes += row.length()+1;
                    if (bytes > 128L*1024*1024) break;
                }
            } while (!closing || !QUEUE.isEmpty());
            out.write("X\t" + System.nanoTime() + "\t" + LOST.get()+"\n");
        } catch (IOException | InterruptedException e) {
            System.err.println("VoxGlint session telemetry stopped: " + e);
        }
    }
}
