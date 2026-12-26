package dev.minecraftue.bridge;

import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.stream.JsonToken;
import java.io.StringReader;
import dev.minecraftue.api.ApiRange;
import dev.minecraftue.api.VoxGlintRegistrar;
import dev.minecraftue.api.VoxGlintTranslator;
import dev.minecraftue.bridge.diag.JfrPerfRecorder;
import dev.minecraftue.bridge.diag.JsonWriter;
import dev.minecraftue.bridge.diag.MissedCaptureTracker;
import dev.minecraftue.bridge.diag.MixinModAttributor;
import dev.minecraftue.bridge.diag.MotionSmoothnessProbe;
import dev.minecraftue.bridge.diag.StatusSnapshot;
import dev.minecraftue.bridge.diag.VoxGlintCommands;
import dev.minecraftue.bridge.translator.TranslatorHost;
import jdk.jfr.consumer.RecordingFile;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipFile;

import static dev.minecraftue.bridge.diag.MissedCaptureTracker.Reason.*;
import static dev.minecraftue.bridge.diag.VoxGlintCommands.Action.*;

public final class DiagnosticsContract {
    private static volatile long workload;

    public static void main(String[] args) throws Exception {
        commands();
        attribution();
        motion();
        missed();
        claims();
        BridgeLatencyContract.run();
        recording(Files.createDirectories(Path.of(args[0])));
        if (args.length == 2 && args[1].equals("wire")) wire();
        System.out.println("Diagnostics contract passed on JDK " + Runtime.version());
    }

    private static void commands() {
        var cases = Map.of("voxglint", HELP, "voxglint help", HELP, "voxglint status", STATUS,
                "voxglint native", NATIVE,
                "voxglint inspect", INSPECT, "voxglint missed 5", MISSED, "voxglint translators retry foo", RETRY,
                "voxglint perf 3", PERF, "voxglint far", FAR, "voxglint farcache clear", FARCACHE_CLEAR);
        cases.forEach((text, action) -> check(VoxGlintCommands.parse(text).action() == action, text));
        check(VoxGlintCommands.parse("say voxglint") == null && VoxGlintCommands.parse("voxglinted") == null, "foreign commands pass");
        check(VoxGlintCommands.parse("voxglint foo").action() == INVALID, "unknown subcommand is local");
        check(VoxGlintCommands.parse("   VOXGLINT   perf 3 ").seconds() == 3, "space and case");
        check(VoxGlintCommands.parse("voxglint missed").seconds() == 10, "default sampling window");
        check(VoxGlintCommands.parse("voxglint translators retry foo").translatorId().equals("foo"), "translator ID");
        for (String text : List.of("perf 1", "perf 61", "missed 0", "missed 121", "missed x", "status extra", "native extra", "translators retry")) {
            check(VoxGlintCommands.parse("voxglint " + text).action() == INVALID, text);
        }
    }

    private static void attribution() {
        Path source = Path.of("library.jar").toAbsolutePath();
        var tracker = new MixinModAttributor(Set.of("create", "sodium"), Map.of("example.feature", "feature"),
                Map.of(source, "library"), null);
        var create = new MixinModAttributor.Frame("net.minecraft.Renderer", "handler$zza000$create$onRender", "()V", null);
        var sodium = new MixinModAttributor.Frame("net.minecraft.Renderer", "wrapOperation$zbc123$sodium$draw", "()V", null);
        var own = new MixinModAttributor.Frame("net.minecraft.Renderer", "minecraftUe$beginFrame", "()V", null);
        var pkg = new MixinModAttributor.Frame("example.feature.Model", "build", "()V", null);
        var jar = new MixinModAttributor.Frame("shadow.Renderer", "build", "()V", source);
        check(tracker.attribute(create).mod().equals("create"), "Fabric Mixin");
        check(tracker.attribute(sodium).mod().equals("sodium"), "MixinExtras");
        check(tracker.attribute(own).mod().equals("minecraft_ue_bridge"), "bridge Mixin");
        check(tracker.attribute(pkg).mod().equals("feature"), "package");
        check(tracker.attribute(jar).mod().equals("library"), "code source");
        tracker.addSample(List.of(create, sodium, create, jar));
        tracker.addSample(List.of(pkg, create, own, sodium));
        var report = tracker.report();
        var createCount = report.mods().stream().filter(mod -> mod.mod().equals("create")).findFirst().orElseThrow();
        var sodiumCount = report.mods().stream().filter(mod -> mod.mod().equals("sodium")).findFirst().orElseThrow();
        check(report.samples() == 2 && createCount.exclusive() == 1 && createCount.inclusive() == 2, "mod samples");
        check(sodiumCount.exclusive() == 0 && sodiumCount.inclusive() == 2, "inclusive-only sample");
        check(createCount.topMethods().get(0).inclusive() == 2, "recursive stack deduplicated");
    }

