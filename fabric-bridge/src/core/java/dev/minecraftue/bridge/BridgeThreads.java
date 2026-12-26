package dev.minecraftue.bridge;

/** Platform threads for bridge workers, including the Java 17 runtime. */
public final class BridgeThreads {
    private BridgeThreads() {}

    public static Thread daemon(String name, Runnable task) {
        Thread worker = new Thread(task, name);
        worker.setDaemon(true);
        return worker;
    }

    static Thread startDaemon(String name, Runnable task) {
        Thread worker = daemon(name, task);
        worker.start();
        return worker;
    }
}
