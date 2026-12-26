package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.DefaultedVertexConsumer;
import com.mojang.blaze3d.vertex.VertexConsumer;

/** Route the 1.20.1 immediate API into the same wire sinks as the implicit-end vertex API. */
abstract class BridgeVertexConsumer extends DefaultedVertexConsumer {
    public abstract VertexConsumer addVertex(float x, float y, float z);
    public abstract VertexConsumer setColor(int red, int green, int blue, int alpha);
    public abstract VertexConsumer setColor(int argb);
    public abstract VertexConsumer setUv(float u, float v);
    public abstract VertexConsumer setUv1(int u, int v);
    public abstract VertexConsumer setUv2(int block, int sky);
    public abstract VertexConsumer setNormal(float x, float y, float z);
    public abstract VertexConsumer setLineWidth(float width);
    abstract void flushVertex();

    @Override public final VertexConsumer vertex(double x, double y, double z) {
        addVertex((float) x, (float) y, (float) z);
        if (defaultColorSet) setColor(defaultR, defaultG, defaultB, defaultA);
        return this;
    }

    @Override public final VertexConsumer color(int r, int g, int b, int a) { return setColor(r, g, b, a); }
    @Override public final VertexConsumer uv(float u, float v) { return setUv(u, v); }
    @Override public final VertexConsumer overlayCoords(int u, int v) { return setUv1(u, v); }
    @Override public final VertexConsumer uv2(int block, int sky) { return setUv2(block, sky); }
    @Override public final VertexConsumer normal(float x, float y, float z) { return setNormal(x, y, z); }
    @Override public final void endVertex() { flushVertex(); }
}
