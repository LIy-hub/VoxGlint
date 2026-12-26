package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.MeshData;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.util.ARGB;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** One reusable view per layer. Positions and attributes are interleaved through 26.3. */
final class McSectionVertices {
    final ByteBuffer data;
    final int stride;
    private final int positionOffset, uvOffset, colorOffset, lightOffset;
    int position;

    McSectionVertices(MeshData mesh, ChunkSectionLayer layer) {
        data = mesh.vertexBuffer().order(ByteOrder.nativeOrder());
        var format = mesh.drawState().format();
        stride = format.getVertexSize();
        positionOffset = McLayers.position(mesh.drawState());
        uvOffset = McLayers.uv(mesh.drawState()) - positionOffset;
        colorOffset = McLayers.color(mesh.drawState()) - positionOffset;
        lightOffset = McLayers.light(mesh.drawState()) - positionOffset;
    }

    McSectionVertices select(int first) { position = first * stride + positionOffset; return this; }
    float x(int i) { return data.getFloat(position + i * stride); }
    float y(int i) { return data.getFloat(position + i * stride + 4); }
    float z(int i) { return data.getFloat(position + i * stride + 8); }
    float u(int i) { return data.getFloat(position + i * stride + uvOffset); }
    float v(int i) { return data.getFloat(position + i * stride + uvOffset + 4); }
    int color(int i) { return ARGB.fromABGR(data.getInt(position + i * stride + colorOffset)); }
    int block(int i) { return data.getShort(position + i * stride + lightOffset); }
    int sky(int i) { return data.getShort(position + i * stride + lightOffset + 2); }
}
