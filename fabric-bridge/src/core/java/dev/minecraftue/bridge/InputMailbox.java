package dev.minecraftue.bridge;

import java.util.ArrayList;
import java.util.List;

/** Transfers ordered input events alongside coalesced relative mouse movement. */
final class InputMailbox {
    private static final long TIMEOUT_NS = 400_000_000L;
    private static final int MAX_PENDING_EVENTS = 512;

    private List<InputEvent> pendingEvents = new ArrayList<>();
    private int scene;
    private int capture;
    private double dx;
    private double dy;
    private int lookSerial;
    private long receivedAt;
    private boolean allowed = true;
    private int blockedCapture;

    synchronized void setAllowed(boolean allowed) {
        this.allowed = allowed;
        if (!allowed) {
            if (capture != 0) blockedCapture = capture;
            capture = 0;
            clearEvents();
        }
    }

    synchronized void changeScene(int nextScene) {
        scene = nextScene;
        capture = 0;
        receivedAt = 0;
        clearEvents();
    }

    synchronized boolean update(int inputScene, int nextCapture, float mouseX, float mouseY,
                                int nextLookSerial, List<InputEvent> events) {
        if (inputScene != scene) {
            return true;
        }
        if (!allowed) {
            if (nextCapture != 0 && (blockedCapture == 0 || nextCapture - blockedCapture > 0)) blockedCapture = nextCapture;
            return true;
        }
        // Sequence subtraction retains ordering across uint32 rollover. Zero is the release marker.
        if (nextCapture != 0 && blockedCapture != 0 && nextCapture - blockedCapture <= 0) {
            return true;
        }
        if (capture != nextCapture) {
            clearEvents();
        }
        if (pendingEvents.size() + events.size() > MAX_PENDING_EVENTS) {
            return false;
        }
        capture = nextCapture;
        receivedAt = System.nanoTime();
        pendingEvents.addAll(events);
        dx = limit(dx + mouseX);
        dy = limit(dy + mouseY);
        if (nextLookSerial != 0) {
            lookSerial = nextLookSerial;
        }
        return true;
    }

    synchronized Sample drain() {
        if (capture == 0) {
            return new Sample(scene, 0, false, 0, 0, 0, List.of());
        }
        if (System.nanoTime() - receivedAt > TIMEOUT_NS) {
            clearEvents();
            return new Sample(scene, capture, false, 0, 0, 0, List.of());
        }
        List<InputEvent> pending = pendingEvents.isEmpty() ? List.of() : pendingEvents;
        if (!pending.isEmpty()) {
            pendingEvents = new ArrayList<>();
        }
        Sample sample = new Sample(scene, capture, true, dx, dy, lookSerial, pending);
        clearEvents();
        return sample;
    }

    private static double limit(double value) {
        return Math.max(-BridgeWire.MAX_MOUSE_DELTA, Math.min(value, BridgeWire.MAX_MOUSE_DELTA));
    }

    private void clearEvents() {
        pendingEvents.clear();
        lookSerial = 0;
        dx = dy = 0;
    }

    record InputEvent(int action, int value, int flags) {}

    record Sample(int scene, int capture, boolean live,
                  double mouseX, double mouseY, int lookSerial, List<InputEvent> events) {}
}
