package dev.minecraftue.bridge.diag;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.BridgeLatencyCapture;
import dev.minecraftue.bridge.BridgeThreads;
import dev.minecraftue.bridge.FarTerrainControls;
import dev.minecraftue.bridge.RenderModeController;
import dev.minecraftue.bridge.SessionPerf;
import dev.minecraftue.bridge.WorldBridge;
import dev.minecraftue.bridge.McClient;
import net.minecraft.client.Minecraft;
import net.minecraft.network.chat.Component;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.file.Path;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

public final class VoxGlintCommands {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final String HELP = "/voxglint help | native | far | farcache clear | status | inspect | missed [1..120] "
            + "| translators [retry <id>] | perf [2..60|session]";
    private static final ScheduledExecutorService WORKER = Executors.newSingleThreadScheduledExecutor(task ->
            BridgeThreads.daemon("VoxGlint diagnostics", task));
    private static boolean recording;
    private static long missedUntil;
    private static int missedSeconds;

    public enum Action { HELP, NATIVE, FAR, FARCACHE_CLEAR, STATUS, INSPECT, MISSED, TRANSLATORS, RETRY, PERF, PERF_SESSION, INVALID }
    public record Command(Action action, int seconds, String translatorId) {}

    private VoxGlintCommands() {}

    public static Command parse(String command) {
        String[] words = command.strip().split("\\s+");
        if (!words[0].equalsIgnoreCase("voxglint")) return null;
        if (words.length == 1) return new Command(Action.HELP, 0, null);
        Action action = switch (words[1].toLowerCase(Locale.ROOT)) {
            case "help" -> Action.HELP;
            case "native" -> Action.NATIVE;
            case "far" -> Action.FAR;
            case "farcache" -> words.length == 3 && words[2].equalsIgnoreCase("clear")
                    ? Action.FARCACHE_CLEAR : Action.INVALID;
            case "status" -> Action.STATUS;
            case "inspect" -> Action.INSPECT;
            case "missed" -> Action.MISSED;
            case "translators" -> words.length == 4 && words[2].equalsIgnoreCase("retry") ? Action.RETRY
                    : words.length == 2 ? Action.TRANSLATORS : Action.INVALID;
            case "perf" -> words.length == 3 && words[2].equalsIgnoreCase("session") ? Action.PERF_SESSION : Action.PERF;
            default -> Action.INVALID;
        };
        if (action == Action.FARCACHE_CLEAR || action == Action.RETRY || action == Action.PERF_SESSION) {
            return new Command(action, 0, action == Action.RETRY ? words[3] : null);
        }
        if (action == Action.MISSED || action == Action.PERF) {
            int minimum = action == Action.PERF ? 2 : 1;
            int maximum = action == Action.PERF ? 60 : 120;
            int seconds = 10;
            try {
                if (words.length == 3) seconds = Integer.parseInt(words[2]);
            } catch (NumberFormatException ignored) {
                seconds = 0;
            }
            if (words.length <= 3 && seconds >= minimum && seconds <= maximum) return new Command(action, seconds, null);
        } else if (words.length == 2) return new Command(action, 0, null);
        return new Command(Action.INVALID, 0, null);
    }

    public static boolean handle(String input) {
        Command command = parse(input);
        if (command == null) return false;
        Minecraft client = Minecraft.getInstance();
        if (client.isSameThread()) execute(client, command);
        else client.execute(() -> execute(client, command));
        return true;
    }

