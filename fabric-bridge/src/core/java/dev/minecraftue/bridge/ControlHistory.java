package dev.minecraftue.bridge;

import java.util.function.LongSupplier;

/**
 * Client-thread control and camera history. Independent of Minecraft, transport
 * and VFX snapshots; the caller supplies the existing authority decision.
 */
final class ControlHistory {
    private long tickCounter;
    private long lastTickTimeNs;
    private long overrideEpoch;
    private int teleportEpoch;
    private float mainHandEquip = 1.0f;
    private float offHandEquip = 1.0f;
    private boolean lastGameplayLook;
    private boolean hasEyeHeight;
    private float prevEyeHeight;
    private float currEyeHeight;
    private boolean hasEyePose;
    private double lastEyeX;
    private double lastEyeY;
    private double lastEyeZ;
    private float lastVerticalFov = 70.0f;
    private float lastAspectRatio = 16.0f / 9.0f;
    private boolean forceAuthoritativeLook;

    void resetView() {
        hasEyePose = false;
        hasEyeHeight = false;
        lastGameplayLook = false;
        forceAuthoritativeLook = false;
    }

    void noteTeleport() { teleportEpoch++; }
    void clearEyeHeight() { hasEyeHeight = false; }
    void bumpOverride() { overrideEpoch++; }

    void updateHandEquip(float mainHeight, float offHeight) {
        mainHandEquip = mainHeight;
        offHandEquip = offHeight;
    }

    void advanceTick(boolean advanceTick, boolean inWorld, boolean paused, LongSupplier now) {
        if (advanceTick && inWorld && !paused) {
            tickCounter++;
            lastTickTimeNs = now.getAsLong();
        }
    }

    void updateGameplayLook(boolean gameplayLook, boolean explicitOverride) {
        if (explicitOverride || (gameplayLook && !lastGameplayLook)) {
            overrideEpoch++;
        }
        lastGameplayLook = gameplayLook;
    }

    void updateEyeHeight(float eyeH, boolean advanceTick, boolean paused) {
        if (!hasEyeHeight) {
            prevEyeHeight = currEyeHeight = eyeH;
            hasEyeHeight = true;
        } else if (advanceTick && !paused) {
            prevEyeHeight = currEyeHeight;
            currEyeHeight += (eyeH - currEyeHeight) * 0.5f;
        }
    }

    void captureEyePose(double x, double y, double z, float verticalFov, float aspect) {
        lastEyeX = x;
        lastEyeY = y;
        lastEyeZ = z;
        lastVerticalFov = verticalFov;
        lastAspectRatio = aspect;
        hasEyePose = true;
    }

    boolean acceptsLook(boolean active, int sampleScene, int expectedScene, int captureId,
                        int expectedCapture, long acknowledgedOverride, float yaw, float pitch) {
        return active && sampleScene == expectedScene && captureId == expectedCapture
                && acknowledgedOverride == overrideEpoch && Float.isFinite(yaw) && Float.isFinite(pitch);
    }

    void forceAuthoritativeLook(boolean value) { forceAuthoritativeLook = value; }
    boolean isAuthoritativeLookForced() { return forceAuthoritativeLook; }

    long tickCounter() { return tickCounter; }
    long lastTickTimeNs() { return lastTickTimeNs; }
    long overrideEpoch() { return overrideEpoch; }
    int teleportEpoch() { return teleportEpoch; }
    float mainHandEquip() { return mainHandEquip; }
    float offHandEquip() { return offHandEquip; }
    boolean hasEyeHeight() { return hasEyeHeight; }
    float prevEyeHeight() { return prevEyeHeight; }
    float currEyeHeight() { return currEyeHeight; }
    boolean hasEyePose() { return hasEyePose; }
    double lastEyeX() { return lastEyeX; }
    double lastEyeY() { return lastEyeY; }
    double lastEyeZ() { return lastEyeZ; }
    float lastVerticalFov() { return lastVerticalFov; }
    float lastAspectRatio() { return lastAspectRatio; }
}
