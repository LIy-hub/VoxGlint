package dev.minecraftue.bridge;

import java.lang.management.ManagementFactory;
import java.lang.management.ThreadMXBean;

import jdk.jfr.Category;
import jdk.jfr.DataAmount;
import jdk.jfr.Enabled;
import jdk.jfr.Event;
import jdk.jfr.EventType;
import jdk.jfr.FlightRecorder;
import jdk.jfr.Label;
import jdk.jfr.Name;
import jdk.jfr.Recording;
import jdk.jfr.Registered;
import jdk.jfr.StackTrace;
import jdk.jfr.Timespan;

@Name("voxglint.VoxyIngestTick")
@Label("VoxGlint Voxy client ingest tick")
@Category({"VoxGlint", "External LOD"})
@Enabled(false)
@Registered(false)
@StackTrace(false)
public final class VoxyIngestTickEvent extends Event {
    enum Phase { BIND, WORLD, SEED, NATIVE_GATE, SEARCH, SNAPSHOT, ENQUEUE }

    private static volatile EventType eventType;
    private static ThreadMXBean cpuClock;
    private static com.sun.management.ThreadMXBean allocationCounter;

    @Label("World serial") int scene;
    @Label("World context initialized") boolean worldInitialized;
    @Label("Native world read lock unavailable") boolean worldBusy;
    @Label("Native jobs before dispatch") int nativeJobs = -1;
    @Label("Pending columns after dispatch") int pendingColumns;
    @Label("Sections copied") int copiedSections;
    @Label("Sections accepted") int submittedSections;
    @Label("Thread CPU time") @Timespan(Timespan.NANOSECONDS) long cpuNanos;
    @Label("Thread allocated bytes") @DataAmount(DataAmount.BYTES) long allocatedBytes;
    @Label("Vendor binding") @Timespan(Timespan.NANOSECONDS) long bindNanos;
    @Label("World context and ticket retirement") @Timespan(Timespan.NANOSECONDS) long worldNanos;
    @Label("Chunk cache seeding") @Timespan(Timespan.NANOSECONDS) long seedNanos;
    @Label("Native queue and world lookup") @Timespan(Timespan.NANOSECONDS) long nativeGateNanos;
    @Label("Chunk search and bookkeeping") @Timespan(Timespan.NANOSECONDS) long searchNanos;
    @Label("Section and light snapshots") @Timespan(Timespan.NANOSECONDS) long snapshotNanos;
    @Label("Native enqueue") @Timespan(Timespan.NANOSECONDS) long enqueueNanos;

    private transient long cpuBefore;
    private transient long allocatedBefore;
    private transient Phase phase;
    private transient long phaseStarted;

    public static void enableIn(Recording recording) {
        if (eventType == null) {
            var threads = ManagementFactory.getThreadMXBean();
            if (threads.isCurrentThreadCpuTimeSupported() && threads.isThreadCpuTimeEnabled()) cpuClock = threads;
            if (threads instanceof com.sun.management.ThreadMXBean allocation && allocation.isThreadAllocatedMemorySupported()
                    && allocation.isThreadAllocatedMemoryEnabled()) allocationCounter = allocation;
            FlightRecorder.register(VoxyIngestTickEvent.class);
            eventType = EventType.getEventType(VoxyIngestTickEvent.class);
        }
        recording.enable(VoxyIngestTickEvent.class);
    }

    static VoxyIngestTickEvent start(int scene) {
        var type = eventType;
        if (type == null || !type.isEnabled()) return null;
        var event = new VoxyIngestTickEvent();
        event.scene = scene;
        event.cpuBefore = cpuTime();
        event.allocatedBefore = allocatedBytes();
        event.phase = Phase.BIND;
        event.begin();
        event.phaseStarted = System.nanoTime();
        return event;
    }

    void enter(Phase next) {
        recordPhase(System.nanoTime());
        phase = next;
    }

    void finish() {
        recordPhase(System.nanoTime());
        end();
        cpuNanos = delta(cpuBefore, cpuTime());
        allocatedBytes = delta(allocatedBefore, allocatedBytes());
        commit();
    }

    private void recordPhase(long now) {
        long elapsed = now - phaseStarted;
        switch (phase) {
            case BIND -> bindNanos += elapsed;
            case WORLD -> worldNanos += elapsed;
            case SEED -> seedNanos += elapsed;
            case NATIVE_GATE -> nativeGateNanos += elapsed;
            case SEARCH -> searchNanos += elapsed;
            case SNAPSHOT -> snapshotNanos += elapsed;
            case ENQUEUE -> enqueueNanos += elapsed;
        }
        phaseStarted = now;
    }

    private static long cpuTime() {
        return cpuClock == null ? -1 : cpuClock.getCurrentThreadCpuTime();
    }

    private static long allocatedBytes() {
        return allocationCounter == null ? -1 : allocationCounter.getCurrentThreadAllocatedBytes();
    }

    private static long delta(long before, long after) {
        return before < 0 || after < before ? -1 : after - before;
    }
}
