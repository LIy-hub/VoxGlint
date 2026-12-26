package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import com.sun.jna.Platform;
import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.InvalidPathException;
import java.nio.file.Path;
import java.nio.file.ClosedWatchServiceException;
import java.nio.file.StandardWatchEventKinds;
import java.nio.file.WatchService;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.TimeUnit;

final class RendererProcess {
    private static final Logger LOGGER = LogUtils.getLogger();
    static final Duration STARTUP_TIMEOUT = Duration.ofMinutes(3);
    private static final String DIRECTORY_PROPERTY = "minecraftue.renderer.directory";
    private static final int STATUS_DLL_NOT_FOUND = 0xC0000135;
    static final boolean OFFSCREEN = Boolean.getBoolean("minecraftue.offscreen");
    private static final String DEV_COMMAND = "VOXGLINT_DEV_RENDERER_COMMAND";

    enum StartupFailure { FAILED, MISSING_DLL, DISCONNECTED }

    private final List<String> devCommand = readDevelopmentCommand();
    private final Path executable = devCommand.isEmpty() ? findExecutable() : Path.of(devCommand.get(0));
    private volatile boolean closed;
    private volatile boolean startupFinished;
    private volatile WatchService startupWatcher;
    private volatile Process process;
    private volatile StartupFailure startupFailure;
    private volatile BridgeWire.ProtocolMismatch protocolMismatch;

    boolean enabled() {
        return executable != null;
    }

    static boolean installed() {
        return new RendererProcess().enabled();
    }

    long pid() {
        Process child = process;
        return child == null ? 0 : child.pid();
    }

    boolean stopped() {
        Process child = process;
        return startupFinished && (child == null || !child.isAlive());
    }

    String incompatibleProtocol() {
        BridgeWire.ProtocolMismatch failure = protocolMismatch;
        return failure != null ? failure.rendererProtocol : null;
    }

    void rejectProtocol(BridgeWire.ProtocolMismatch mismatch) {
        protocolMismatch = mismatch;
        startupFailure = StartupFailure.FAILED;
        LOGGER.warn("VoxGlint renderer is incompatible: {}", mismatch.getMessage());
    }

    void markDisconnected() {
        startupFailure = StartupFailure.DISCONNECTED;
    }

    StartupFailure startupFailure() {
        StartupFailure failure = startupFailure;
        Process child = process;
        if (failure == null && !closed && child != null && !child.isAlive()) {
            return exitFailure(child);
        }
        return failure;
    }

    boolean isRunning() {
        Process child = process;
        if (child == null || child.isAlive()) {
            return child != null;
        }
        return false;
    }

