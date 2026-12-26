package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.VertexConsumer;

final class TestVertices {
    static void quad(VertexConsumer out, float z) {
        // Exercise both the fixed-color and the per-vertex API, including packed light and overlay.
        out.defaultColor(0x12, 0x34, 0x56, 0xff);
        for (int i = 0; i < 4; i++) {
            if (i == 2) out.unsetDefaultColor();
            out.vertex(i == 1 || i == 2 ? 1 : 0, i >= 2 ? 1 : 0, z);
            if (i >= 2) out.color(0xff123456);
            out.uv(0.25f, 0.75f).overlayCoords(3 | (7 << 16)).uv2((6 << 4) | (9 << 20)).endVertex();
        }
    }
}
