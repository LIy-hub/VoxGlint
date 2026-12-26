package dev.minecraftue.bridge;

import jdk.jfr.Category;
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

@Name("voxglint.DhRenderMaintenance")
@Label("VoxGlint DH render maintenance")
@Category({"VoxGlint", "External LOD"})
@Enabled(false)
@Registered(false)
@StackTrace(false)
public final class DhRenderMaintenanceEvent extends Event {
    private static volatile EventType eventType;

    @Label("Native render-thread tasks") @Timespan(Timespan.NANOSECONDS) long renderTasksNanos;
    @Label("Polled client level") boolean polledLevel;

    public static void enableIn(Recording recording) {
        if (eventType == null) {
            FlightRecorder.register(DhRenderMaintenanceEvent.class);
            eventType = EventType.getEventType(DhRenderMaintenanceEvent.class);
        }
        recording.enable(DhRenderMaintenanceEvent.class).withoutThreshold();
    }

    static DhRenderMaintenanceEvent start() {
        var type = eventType;
        if (type == null || !type.isEnabled()) return null;
        var event = new DhRenderMaintenanceEvent();
        event.begin();
        return event;
    }
}
