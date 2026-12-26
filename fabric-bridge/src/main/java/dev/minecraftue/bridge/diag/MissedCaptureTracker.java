package dev.minecraftue.bridge.diag;

import java.util.Comparator;
import java.util.EnumMap;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

public final class MissedCaptureTracker {
    public enum Reason { UNREGISTERED_FEATURE, VERTEX_LIMIT, INSTANCE_LIMIT, OBJECT_LIMIT, TEXTURE_UNAVAILABLE,
        RENDER_EXCEPTION, MATERIAL_UNSUPPORTED, TRANSLATOR_CALLBACK_EXCEPTION, TRANSLATOR_CALLBACK_BACKOFF,
        TRANSLATOR_OUTPUT_BUDGET, TRANSLATOR_CAPABILITY_MISSING, TRANSLATOR_LIGHT_LIMIT, TRANSLATOR_NO_GEOMETRY,
        TRANSLATOR_RESOURCE_MISSING }
    public record Entry(Reason reason, String detail, long count) {}
    public record Report(int seconds, long total, long unlisted, Map<String, Long> totals, List<Entry> entries) {}

    public static final MissedCaptureTracker INSTANCE = new MissedCaptureTracker();
    public static boolean hooksEnabled;
    private static boolean recording;
    private static final int MAX_DETAILS = 256;
    private record Key(Reason reason, String detail) {}
    private final Map<Key, Long> details = new HashMap<>();
    private final Map<Reason, Long> totals = new EnumMap<>(Reason.class);
    private long unlisted;

    public static void setRecording(boolean enabled) {
        recording = enabled;
        refreshHooks();
    }

    static void refreshHooks() {
        hooksEnabled = recording || InspectProbe.INSTANCE.collectingTarget;
    }

    public static void note(Reason reason, Object detail, int count) {
        if (recording) INSTANCE.record(reason, detail, count);
        if (InspectProbe.INSTANCE.collectingTarget) {
            InspectProbe.INSTANCE.event("capture-loss", "reason", reason, "detail", String.valueOf(detail), "count", count);
        }
    }

    public void reset() {
        details.clear();
        totals.clear();
        unlisted = 0;
    }

    public void record(Reason reason, Object detail, int count) {
        if (count <= 0) return;
        totals.merge(reason, (long) count, Long::sum);
        String label = String.valueOf(detail);
        Key key = new Key(reason, label.substring(0, Math.min(label.length(), 240)));
        if (details.size() < MAX_DETAILS || details.containsKey(key)) details.merge(key, (long) count, Long::sum);
        else unlisted += count;
    }

    public Report report(int seconds) {
        Map<String, Long> byReason = new java.util.LinkedHashMap<>();
        totals.forEach((key, count) -> byReason.put(key.name(), count));
        List<Entry> entries = details.entrySet().stream()
                .map(e -> new Entry(e.getKey().reason, e.getKey().detail, e.getValue()))
                .sorted(Comparator.comparingLong(Entry::count).reversed()
                        .thenComparing(Entry::reason).thenComparing(Entry::detail)).toList();
        return new Report(seconds, totals.values().stream().mapToLong(Long::longValue).sum(), unlisted, byReason, entries);
    }
}
