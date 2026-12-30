package dev.minecraftue.bridge;

import java.util.function.IntFunction;

/** Client-thread LOD request cache and accepted reliable near-state history. */
final class LodPublicationHistory<Settings, Request, Center> {
    record NearRange(int effective, int option, int server, int reasons) {}

    private Request advertisedRequest;
    private Settings requestSettings;
    private int requestNearOption;
    private Request cachedRequest;
    private NearRange advertisedNearRange;
    private Center advertisedNearCenter;
    private long nextNearHeartbeatNs;

    // The settings cache is identity-based; equal replacement instances rebuild.
    Request request(Settings settings, int nearOption, IntFunction<Request> build) {
        if (requestSettings != settings || requestNearOption != nearOption) {
            cachedRequest = build.apply(nearOption);
            requestSettings = settings;
            requestNearOption = nearOption;
        }
        return cachedRequest;
    }

    void resetAdvertised() {
        advertisedRequest = null;
        advertisedNearRange = null;
        // Preserve cached request, previous center and time, matching original reset.
    }

    boolean requestChanged(Request request) { return !request.equals(advertisedRequest); }
    void acceptedRequest(Request request) { advertisedRequest = request; }
    boolean rangeChanged(NearRange range) { return !range.equals(advertisedNearRange); }
    NearRange advertisedNearRange() { return advertisedNearRange; }

    boolean needsNearState(boolean requestChanged, boolean rangeChanged, Center center, long now) {
        return requestChanged || rangeChanged || !center.equals(advertisedNearCenter) || now >= nextNearHeartbeatNs;
    }

    // Only called after reliable acceptance and existing diagnostic side effects.
    void acceptedNearState(NearRange range, Center center, long now) {
        advertisedNearRange = range;
        advertisedNearCenter = center;
        nextNearHeartbeatNs = now + 1_000_000_000L;
    }
}