    private static void execute(Minecraft client, Command command) {
        var bridge = WorldBridge.INSTANCE;
        switch (command.action()) {
            case HELP, INVALID -> reply(client, HELP);
            case NATIVE -> {
                var mode = RenderModeController.INSTANCE;
                // A second click must never start the renderer or cancel an in-progress return.
                if (!mode.active() || mode.busy() || !mode.toggle()) {
                    reply(client, "No active VoxGlint window to switch back from.");
                }
            }
            case FAR -> FarTerrainControls.handleCommand("voxglint far");
            case FARCACHE_CLEAR -> {
                var player = client.player;
                bridge.clearFarCache().whenComplete((bytes, failure) -> client.execute(() -> {
                    if (player != null && player == client.player) {
                        reply(client, failure == null ? "Far cache cleared. Released " + bytes + " bytes."
                                : "Far cache clear failed. " + failure.getMessage());
                    }
                }));
            }
            case STATUS -> {
                var status = bridge.diagnosticsStatus(System.nanoTime() - TimeUnit.SECONDS.toNanos(5), System.nanoTime());
                reply(client, status.summary());
                var data = status.bridge();
                var presentation = (Map<?, ?>) data.get("presentation");
                reply(client, "Window " + presentation.get("phase") + " · " + presentation.get("reason")
                        + " · foreground " + presentation.get("foreground")
                        + (presentation.get("blockingReason") == null ? "" : " · " + presentation.get("blockingReason")));
                for (String category : new String[]{"dynamic", "externalLod",
                        "voxyIngest", "remoteCache", "integratedPreloader", "translators"}) {
                    reply(client, category + " " + JsonWriter.encode(data.get(category)));
                }
                write(client, "latest-status.json", data, "Window history and compatibility report");
            }
            case INSPECT -> reply(client, InspectProbe.INSTANCE.request()
                    ? "Inspect scheduled for the next frame. Keep the crosshair on the target."
                    : "An inspection is already pending.");
            case MISSED -> {
                if (missedUntil != 0) {
                    reply(client, "Missed capture tracking is already running.");
                    return;
                }
                missedSeconds = command.seconds;
                missedUntil = System.nanoTime() + TimeUnit.SECONDS.toNanos(missedSeconds);
                MissedCaptureTracker.INSTANCE.reset();
                MissedCaptureTracker.setRecording(true);
                reply(client, "Tracking missed captures for " + missedSeconds + "s.");
            }
            case RETRY, TRANSLATORS -> {
                if (command.action == Action.RETRY) {
                    reply(client, bridge.retryTranslator(command.translatorId)
                            ? "Backoff cleared for " + command.translatorId : "No active backoff for " + command.translatorId);
                }
                var report = bridge.diagnosticsTranslators();
                var claims = (Map<?, ?>) report.get("claimsByTranslator");
                for (var translator : bridge.translatorDiagnostics()) {
                    var declarations = (List<?>) claims.get(translator.id());
                    reply(client, JsonWriter.encode(translator) + " · claims " + declarations.size()
                            + " " + JsonWriter.encode(declarations.stream().limit(3).toList()));
                }
                reply(client, "Translator health " + JsonWriter.encode(report.get("claims")));
                write(client, "translators.json", report, "Translator report");
            }
            case PERF -> startPerf(client, command.seconds);
            case PERF_SESSION -> {
                String path = SessionPerf.reportPath();
                reply(client, path != null ? "VoxGlint P95 session report · " + path
                        : "Session perf capture is not active (set VOXGLINT_SESSION_DIR or launch via Start-Bridge).");
            }
        }
    }

    public static void poll(Minecraft client, long now) {
        if (missedUntil == 0 || now - missedUntil < 0) return;
        missedUntil = 0;
        MissedCaptureTracker.setRecording(false);
        var report = MissedCaptureTracker.INSTANCE.report(missedSeconds);
        write(client, "latest-missed.json", report, "Missed capture report (" + report.total() + " events)");
        report.entries().stream().limit(5).forEach(entry -> reply(client,
                entry.reason() + " × " + entry.count() + " · " + entry.detail()));
    }

    public static void finishInspect(Minecraft client, String stage) {
        Map<String, Object> report = InspectProbe.INSTANCE.finish(stage);
        if (report != null) write(client, "latest-inspect.json", report,
                "Inspect " + stage + " · " + JsonWriter.encode(report.get("target")));
    }

