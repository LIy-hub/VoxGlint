package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.renderer.GameRenderer;
import org.joml.Matrix4f;

public record LegacyFrame(LegacyCamera camera, boolean firstPerson, boolean hidden, float effectScale, int blur) {
    /** The version-specific LevelRenderer call supplies its view and clocks to the shared GameRenderer hooks. */
    public interface Renderer extends BridgeFrame {
        void minecraftUe$capture(Camera camera, GameRenderer renderer, Matrix4f view, McFrameTime delta);
    }
}
