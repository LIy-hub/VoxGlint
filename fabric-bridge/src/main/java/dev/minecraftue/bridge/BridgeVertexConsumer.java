package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.VertexConsumer;

/** Sink operations used by all encoders. Adapters can translate a different vertex lifecycle at this boundary. */
abstract class BridgeVertexConsumer implements VertexConsumer {
    public abstract VertexConsumer addVertex(float x, float y, float z);
    public abstract VertexConsumer setColor(int red, int green, int blue, int alpha);
    public abstract VertexConsumer setColor(int argb);
    public abstract VertexConsumer setUv(float u, float v);
    public abstract VertexConsumer setUv1(int u, int v);
    public abstract VertexConsumer setUv2(int block, int sky);
    public abstract VertexConsumer setNormal(float x, float y, float z);

    abstract void flushVertex();

    // Only the line sink uses width. UV3 is GPU-only and has no field in the shared mesh format.
    public VertexConsumer setLineWidth(float width) { return this; }
    public VertexConsumer setUv3(float u, float v) { return this; }
}
