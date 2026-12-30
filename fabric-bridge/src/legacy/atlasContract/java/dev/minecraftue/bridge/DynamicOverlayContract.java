package dev.minecraftue.bridge;

import net.minecraft.SharedConstants;
import net.minecraft.client.renderer.RenderType;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.server.Bootstrap;

import static dev.minecraftue.bridge.BridgeWire.*;
import static dev.minecraftue.bridge.TestVertices.quad;

final class DynamicOverlayContract {
    public static void main(String[] args) {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        TextureReadbackRetryContract.main(args);
        ParticleLightingContract.verify();
        var capture = new DynamicMeshCapture(new DynamicTextureStream());
        capture.setDynamicRenderStates(true);
        capture.setDynamicSpecialMaterials(true);
        capture.remaining = capture.remainingFoil = 48;
        capture.glint = 205;
        var blocks = TextureAtlas.LOCATION_BLOCKS;
        quad(capture.getBuffer(RenderType.entityCutout(blocks)), 0.2f);
        quad(capture.getBuffer(RenderType.entityGlint()), 0.2f);
        quad(capture.getBuffer(RenderType.textPolygonOffset(blocks)), 0.4f);
        quad(capture.getBuffer(RenderType.eyes(blocks)), 0.6f);
        quad(capture.getBuffer(RenderType.waterMask()), 0.8f);
        var parts = capture.finishGeometry(capture.glint);
        check(parts.size() == 3, "depth mask must be discarded and glint merged");
        var first = parts.get(0);
        check(first.texture() == DYNAMIC_BLOCK_ATLAS && first.vertexCount() == 4 && first.topology() == 4,
                "block atlas quad");
        var raw = first.vertices();
        for (int i = 0; i < 4; i++) {
            int pos = i * DYNAMIC_VERTEX_BYTES;
            check(raw.getFloat(pos + 12) == 0.25f && raw.getFloat(pos + 16) == 0.75f, "texture coordinates");
            check(raw.getInt(pos + 20) == 0x123456ff, "RGBA byte order");
            check(raw.get(pos + 26) == 127, "face normal reconstructed");
            check((raw.get(pos + 27) & 255) == 0x96 && (raw.get(pos + 28) & 255) == 0x73, "light and overlay");
            check((raw.get(pos + 29) & 255) == 205, "matching glint");
        }
        check((parts.get(1).blend() & DYNAMIC_TEXT_SURFACE) != 0 && parts.get(1).vertices().getFloat(8) > 0.4f,
                "text offset and material");
        check((parts.get(2).blend() & BLEND_ALPHA) != 0 && (parts.get(2).blend() & DYNAMIC_NO_SHADOW) != 0,
                "glowing eye state");
        capture.clearGeometry();
        var particle = new DynamicMeshCapture(new DynamicTextureStream());
        particle.remaining = 8;
        particle.particleCapture = true;
        var sink = particle.createSink(blocks, BLEND_ALPHA, 4);
        quad(sink, 1);
        quad(sink, 3);
        var sorted = particle.finishGeometry(0).get(0).vertices();
        check(sorted.getFloat(8) == 3 && sorted.getFloat(4 * DYNAMIC_VERTEX_BYTES + 8) == 1,
                "translucent particles sorted back to front");
        System.out.println("Immediate layers, dynamic vertices, foil, overlays, light, normals and particles passed.");
    }

    private static void check(boolean ok, String message) {
        if (!ok) throw new AssertionError(message);
    }
}
