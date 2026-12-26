package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.blaze3d.vertex.ByteBufferBuilder;
import com.mojang.blaze3d.vertex.QuadInstance;
import com.mojang.blaze3d.vertex.SectionBufferBuilder;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import net.minecraft.SharedConstants;
import net.minecraft.client.model.geom.builders.UVPair;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.Direction;
import net.minecraft.resources.Identifier;
import net.minecraft.server.Bootstrap;
import net.minecraft.util.ARGB;
import org.joml.Vector3f;

import java.nio.ByteOrder;

/** Round-trip the client builder, including sorted indices that reuse the same baked face. */
final class SectionLayoutContract {
    public static void main(String[] args) {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        var layer = ChunkSectionLayer.TRANSLUCENT;
        var pixels = new SpriteContents(Identifier.withDefaultNamespace("block/stone"), new FrameSize(1, 1),
                new NativeImage(1, 1, true));
        try (var sprite = new TextureAtlasSprite(TextureAtlas.LOCATION_BLOCKS, pixels, 16, 16, 0, 0, 0) {};
             var vertexBuffer = new ByteBufferBuilder(1024);
             var indexBuffer = new ByteBufferBuilder(64)) {
            var face = new BakedQuad(new Vector3f(0, 0, 0), new Vector3f(0, 1, 0),
                    new Vector3f(1, 1, 0), new Vector3f(1, 0, 0),
                    UVPair.pack(.25f, .75f), UVPair.pack(.25f, 0), UVPair.pack(.5f, 0), UVPair.pack(.5f, .75f),
                    Direction.NORTH, McFixtures.material(sprite, layer, 0));
            var attributed = new QuadInstance();
            attributed.setColor(0xff3589ca);
            for (int i = 0; i < 4; i++) {
                attributed.setBrightness(i, (short) (255 - 43 * i));
                attributed.setLightCoords(i, (3 + i) << 4 | (12 - i) << 20);
            }
            var builder = new SectionBufferBuilder(vertexBuffer, PrimitiveTopology.QUADS, layer);
            builder.addQuad(1, 2, 3, face, attributed);
            builder.addFluidQuad(4, 5, 6, face, 0xff7bb52c, 137, 0x00a000b0);
            try (var mesh = builder.build()) {
                check(mesh != null && mesh.drawState().vertexCount() == 8, "two quads");
                check(mesh.vertexBuffer().remaining() == 2 * layer.vertexBufferFaceSize()
                        + layer.vertexBufferBakedFaceSize(), "shared baked face");
                mesh.sortQuads(indexBuffer, centers -> new int[]{1, 0}, layer);
                var indices = mesh.indexBuffer().order(ByteOrder.nativeOrder());
                int first = Short.toUnsignedInt(indices.getShort(0));
                check(first == 4, "reordered fluid");
                var view = new McSectionVertices(mesh, layer);
                view.select(first);
                check(view.x(2) == 5 && view.y(2) == 6 && view.z(2) == 6, "fluid position");
                check(view.color(0) == ARGB.scaleRGB(0xff7bb52c, 137), "fluid tint");
                check(view.block(3) == 0xb0 && view.sky(3) == 0xa0, "fluid light");
                view.select(Short.toUnsignedInt(indices.getShort(12)));
                check(view.x(0) == 1 && view.y(0) == 2 && view.z(0) == 3, "block position");
                check(view.u(0) == .25f && view.v(0) == .75f && view.u(2) == .5f && view.v(2) == 0, "UV");
                for (int i = 0; i < 4; i++) {
                    check(view.color(i) == ARGB.scaleRGB(0xff3589ca, 255 - 43 * i), "corner tint " + i);
                    check(view.block(i) == (3 + i) * 16 && view.sky(i) == (12 - i) * 16, "corner light " + i);
                }
                var capture = SectionCapture.begin(java.util.Map.of());
                try {
                    capture.water().useRegion(net.minecraft.world.level.EmptyBlockGetter.INSTANCE);
                    var encoded = SectionMeshEncoder.encode(net.minecraft.core.SectionPos.of(0, 0, 0),
                            java.util.Map.of(layer, mesh), capture);
                    int offset = 5 + BridgeWire.SECTION_HEADER_BYTES;
                    check(encoded.getFloat(offset + 1) == 4 && encoded.getFloat(offset + 5) == 5
                            && encoded.getFloat(offset + 9) == 6, "first sorted position in UE frame");
                    check(encoded.getFloat(offset + 13) == .25f && encoded.getFloat(offset + 17) == .75f,
                            "first sorted UV in UE frame");
                    check(encoded.getFloat(offset + BridgeWire.SECTION_QUAD_BYTES + 1) == 1,
                            "second sorted position in UE frame");
                } finally {
                    SectionCapture.end();
                }
            }
        }
        check(McKeyEvent.create(26, 119, 0, true).repeat() && !McKeyEvent.create(26, 119, 0, false).repeat(),
                "SDL repeat flag");
        System.out.println("Packed section geometry, sorted fluid, tint, UV, light and keyboard repeat passed");
    }

    private static void check(boolean ok, String property) {
        if (!ok) throw new AssertionError("Invalid 26.4 section layout: " + property);
    }
}