    private static void motion() {
        var smooth = wave(new double[]{1, 1, 1, 1, 1, 1});
        near(smooth.linearCvPercent(), 0, "steady linear CV");
        near(smooth.angularCvPercent(), 0, "steady angular CV");
        check(smooth.reversals() == 0, "steady motion");
        near(wave(new double[]{1, 3, 1, 3, 1, 3}).linearCvPercent(), 50 * Math.sqrt(6.0 / 5), "periodic speed CV");
        var stutter = wave(new double[]{1, 0, 1, 0, 1, 0});
        check(stutter.linearSamples() == 5 && stutter.linearStutterFrames() == 2
                && stutter.angularStutterFrames() == 2, "short repeated poses count, trailing rest does not");
        check(stutter.linearCvPercent() >= 90 && stutter.linearCvPercent() <= 110, "alternating stutter CV");
        var resting = wave(new double[]{1, 1, 1, 0, 0, 0, 0, 1, 1, 1});
        check(resting.linearSamples() == 6 && resting.linearStutterFrames() == 0, "true stop divides steady segments");
        near(resting.linearCvPercent(), 0, "true stop CV");
        for (double[] steps : List.of(new double[]{1, 1, -1, 1, 1}, new double[]{1, 1, -1, -1, 1, 1})) {
            check(wave(steps).reversals() == 1, "one short backward run");
        }
        check(wave(new double[]{1, 1, -1, -1, -1, -1, -1}).reversals() == 0, "intentional turn");
        var cuts = new MotionSmoothnessProbe();
        double[] positions = {0, 1, 2, 900, 907, 914, 4000, 120, 122, 124};
        for (int i = 0; i < positions.length; i++) {
            sample(cuts, i, i < 3 ? 0 : 1, i == 6, positions[i], i * .01);
        }
        var split = cuts.summarize(0, Long.MAX_VALUE);
        near(split.linearCvPercent(), 0, "epoch and pauses split speeds");
        check(split.linearSamples() == 6 && split.reversals() == 0, "epoch and pause intervals skipped");
        near(split.frameSetup().p50Ms(), 5.0, "phase p50");
        near(split.extraction().p95Ms(), 2.0, "phase p95");
        near(split.dynamicCapture().p99Ms(), 3.0, "phase p99");
        near(split.renderAndPresent().maxMs(), 4.0, "phase max");
        for (int i = 10; i < 4100; i++) sample(cuts, i, 2, false, i, i * .01);
        var ring = cuts.summarize(0, Long.MAX_VALUE);
        check(ring.frames() == 4096 && ring.truncated(), "ring overwrites the requested start");
        near(ring.coveredSeconds(), 4095 * .016, "retained ring span");
        var window = cuts.summarize(10 * 16_000_000L, 20 * 16_000_000L);
        check(window.frames() == 11 && !window.truncated(), "bounded window fits the filled ring");
        near(window.coveredSeconds(), .16, "requested window span");
        var emptyWindow = cuts.summarize(0, 1);
        check(emptyWindow.truncated() && emptyWindow.frames() == 0, "window fully overwritten");
        near(emptyWindow.coveredSeconds(), 0, "empty window span");
    }

    private static MotionSmoothnessProbe.Summary wave(double[] steps) {
        var probe = new MotionSmoothnessProbe();
        double x = 0;
        sample(probe, 0, 0, false, x, 0);
        for (int i = 0; i < steps.length; i++) {
            x += steps[i];
            sample(probe, i+1, 0, false, x, x * .01);
        }
        return probe.summarize(0, Long.MAX_VALUE);
    }

    private static void sample(MotionSmoothnessProbe probe, int i, long epoch, boolean paused, double x, double angle) {
        probe.sample(i * 16_000_000L, epoch, paused, x, 0, 0, Math.sin(angle), 0, Math.cos(angle),
                (i + 1L) * 1_000_000, 2_000_000, 3_000_000, 4_000_000);
    }

