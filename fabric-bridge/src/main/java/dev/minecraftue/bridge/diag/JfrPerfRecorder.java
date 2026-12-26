package dev.minecraftue.bridge.diag;

import dev.minecraftue.bridge.DhRenderMaintenanceEvent;
import dev.minecraftue.bridge.DhRenderTaskEvent;
import dev.minecraftue.bridge.VoxyIngestTickEvent;
import jdk.jfr.Configuration;
import jdk.jfr.Recording;
import jdk.jfr.RecordingState;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.time.Duration;
import java.time.LocalDateTime;
import java.time.format.DateTimeFormatter;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

public final class JfrPerfRecorder implements AutoCloseable {
    private static final DateTimeFormatter NAME = DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss");
    private final Recording recording;
    private final LocalDateTime started = LocalDateTime.now();

    public JfrPerfRecorder() throws Exception {
        recording = new Recording(Configuration.getConfiguration("profile"));
        try {
            recording.setName("VoxGlint");
            recording.setMaxSize(256L * 1024 * 1024);
            recording.enable("jdk.ExecutionSample").withPeriod(Duration.ofMillis(10)).withStackTrace();
            recording.enable("jdk.NativeMethodSample").withPeriod(Duration.ofMillis(20)).withStackTrace();
            VoxyIngestTickEvent.enableIn(recording);
            DhRenderMaintenanceEvent.enableIn(recording);
            DhRenderTaskEvent.enableIn(recording);
            recording.start();
        } catch (RuntimeException | Error failure) {
            recording.close();
            throw failure;
        }
    }

    public void stop() {
        if (recording.getState() == RecordingState.RUNNING) recording.stop();
    }

    public Path pack(Path directory, MixinModAttributor attributor, Map<String, Object> files) throws IOException {
        stop();
        Path root = directory.toAbsolutePath();
        Files.createDirectories(root);
        Path raw = Files.createTempFile(root, ".voxglint-", ".jfr");
        Path zip = null;
        try {
            recording.dump(raw);
            attributor.read(raw);
            zip = Files.createTempFile(root, ".voxglint-", ".tmp");
            try (var out = new ZipOutputStream(Files.newOutputStream(zip))) {
                out.putNextEntry(new ZipEntry("recording.jfr"));
                Files.copy(raw, out);
                out.closeEntry();
                write(out, "mixin-attribution.json", attributor.report());
                for (var entry : files.entrySet()) write(out, entry.getKey(), entry.getValue());
            }
            Path target = root.resolve("voxglint-perf-" + NAME.format(started) + ".zip");
            if (Files.exists(target)) throw new IOException("A performance archive already exists: " + target);
            return Files.move(zip, target, StandardCopyOption.ATOMIC_MOVE);
        } finally {
            Files.deleteIfExists(raw);
            if (zip != null) Files.deleteIfExists(zip);
        }
    }

    private static void write(ZipOutputStream out, String name, Object value) throws IOException {
        out.putNextEntry(new ZipEntry(name));
        out.write(JsonWriter.encode(value).getBytes(StandardCharsets.UTF_8));
        out.closeEntry();
    }

    @Override
    public void close() {
        recording.close();
    }
}
