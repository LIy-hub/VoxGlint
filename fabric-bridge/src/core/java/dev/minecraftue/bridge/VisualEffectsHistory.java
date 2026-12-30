package dev.minecraftue.bridge;

/** Client-thread visual snapshot publication state; never owns transport authority. */
final class VisualEffectsHistory<Entity> {
    private boolean hasSnapshot;
    private int frameTag;
    private int cameraEntityEpoch;
    private Entity lastCameraEntity;
    private int viewportGeneration;
    private float menuBlurRadius;

    void resetScene() {
        viewportGeneration = 0;
        menuBlurRadius = 0.0f;
        hasSnapshot = false;
        lastCameraEntity = null;
        // Preserve frameTag and cameraEntityEpoch across scene resets, matching baseline.
    }

    void beginFrame() { menuBlurRadius = 0.0f; }
    void clearSnapshot() { hasSnapshot = false; }
    void acceptSnapshot() { hasSnapshot = true; }
    boolean hasSnapshot() { return hasSnapshot; }
    int nextFrameTag() { return ++frameTag; }
    int cameraEntityEpoch() { return cameraEntityEpoch; }
    int viewportGeneration() { return viewportGeneration; }
    void setViewportGeneration(int value) { viewportGeneration = value; }

    void updateCameraEntity(Entity current) {
        if (current != lastCameraEntity) {
            lastCameraEntity = current;
            cameraEntityEpoch++;
        }
    }

    float updateMenuBlur(float blurRadius) {
        float clamped = Float.isFinite(blurRadius) ? BridgeMath.clamp(blurRadius, 0.0f, 10.0f) : 0.0f;
        menuBlurRadius = clamped;
        return clamped;
    }

    float captureMenuBlur(float blur) {
        if (blur >= 0) menuBlurRadius = blur;
        return BridgeMath.clamp(menuBlurRadius, 0.0f, 10.0f);
    }

    static boolean invalidLookDelta(float yawDeltaDeg, float pitchDeltaDeg) {
        return !Float.isFinite(yawDeltaDeg) || !Float.isFinite(pitchDeltaDeg)
                || Math.abs(yawDeltaDeg) > 5.0f || Math.abs(pitchDeltaDeg) > 5.0f;
    }
}