    private static void missed() {
        var missed = new MissedCaptureTracker();
        missed.record(VERTEX_LIMIT, "mesh", 30);
        missed.record(VERTEX_LIMIT, "mesh", 40);
        missed.record(INSTANCE_LIMIT, "mesh", 2);
        for (int i = 0; i < 300; i++) missed.record(UNREGISTERED_FEATURE, "feature " + i, 1);
        var report = missed.report(5);
        check(report.total() == 372 && report.entries().get(0).count() == 70
                && report.entries().size() == 256 && report.unlisted() == 46, "bounded detail, complete totals");
        String special = "quote\"\\\n\t\r\b\f\u0001😎";
        check(readStrict(JsonWriter.encode(special), String.class).equals(special), "Unicode and control characters");
        Path path = Path.of("Saved", "VoxGlint", "Perf").toAbsolutePath();
        check(readStrict(JsonWriter.encode(path), String.class).equals(path.toString()), "path as a JSON string");
    }

    private static void claims() {
        var host = new TranslatorHost(System::nanoTime);
        host.registerForTest(new VoxGlintTranslator() {
            public String id() { return "diagnostics-test"; }
            public ApiRange supportedApi() { return ApiRange.exact(1); }
            public void register(VoxGlintRegistrar registrar) {
                registrar.claimEntity("minecraft:pig", 10, (context, output) -> {});
            }
        });
        var claims = StatusSnapshot.claims(host);
        check(JsonWriter.encode(claims).contains("\"type\":\"minecraft:pig\""), "claim inventory from the host");
    }

