package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.state.GameRenderState;
import net.minecraft.util.Mth;
import org.joml.Quaternionf;
import org.joml.Vector3f;

import java.util.function.Consumer;

/** Apply view bob once, in the negotiated space. Both extraction APIs publish the same frame. */
public final class FramePublisher {
    private final PoseStack bob = new PoseStack();
    private final Vector3f translation = new Vector3f();
    private final Quaternionf rotation = new Quaternionf();
    private final Vector3f scale = new Vector3f();

    /** Rotation relative to the player's look, in the protocol's local -Z forward, +Y up basis. */
    static void cameraRotationDelta(Camera camera, float yaw, float pitch, Quaternionf out) {
        out.rotationYXZ((float) Math.PI - yaw * Mth.DEG_TO_RAD, -pitch * Mth.DEG_TO_RAD, 0.0f).conjugate();
        McView.mulCameraRotation(out, camera).normalize();
    }

    public void publish(Minecraft client, GameRenderer renderer, GameRenderState state, McFrameTime delta,
                        Consumer<PoseStack> effects) {
        var bridge = WorldBridge.INSTANCE;
        boolean rigid = bridge.supportsCameraBobRigid();
        if (rigid) {
            bob.pushPose();
            try {
                effects.accept(bob);
                var matrix = bob.last().pose();
                matrix.getTranslation(translation);
                matrix.getUnnormalizedRotation(rotation).normalize();
                matrix.getScale(scale);
            } finally {
                bob.popPose();
            }
        }
        boolean authoritative = bridge.publishVisualEffects(client, renderer, state, delta, rigid,
                translation, rotation, rigid ? scale.x : 1.0f);
        bridge.captureDynamic(client, McView.main(renderer), state, delta, rigid ? pose -> {} : effects, authoritative);
    }
}
