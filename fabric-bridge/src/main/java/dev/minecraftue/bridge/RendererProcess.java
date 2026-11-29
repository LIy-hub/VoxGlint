package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import com.sun.jna.Platform;
import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.InvalidPathException;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.TimeUnit;

final class RendererProcess {
    private static final Logger LOGGER = LogUtils.getLogger();
    static final Duration STARTUP_TIMEOUT = Duration.ofMinutes(3);
    private static final Duration SHUTDOWN_TIMEOUT = Duration.ofSeconds(15);
    private static final String DIRECTORY_PROPERTY = "minecraftue.renderer.directory";
    private static final int STATUS_DLL_NOT_FOUND = 0xC0000135;
    static final boolean OFFSCREEN = Boolean.getBoolean("minecraftue.offscreen");
    static final RendererProcess INSTANCE = new RendererProcess();

    enum StartupFailure { FAILED, MISSING_DLL, DISCONNECTED }

    private final Path executable = findExecutable();
    private volatile boolean closed;
    private volatile Process process;
    private volatile boolean listening;
    private volatile StartupFailure startupFailure;
    private volatile BridgeWire.ProtocolMismatch protocolMismatch;

    boolean enabled() {
        return executable != null;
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

    boolean isListening() {
        return listening;
    }

    boolean isRunning() {
        Process child = process;
        if (child == null || child.isAlive()) {
            return child != null;
        }
        if (!closed) {
            LOGGER.info("Minecraft UE Bridge renderer PID {} exited with code {}", child.pid(), child.exitValue());
        }
        return false;
    }

    int start() {
        Path directory = null;
        Path ready = null;
        try {
            directory = Files.createTempDirectory("minecraftue-");
            ready = directory.resolve("ports");
            Process child = launch(ready);
            if (child == null) {
                return 0;
            }
            long deadline = System.nanoTime() + STARTUP_TIMEOUT.toNanos();
            while (!closed && child.isAlive() && System.nanoTime() - deadline < 0) {
                if (Files.isRegularFile(ready)) {
                    int port = BridgeWire.readRendererPort(Files.readString(ready), child.pid());
                    listening = true;
                    return port;
                }
                TimeUnit.MILLISECONDS.sleep(100);
            }
            if (!closed) {
                if (isRunning()) {
                    throw new IOException("Renderer did not start listening within " + STARTUP_TIMEOUT.toSeconds() + " seconds");
                }
                startupFailure = exitFailure(child);
            }
        } catch (BridgeWire.ProtocolMismatch e) {
            if (!closed) {
                rejectProtocol(e);
                close();
            }
        } catch (IOException | IllegalArgumentException e) {
            if (!closed) {
                startupFailure = StartupFailure.FAILED;
                LOGGER.warn("Minecraft UE Bridge could not start the packaged renderer at {}", executable, e);
                close();
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            close();
        } finally {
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
        List<String> command = new ArrayList<>(List.of(executable.toString(), "MinecraftUEViewer",
                "-windowed", "-NoSplash", "-NoLoadingScreen", "-NoCrashDialog"));
        if (BridgePresentation.REQUESTED) {
            command.add("-BridgeWaitForMinecraft");
        }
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
        int hudMaxFps = settings.hudMaxFps();
        if (hudMaxFps == 0) {
            hudMaxFps = BridgeSettings.hudLimit(Integer.getInteger("minecraftue.hudMaxFps", 0));
        }
        if (hudMaxFps > 0) {
            command.add("-BridgeHudMaxFps=" + hudMaxFps);
        }
        if (settings.debugPanel() == BridgeSettings.Toggle.OFF) {
            command.add("-BridgeHideDebugPanel");
        }
        if (settings.disableRayTracing()) {
            command.add("-noraytracing");
            command.add("-ini:Engine:[/Script/Engine.RendererSettings]:r.RayTracing=0");
        }
        ProcessBuilder builder = new ProcessBuilder(command)
                .directory(executable.getParent().toFile())
                .redirectOutput(ProcessBuilder.Redirect.DISCARD)
                .redirectError(ProcessBuilder.Redirect.DISCARD);
        builder.environment().put("MCUE_ATLAS_CACHE_ROOT", instance.resolve(TerrainAtlasCache.DIRECTORY).toString());
        builder.environment().put("MCUE_QUALITY_FILE", instance.resolve(BridgeSettings.QUALITY_FILE).toString());
        builder.environment().put("MCUE_PARENT_PID", Long.toString(ProcessHandle.current().pid()));
        builder.environment().put("MCUE_READY_FILE", ready.toString());
        Runtime.getRuntime().addShutdownHook(Thread.ofPlatform().unstarted(this::close));
        process = builder.start();
        LOGGER.info("Minecraft UE Bridge launched renderer PID {} from {}", process.pid(), executable);
        return process;
    }

    void close() {
        close(false);
    }

    synchronized void close(boolean waitForRenderer) {
        if (closed) {
            return;
        }
        startupFailure = startupFailure();
        closed = true;
        Process child = process;
        if (child == null || !child.isAlive()) {
            return;
        }
        if (waitForRenderer) {
            try {
                if (child.waitFor(SHUTDOWN_TIMEOUT.toMillis(), TimeUnit.MILLISECONDS)) {
                    return;
                }
                LOGGER.warn("VoxGlint renderer PID {} did not exit within {} seconds; stopping it",
                        child.pid(), SHUTDOWN_TIMEOUT.toSeconds());
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        child.destroy();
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

    private static boolean autostartEnabled() {
        return Platform.isWindows() && !OFFSCREEN
                && Boolean.parseBoolean(System.getProperty("minecraftue.renderer.autostart", "true"));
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