    private static void wire() throws Exception {
        var transport = new LocalTransport(null);
        try {
            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(20);
            var peer = transport.current();
            while (peer == null && System.nanoTime() < deadline) {
                Thread.sleep(20);
                peer = transport.current();
            }
            check(peer != null, "live UE protocol handshake on port " + BridgeWire.PORT);
            long capabilities = 0;
            for (int bit = 0; bit < 28; bit++) if (peer.controlShm.supports(1L << bit)) capabilities |= 1L << bit;
            check(capabilities == 0x0fff_ffffL, "all 28 live capabilities: 0x" + Long.toHexString(capabilities));
            check(peer.sendControl(BridgeWire.perfCaptureControl(1234, 1, 1, 60)), "send Msg 54 to UE");
            deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10);
            BridgeWire.PerfCaptureResult result;
            while ((result = peer.pollPerfCaptureResult()) == null && System.nanoTime() < deadline) Thread.sleep(20);
            check(result != null && result.requestId() == 1234 && result.status() == 0 && result.capturedFrames() == 60,
                    "successful Msg 55 from UE: " + result);
            Path output = Path.of(result.path());
            check(output.isAbsolute(), "UE result directory is absolute");
            for (String name : List.of("frames.csv", "settings.txt", "summary.json", "status.txt")) {
                check(Files.size(output.resolve(name)) > 0, "UE wire artifact " + name);
            }
            if (result.mode() == 2) check(Files.size(output.resolve("timing.utrace")) > 0, "UE wire trace artifact");
            System.out.println("Live UE PerfCapture Msg 54/55 passed with 0x" + Long.toHexString(capabilities) + " · " + output);
        } finally {
            transport.close();
        }
    }

    private static void recording(Path root) throws Exception {
        int targetJava = Integer.getInteger("voxglint.contract.java", -1);
        check(Runtime.version().feature() == targetJava, "contract runs on target JDK " + targetJava);
        Path directory = Files.createTempDirectory(root, "recording-");
        Path zip;
        var attribution = new MixinModAttributor(Set.of(), Map.of("dev.minecraftue", "minecraft_ue_bridge"), Map.of(), null);
        check(VoxyIngestTickEvent.start(12) == null, "Voxy ingest events are inactive outside perf recording");
        check(DhRenderMaintenanceEvent.start() == null, "DH render maintenance is inactive outside perf recording");
        try (var recording = new JfrPerfRecorder()) {
            var dh = DhRenderMaintenanceEvent.start();
            check(dh != null, "perf recording enables DH render maintenance events");
            long tasksStarted = System.nanoTime();
            for (int i = 0; i < 1024; i++) Thread.onSpinWait();
            dh.renderTasksNanos = System.nanoTime() - tasksStarted;
            dh.polledLevel = true;
            for (int i = 0; i < 1024; i++) Thread.onSpinWait();
            dh.end();
            dh.commit();
            var ingest = VoxyIngestTickEvent.start(12);
            check(ingest != null, "perf recording enables Voxy ingest events");
            ingest.worldInitialized = true;
            ingest.nativeJobs = 3;
            ingest.enter(VoxyIngestTickEvent.Phase.SNAPSHOT);
            for (int i = 0; i < 1024; i++) Thread.onSpinWait();
            ingest.copiedSections = 1;
            ingest.enter(VoxyIngestTickEvent.Phase.ENQUEUE);
            for (int i = 0; i < 1024; i++) Thread.onSpinWait();
            ingest.submittedSections = 1;
            ingest.finish();
            long start = System.nanoTime();
            do {
                long x = workload;
                for (int i = 0; i < 10_000; i++) x = Long.rotateLeft(x ^ i, 11);
                workload = x;
            } while (System.nanoTime() - start < 1_000_000_000L);
            zip = recording.pack(directory, attribution, Map.of(
                    "summary.json", Map.of("seconds", 1), "motion-smoothness.json", wave(new double[]{1, 1, 1}),
                    "status.json", Map.of("text", "quote\"\n"), "translators.json", List.of(), "ue-summary.json", Map.of("state", "unsupported")));
        }
        check(VoxyIngestTickEvent.start(12) == null, "stopping perf recording disables Voxy ingest events");
        check(DhRenderMaintenanceEvent.start() == null, "stopping perf recording disables DH render maintenance events");
        Path unpacked = directory.resolve("verified.jfr");
        try (var archive = new ZipFile(zip.toFile())) {
            for (String name : List.of("summary.json", "mixin-attribution.json", "motion-smoothness.json",
                    "status.json", "translators.json", "ue-summary.json")) {
                check(archive.getEntry(name) != null, name);
                try (var input = archive.getInputStream(archive.getEntry(name))) {
                    var json = readStrict(new String(input.readAllBytes(), StandardCharsets.UTF_8), JsonElement.class);
                    check(json != null && !json.isJsonNull(), "valid JSON " + name);
                }
            }
            try (var input = archive.getInputStream(archive.getEntry("recording.jfr"))) {
                Files.copy(input, unpacked);
            }
        }
        try (var file = new RecordingFile(unpacked)) {
            boolean found = false;
            boolean foundDh = false;
            while (file.hasMoreEvents()) {
                var event = file.readEvent();
                if (event.getEventType().getName().equals("voxglint.DhRenderMaintenance")) {
                    var tasks = event.getDuration("renderTasksNanos");
                    check(event.getBoolean("polledLevel") && !tasks.isZero() && event.getDuration().compareTo(tasks) >= 0,
                            "DH maintenance event contains render-task and total durations");
                    foundDh = true;
                }
                if (!event.getEventType().getName().equals("voxglint.VoxyIngestTick")) continue;
                check(event.getInt("scene") == 12 && event.getBoolean("worldInitialized")
                        && event.getInt("nativeJobs") == 3, "Voxy ingest JFR world attribution");
                check(event.getInt("copiedSections") == 1 && event.getInt("submittedSections") == 1,
                        "Voxy ingest JFR throughput counts");
                check(!event.getDuration("snapshotNanos").isZero() && !event.getDuration("enqueueNanos").isZero()
                        && !event.getDuration().isZero(), "Voxy ingest JFR phase durations");
                check(event.hasField("cpuNanos") && event.hasField("allocatedBytes"), "Voxy ingest JFR thread counters");
                found = true;
            }
            check(found, "Voxy ingest event in the performance archive");
            check(foundDh, "DH maintenance event in the performance archive");
        }
        check(attribution.report().samples() > 0, "real JFR execution samples attributed");
    }

    // Gson 2.10 (Minecraft 1.21.1) has no Strictness enum. Do not enable Gson.fromJson's legacy leniency.
    private static <T> T readStrict(String json, Class<T> type) {
        var gson = new GsonBuilder().create();
        try (var reader = gson.newJsonReader(new StringReader(json))) {
            reader.setLenient(false);
            T value = gson.getAdapter(type).read(reader);
            check(reader.peek() == JsonToken.END_DOCUMENT, "Trailing JSON");
            return value;
        } catch (java.io.IOException e) {
            throw new AssertionError("Invalid JSON", e);
        }
    }

    private static void near(double actual, double expected, String label) {
        check(Math.abs(actual - expected) < 1e-6, label + " expected " + expected + ", got " + actual);
    }

    private static void check(boolean value, String label) {
        if (!value) throw new AssertionError(label);
    }
}