    int start() {
        Path directory = null;
        Path ready = null;
        try {
            directory = Files.createTempDirectory("minecraftue-");
            ready = directory.resolve("ports");
            try (WatchService watcher = directory.getFileSystem().newWatchService()) {
                startupWatcher = watcher;
                directory.register(watcher, StandardWatchEventKinds.ENTRY_CREATE, StandardWatchEventKinds.ENTRY_MODIFY);
                Process child = launch(ready);
                if (child == null) {
                    return 0;
                }
                Thread exitMonitor = BridgeThreads.startDaemon("VoxGlint renderer startup exit", () -> {
                    try {
                        child.waitFor();
                        closeWatcher(watcher);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                    }
                });
                try {
                    long deadline = System.nanoTime() + STARTUP_TIMEOUT.toNanos();
                    while (!closed && child.isAlive()) {
                        if (Files.isRegularFile(ready)) {
                            return BridgeWire.readRendererPort(Files.readString(ready), child.pid());
                        }
                        long remaining = deadline - System.nanoTime();
                        if (remaining <= 0) {
                            throw new IOException("Renderer did not start listening within " + STARTUP_TIMEOUT.toSeconds() + " seconds");
                        }
                        var key = watcher.poll(remaining, TimeUnit.NANOSECONDS);
                        if (key != null) {
                            key.pollEvents();
                            key.reset();
                        }
                    }
                } finally {
                    exitMonitor.interrupt();
                }
                if (!closed && !child.isAlive()) {
                    startupFailure = exitFailure(child);
                }
            } catch (ClosedWatchServiceException e) {
                Process child = process;
                if (!closed && child != null && !child.isAlive()) {
                    startupFailure = exitFailure(child);
                }
            }
        } catch (BridgeWire.ProtocolMismatch e) {
            if (!closed) {
                rejectProtocol(e);
                forceStop();
            }
        } catch (IOException | IllegalArgumentException e) {
            if (!closed) {
                startupFailure = StartupFailure.FAILED;
                LOGGER.warn("Minecraft UE Bridge could not start the packaged renderer at {}", executable, e);
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } finally {
            startupWatcher = null;
            startupFinished = true;
            if (directory != null) {
                try {
                    Files.deleteIfExists(ready);
                    Files.deleteIfExists(directory.resolve("ports.tmp"));
                    Files.deleteIfExists(directory);
                } catch (IOException e) {
                    LOGGER.debug("Could not remove renderer startup directory {}", directory, e);
                }
            }
        }
        return 0;
    }

    private synchronized Process launch(Path ready) throws IOException {
        if (closed) {
            return null;
        }
        List<String> command = devCommand.isEmpty()
                ? new ArrayList<>(List.of(executable.toString(), "MinecraftUEViewer", "-windowed",
                        "-NoSplash", "-NoLoadingScreen", "-NoCrashDialog"))
                : new ArrayList<>(devCommand);
        command.add("-BridgeWaitForMinecraft");
        command.add("-BridgeRuntimePresentation");
        Path instance = FabricLoader.getInstance().getGameDir().toRealPath();
        String quality = System.getProperty("minecraftue.quality");
        if (quality != null && !quality.isBlank()) {
            command.add("-BridgeQuality=" + quality);
        }
        String glassBudget = System.getProperty("minecraftue.glassRayShadowBudget");
        if (glassBudget != null) {
            int budget;
            try {
                budget = Integer.parseInt(glassBudget.strip());
            } catch (NumberFormatException invalid) {
                budget = -2;
            }
            if (budget >= -1) {
                command.add("-BridgeGlassLocalRayShadowBudget=" + budget);
            } else {
                LOGGER.warn("Ignoring minecraftue.glassRayShadowBudget={} (expected an integer >= -1)", glassBudget);
            }
        }
        BridgeSettings settings = BridgeSettings.read();
        if (settings.debugPanel() == BridgeSettings.Toggle.OFF) {
            command.add("-BridgeHideDebugPanel");
        }
        if (settings.disableRayTracing()) {
            command.add("-noraytracing");
            command.add("-ini:Engine:[/Script/Engine.RendererSettings]:r.RayTracing=0");
        }
        ProcessBuilder builder = new ProcessBuilder(command).directory(executable.getParent().toFile())
                .redirectErrorStream(true).redirectOutput(ProcessBuilder.Redirect.DISCARD);
        builder.environment().put("MCUE_ATLAS_CACHE_ROOT", instance.resolve(TerrainAtlasCache.DIRECTORY).toString());
        builder.environment().put("MCUE_QUALITY_FILE", instance.resolve(BridgeSettings.QUALITY_FILE).toString());
        builder.environment().put("MCUE_PARENT_PID", Long.toString(ProcessHandle.current().pid()));
        builder.environment().put("MCUE_READY_FILE", ready.toString());
        process = builder.start();
        LOGGER.info("Minecraft UE Bridge launched renderer PID {} from {}", process.pid(), executable);
        return process;
    }

    synchronized void cancelStartup() {
        closed = true;
        closeWatcher(startupWatcher);
    }

    synchronized void forceStop() {
        cancelStartup();
        Process child = process;
        if (child != null && child.isAlive()) {
            LOGGER.warn("VoxGlint renderer PID {} did not finish exiting; terminating it", child.pid());
            child.destroyForcibly();
        }
    }

    private static void closeWatcher(WatchService watcher) {
        if (watcher != null) {
            try {
                watcher.close();
            } catch (IOException e) {
                LOGGER.debug("Could not close renderer startup watcher", e);
            }
        }
    }

    private static StartupFailure exitFailure(Process child) {
        return child.exitValue() == STATUS_DLL_NOT_FOUND ? StartupFailure.MISSING_DLL : StartupFailure.FAILED;
    }

    static boolean installerAvailable() {
        return autostartEnabled() && Platform.is64Bit() && Platform.isIntel()
                && System.getProperty(DIRECTORY_PROPERTY) == null && compatibleRelease() != null;
    }

    private static RendererInstaller.Release compatibleRelease() {
        RendererInstaller.Release release = RendererInstaller.RELEASE;
        return release != null && release.protocol() == BridgeWire.VERSION ? release : null;
    }

    static boolean autostartEnabled() {
        return Platform.isWindows() && !OFFSCREEN
                && Boolean.parseBoolean(System.getProperty("minecraftue.renderer.autostart", "true"));
    }

    private static List<String> readDevelopmentCommand() {
        String config = System.getenv(DEV_COMMAND);
        if (config == null || !autostartEnabled()) {
            return List.of();
        }
        try {
            List<String> command = Files.readAllLines(Path.of(config));
            if (!command.isEmpty() && Files.isRegularFile(Path.of(command.get(0)))) {
                return List.copyOf(command);
            }
            LOGGER.warn("VoxGlint development renderer command is incomplete");
        } catch (IOException | InvalidPathException e) {
            LOGGER.warn("Could not read VoxGlint development renderer command", e);
        }
        return List.of();
    }

    private static Path findExecutable() {
        if (!autostartEnabled()) {
            return null;
        }
        String configured = System.getProperty(DIRECTORY_PROPERTY);
        try {
            Path instance = FabricLoader.getInstance().getGameDir().toAbsolutePath().normalize();
            if (configured == null) {
                Path installed = RendererInstaller.installedExecutable(instance, compatibleRelease());
                if (installed != null) {
                    return installed;
                }
                Path manual = instance.resolve(RendererInstaller.MANUAL_DIRECTORY);
                if (RendererInstaller.hasShippingLayout(manual)) {
                    return manual.resolve(RendererInstaller.EXECUTABLE);
                }
                LOGGER.info("Minecraft UE Bridge renderer is missing or incomplete at {}", manual);
            } else {
                Path candidate = instance.resolve(configured).resolve(RendererInstaller.EXECUTABLE).normalize();
                if (Files.isRegularFile(candidate)) {
                    return candidate;
                }
                LOGGER.info("Minecraft UE Bridge configured renderer missing at {}", candidate);
            }
        } catch (InvalidPathException e) {
            LOGGER.warn("Invalid Minecraft UE Bridge renderer directory: {}", configured, e);
        }
        return null;
    }
}
