package dev.minecraftue.bridge.translator;

public record TranslatorDiagnosticsSnapshot(String id, Status status, double emaMicros, double peakMicros,
                                            long totalErrors, int activeInstances, int activeLights,
                                            long backoffRemainingSec) {
    public enum Status { ACTIVE, INCOMPATIBLE, BACKOFF, DISABLED }
}