    private static void startPerf(Minecraft client, int seconds) {
        if (recording) {
            reply(client, "A performance capture is already running.");
            return;
        }
        recording = true;
        reply(client, "Starting " + seconds + "s performance capture.");
        WORKER.execute(() -> {
            try {
                var recorder = new JfrPerfRecorder();
                client.execute(() -> {
                    try {
                        beginPerfWindow(client, seconds, recorder);
                    } catch (RuntimeException | LinkageError failure) {
                        recorder.close();
                        perfError(client, failure);
                    }
                });
            } catch (Exception | LinkageError failure) {
                perfError(client, failure);
            }
        });
    }

    private static void beginPerfWindow(Minecraft client, int seconds, JfrPerfRecorder recorder) {
        long start = System.nanoTime();
        long end = start + TimeUnit.SECONDS.toNanos(seconds);
        var bridge = WorldBridge.INSTANCE;
        var ue = bridge.beginPerfCapture(seconds, end);
        WORKER.schedule(() -> {
            client.execute(bridge::finishPerfCapture);
            try {
                recorder.stop();
                client.execute(() -> collectPerf(client, recorder, start, end, ue));
            } catch (RuntimeException failure) {
                recorder.close();
                perfError(client, failure);
            }
        }, Math.max(0, end - System.nanoTime()), TimeUnit.NANOSECONDS);
    }

    private static void collectPerf(Minecraft client, JfrPerfRecorder recorder, long start, long end,
                                    CompletableFuture<Map<String, Object>> ue) {
        try {
            long now = System.nanoTime();
            var bridge = WorldBridge.INSTANCE;
            var status = bridge.diagnosticsStatus(now - TimeUnit.SECONDS.toNanos(5), now);
            var motion = bridge.diagnosticsMotion(start, end);
            var translators = bridge.diagnosticsTranslators();
            Path root = root(client).resolve("perf");
            ue.whenComplete((result, failure) -> WORKER.execute(() -> {
                try (recorder) {
                    if (failure != null) throw new IOException("UE diagnostics failed", failure);
                    var summary = JsonWriter.object("seconds", TimeUnit.NANOSECONDS.toSeconds(end - start),
                            "javaVersion", Runtime.version(), "status", status.bridge(),
                            "motion", motion, "translators", translators, "ue", result);
                    var zip = recorder.pack(root, MixinModAttributor.fabric(), Map.of(
                            "summary.json", summary, "status.json", status, "translators.json", translators,
                            "motion-smoothness.json", motion, "ue-summary.json", result,
                            "bridge-latency.json", BridgeLatencyCapture.result(result)));
                    client.execute(() -> {
                        recording = false;
                        reply(client, "Performance archive " + zip + " · UE " + result.get("state"));
                    });
                } catch (Exception | LinkageError error) {
                    perfError(client, error);
                }
            }));
        } catch (RuntimeException | LinkageError failure) {
            recorder.close();
            perfError(client, failure);
        }
    }

    private static Path root(Minecraft client) {
        return client.gameDirectory.toPath().resolve("voxglint");
    }

    private static void write(Minecraft client, String name, Object report, String message) {
        Path file = root(client).resolve(name);
        WORKER.execute(() -> {
            try {
                JsonWriter.write(file, report);
                client.execute(() -> reply(client, message + " · " + file));
            } catch (IOException | RuntimeException failure) {
                LOGGER.error("Could not write VoxGlint diagnostic " + file, failure);
                client.execute(() -> reply(client, "Could not write " + file + " · " + failure.getMessage()));
            }
        });
    }

    private static void perfError(Minecraft client, Throwable failure) {
        LOGGER.error("VoxGlint performance capture failed", failure);
        client.execute(() -> {
            recording = false;
            reply(client, "Performance capture failed · " + failure.getMessage());
        });
    }

    private static void reply(Minecraft client, String text) {
        if (!McClient.message(client, Component.literal("[VoxGlint] " + text))) LOGGER.info("[VoxGlint] {}", text);
    }
}
