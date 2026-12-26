package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.minecraft.client.multiplayer.ClientLevel;
import org.slf4j.Logger;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.concurrent.TimeUnit;

import static dev.minecraftue.bridge.ExternalLodProvider.Access.*;

/** Keeps DH's level and task lifecycle running when Minecraft only draws its GUI. */
public final class DhLodBackground {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final boolean AVAILABLE = ExternalLodHooks.installed(ExternalLodEncoder.DH);
    private static final long TASK_BUDGET_NS = 250_000;
    private static final long LEVEL_POLL_NS = TimeUnit.MILLISECONDS.toNanos(250);
    private static final long WARNING_INTERVAL_NS = TimeUnit.SECONDS.toNanos(5);
    private static long nextLevelPoll;
    private static long nextWarning;

    private DhLodBackground() {}

    /** Called on Minecraft's render thread while VoxGlint presents the world. */
    public static void update(ClientLevel currentLevel) {
        if (!AVAILABLE || currentLevel == null || RuntimeAccess.INSTANCE == null) return;
        var access = RuntimeAccess.INSTANCE;
        var sample = DhRenderMaintenanceEvent.start();
        try {
            Object tasks = (Object) access.tasks.invokeExact();
            boolean sampleTasks = sample != null && DhRenderTaskEvent.beginMaintenance();
            long tasksStarted = sample == null ? 0 : System.nanoTime();
            try {
                access.runTasks.invokeExact(tasks, TASK_BUDGET_NS);
            } finally {
                if (sample != null) sample.renderTasksNanos = System.nanoTime() - tasksStarted;
                if (sampleTasks) DhRenderTaskEvent.endMaintenance();
            }
            long now = System.nanoTime();
            if (nextLevelPoll != 0 && now - nextLevelPoll < 0) return;
            nextLevelPoll = now + LEVEL_POLL_NS;
            if (sample != null) sample.polledLevel = true;

            Object world = (Object) access.world.invokeExact();
            Object proxy = (Object) access.worldProxy.invokeExact();
            if (world == null || proxy == null) return;
            Object wrapped = (Object) access.clientLevel.invokeExact(proxy);
            if (wrapped == null || (Object) access.unwrap.invokeExact(wrapped) != currentLevel) return;
            // The upstream level initializer requests the server key for new dimensions and
            // refreshes the wrapper's last-access time for a level that has already loaded.
            access.loadLevel.invokeExact(world, wrapped);
        } catch (Exception | LinkageError failure) {
            warn(failure);
        } catch (Throwable failure) {
            if (failure instanceof Error error) throw error;
            warn(failure);
        } finally {
            if (sample != null) {
                sample.end();
                sample.commit();
            }
        }
    }

    private static void warn(Throwable failure) {
        long now = System.nanoTime();
        if (nextWarning != 0 && now - nextWarning < 0) return;
        nextWarning = now + WARNING_INTERVAL_NS;
        LOGGER.warn("VoxGlint could not advance the DH client lifecycle", failure);
    }

    private static final class RuntimeAccess {
        private static final String PACKAGE = "com.seibel.distanthorizons.";
        static final RuntimeAccess INSTANCE = open();
        final MethodHandle worldProxy, clientLevel, unwrap, world, loadLevel, tasks, runTasks;

        private RuntimeAccess() throws ReflectiveOperationException {
            var proxy = type(PACKAGE + "api.interfaces.world.IDhApiWorldProxy");
            var unsafe = type(PACKAGE + "api.interfaces.IDhApiUnsafeWrapper");
            var shared = type(PACKAGE + "core.api.internal.SharedApi");
            var clientWorld = type(PACKAGE + "core.world.IDhClientWorld");
            var levelWrapper = type(PACKAGE + "core.wrapperInterfaces.world.ILevelWrapper");
            var handler = type(PACKAGE + "core.render.RenderThreadTaskHandler");
            worldProxy = field(type(PACKAGE + "api.DhApi$Delayed"), "worldProxy", Object.class);
            clientLevel = virtual(proxy, "getSinglePlayerLevel", Object.class);
            unwrap = virtual(unsafe, "getWrappedMcObject", Object.class);
            world = method(shared, "tryGetDhClientWorld", Object.class, new Class<?>[0]);
            loadLevel = method(clientWorld, "getOrLoadClientLevel", Object.class,
                    new Class<?>[]{levelWrapper}, Object.class, Object.class)
                    .asType(MethodType.methodType(void.class, Object.class, Object.class));
            tasks = field(handler, "INSTANCE", Object.class);
            var boundedTasks = handler.getDeclaredMethod("runRenderThreadTasks", long.class);
            if (!boundedTasks.trySetAccessible()) throw new IllegalAccessException(boundedTasks.toString());
            runTasks = MethodHandles.lookup().unreflect(boundedTasks)
                    .asType(MethodType.methodType(void.class, Object.class, long.class));
        }

        private static RuntimeAccess open() {
            try {
                return new RuntimeAccess();
            } catch (ReflectiveOperationException | LinkageError failure) {
                LOGGER.warn("VoxGlint could not bind the DH client lifecycle", failure);
                return null;
            }
        }
    }
}
