package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.renderer.block.model.BakedQuad;

/** Retain per-corner ambient occlusion and packed light when a shared face is reversed. */
public final class QuadLighting {
    private float[] brightness;
    private float r, g, b, a;
    private int[] light;
    private int overlay;
    private boolean readColor;

    QuadLighting() {
        brightness = new float[4];
        light = new int[4];
    }

    public QuadLighting(float[] brightness, float r, float g, float b, float a, int[] light, int overlay, boolean readColor) {
        this.brightness = brightness;
        this.r = r;
        this.g = g;
        this.b = b;
        this.a = a;
        this.light = light;
        this.overlay = overlay;
        this.readColor = readColor;
    }

    int getColor(int vertex) {
        float scale = brightness[vertex] * 255;
        return (int) (a * 255) << 24 | (int) (r * scale) << 16 | (int) (g * scale) << 8 | (int) (b * scale);
    }

    void reverseFrom(QuadLighting source) {
        r = source.r;
        g = source.g;
        b = source.b;
        a = source.a;
        readColor = source.readColor;
        overlay = source.overlay;
        for (int i = 0; i < 4; i++) {
            brightness[i] = source.brightness[(4 - i) & 3];
            light[i] = source.light[(4 - i) & 3];
        }
    }

    public void capture(SectionCapture capture, VertexConsumer out, PoseStack.Pose pose, BakedQuad quad) {
        var layer = McQuads.layer(quad, capture.blockState());
        float x = pose.pose().m30(), y = pose.pose().m31(), z = pose.pose().m32();
        capture.putModelQuad(capture.modelParts(), (px, py, pz, face, lighting) -> {
            capture.selectLayer(layer, ((dev.minecraftue.bridge.mixin.BufferBuilderAccessor) out).minecraftUe$getVertexCount());
            PoseStack.Pose transform = pose;
            if (px != x || py != y || pz != z) {
                transform = McTerrain.copy(pose);
                transform.pose().translate(px - x, py - y, pz - z);
            }
            lighting.emit(out, transform, face);
        }, x, y, z, quad, this);
    }

    private void emit(VertexConsumer out, PoseStack.Pose pose, BakedQuad quad) {
        McTerrain.emit(out, pose, quad, brightness, r, g, b, a, light, overlay, readColor);
    }
}
