package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.MeshData;
import com.mojang.blaze3d.vertex.SectionBufferBuilder;
import net.minecraft.client.model.geom.builders.UVPair;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.util.ARGB;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** 26.4: instances in draw order, followed by a deduplicated baked quad table. */
final class McSectionVertices {
    final ByteBuffer data;
    final int stride;
    private final int instanceSize, bakedSize, tableStart, bakedCount;
    private int instance, tint;
    private float dx, dy, dz;
    int position;

    McSectionVertices(MeshData mesh, ChunkSectionLayer layer) {
        data = mesh.vertexBuffer().order(ByteOrder.nativeOrder());
        instanceSize = layer.vertexBufferFaceSize();
        bakedSize = layer.vertexBufferBakedFaceSize();
        stride = bakedSize / 4;
        tableStart = Math.multiplyExact(mesh.drawState().vertexCount() / 4, instanceSize);
        if (instanceSize != 32 || bakedSize != 128 || data.limit() < tableStart ||
                (data.limit() - tableStart) % bakedSize != 0) {
            throw new IllegalArgumentException("Unexpected section instance or baked quad layout");
        }
        bakedCount = (data.limit() - tableStart) / bakedSize;
    }

    McSectionVertices select(int first) {
        instance = first / 4 * instanceSize;
        int index = data.getInt(instance + 20);
        if (index < 0 || index >= bakedCount) {
            throw new IllegalArgumentException("Invalid baked quad index " + index + " of " + bakedCount);
        }
        position = tableStart + index * bakedSize;
        int packed = data.getInt(instance);
        dx = SectionBufferBuilder.unpackPositionChannel(packed);
        dy = SectionBufferBuilder.unpackPositionChannel(packed >>> 8);
        dz = SectionBufferBuilder.unpackPositionChannel(packed >>> 16);
        // RGB begins at byte 5. Byte 8 is the first brightness, not an alpha channel.
        tint = ARGB.fromABGR(data.getInt(instance + 5) | 0xff000000);
        return this;
    }

    float x(int i) { return dx + data.getFloat(position + i * stride); }
    float y(int i) { return dy + data.getFloat(position + i * stride + 4); }
    float z(int i) { return dz + data.getFloat(position + i * stride + 8); }
    float u(int i) { return UVPair.unpackU(data.getLong(position + i * stride + 12)); }
    float v(int i) { return UVPair.unpackV(data.getLong(position + i * stride + 12)); }
    int color(int i) { return ARGB.scaleRGB(tint, data.get(instance + 8 + i) & 255); }
    int block(int i) { return data.get(instance + 12 + i * 2) & 255; }
    int sky(int i) { return data.get(instance + 13 + i * 2) & 255; }
}
