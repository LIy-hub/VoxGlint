package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.VertexConsumer;

final class TestVertices {
    static void quad(VertexConsumer out, float z) {
        for (int i = 0; i < 4; i++) {
            out.addVertex(i == 1 || i == 2 ? 1 : 0, i >= 2 ? 1 : 0, z)
                    .setColor(0xff123456).setUv(0.25f, 0.75f).setUv1(3, 7).setUv2(6 << 4, 9 << 4);
        }
    }
}
