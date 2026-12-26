package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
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

import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.util.Optional;

@Name("voxglint.DhRenderTask")
@Label("VoxGlint DH render task")
@Category({"VoxGlint", "External LOD"})
@Enabled(false)
@Registered(false)
@StackTrace(false)
public final class DhRenderTaskEvent extends Event {
    private static volatile EventType eventType;
    private static volatile Thread maintenanceThread;

    @Label("DH task name") String taskName;

    public static void enableIn(Recording recording) {
        if (eventType == null) {
            FlightRecorder.register(DhRenderTaskEvent.class);
            eventType = EventType.getEventType(DhRenderTaskEvent.class);
        }
        recording.enable(DhRenderTaskEvent.class).withoutThreshold();
    }

    /** Only the Minecraft render thread opens this scope, around the bridge's call into DH. */
    static boolean beginMaintenance() {
        var type = eventType;
        if (type == null || !type.isEnabled() || maintenanceThread != null) return false;
        maintenanceThread = Thread.currentThread();
        return true;
    }

    static void endMaintenance() {
        maintenanceThread = null;
    }

    public static void run(Runnable task) {
        Thread owner = maintenanceThread;
        if (owner == null || owner != Thread.currentThread() || !eventType.isEnabled()) {
            task.run();
            return;
        }

        var event = new DhRenderTaskEvent();
        event.begin();
        try {
            task.run();
        } finally {
            event.end();
            if (event.shouldCommit()) {
                var name = TaskNames.ACCESS.get(task.getClass());
                if (name.isPresent()) {
                    event.taskName = (String) name.get().get(task);
                    event.commit();
                }
            }
        }
    }

    private static final class TaskNames {
        private static final ClassValue<Optional<VarHandle>> ACCESS = new ClassValue<>() {
            @Override protected Optional<VarHandle> computeValue(Class<?> type) {
                try {
                    return Optional.of(MethodHandles.publicLookup().findVarHandle(type, "name", String.class));
                } catch (ReflectiveOperationException | LinkageError failure) {
                    LogUtils.getLogger().warn("VoxGlint could not bind the DH render task name", failure);
                    return Optional.empty();
                }
            }
        };
    }
}
