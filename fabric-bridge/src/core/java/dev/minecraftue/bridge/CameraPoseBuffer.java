package dev.minecraftue.bridge;

import java.nio.ByteBuffer;

/** Reusable camera SHM slot encoder. Caller publishes before reusing it. */
final class CameraPoseBuffer {
    private final ByteBuffer pose;
    private final int viewportOffset;

    CameraPoseBuffer(int sampleBytes, int viewportGenerationOffset) {
        pose = ByteBuffer.allocate(sampleBytes);
        viewportOffset = viewportGenerationOffset;
    }

    void begin(int scene) { pose.clear().putInt(scene); }
    void position(double x, double y, double z) { pose.putDouble(x).putDouble(y).putDouble(z); }
    void forward(float x, float y, float z) { pose.putFloat(x).putFloat(y).putFloat(z); }
    void up(float x, float y, float z) { pose.putFloat(x).putFloat(y).putFloat(z); }
    void projection(float fov, float aspect) { pose.putFloat(fov).putFloat(aspect); }
    void appliedLookSerial(int serial) { pose.putInt(serial); }
    void playerView(int view, double x, double y, double z) {
        pose.put((byte) view).putDouble(x).putDouble(y).putDouble(z);
    }
    void appliedLookCapture(int capture) { pose.putInt(capture); }
    ByteBuffer finish(int movementFlags, int generation) {
        pose.put((byte) movementFlags);
        pose.putInt(viewportOffset, generation);
        return pose;
    }

    static boolean validProjection(float fov, float aspect) {
        return fov > 0.1f && fov < 179.0f && Float.isFinite(aspect) && aspect > 0;
    }

    static int checkViewportAspect(int generation, int width, int height, float aspect) {
        if (generation != 0) {
            float framebufferAspect = (float) width / height;
            if (!(Math.abs(aspect - framebufferAspect) <= framebufferAspect * 0.0001f)) {
                generation = 0;
            }
        }
        return generation;
    }
}
