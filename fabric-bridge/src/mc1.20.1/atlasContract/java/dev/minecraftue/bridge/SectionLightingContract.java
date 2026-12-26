package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.blaze3d.vertex.VertexSorting;
import net.minecraft.client.renderer.RenderType;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.resources.metadata.animation.AnimationMetadataSection;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.core.SectionPos;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.block.Blocks;

import java.util.Map;

final class SectionLightingContract extends LegacySectionLighting {
    public static void main(String[] args) {
        checkLighting(() -> new SpriteContents(McResources.vanilla("block/sea_lantern"),
                new FrameSize(16, 16), new NativeImage(16, 16, true), AnimationMetadataSection.EMPTY));
        var lamp = new ItemStack(Blocks.REDSTONE_LAMP);
        var item = (BlockItem) lamp.getItem();
        check(McBlocks.heldEmission(lamp, item) == 0 && !lamp.hasTag(), "held lamp default, no tag mutation");
        var properties = lamp.getOrCreateTagElement(BlockItem.BLOCK_STATE_TAG);
        properties.putString("lit", "true");
        properties.putString("unknown", "ignored");
        check(McBlocks.heldEmission(lamp, item) == 15, "held lamp reads BlockStateTag");
        properties.putString("lit", "invalid");
        check(McBlocks.heldEmission(lamp, item) == 0, "invalid lamp state preserves default");

        var buffer = new BufferBuilder(256);
        try {
            checkMesh(buffer, false);
            checkMesh(buffer, true);
        } finally {
            SectionMesh.freeBuilder(buffer);
        }
        System.out.println("1.20.1 held NBT and sequential/sorted terrain buffers passed.");
    }

    private static void checkMesh(BufferBuilder builder, boolean sorted) {
        var section = SectionPos.of(-1, 5, 2);
        var layer = sorted ? RenderType.translucent() : RenderType.solid();
        int bucket = sorted ? BridgeWire.TRANSLUCENT : BridgeWire.SOLID;
        var capture = SectionCapture.begin(Map.of());
        try {
            var world = new Fixture();
            world.states.put(section.origin(), Blocks.STONE.defaultBlockState());
            capture.beginBlock(world, section.origin(), Blocks.STONE.defaultBlockState());
            capture.selectLayer(layer, 0);
            builder.begin(VertexFormat.Mode.QUADS, DefaultVertexFormat.BLOCK);
            for (float z : new float[]{1, 10}) {
                for (int i = 0; i < 4; i++) {
                    float x = (i == 1 || i == 2) ? 1 : 0;
                    float y = i < 2 ? 0 : 1;
                    builder.vertex(x, y, z).color(10, 20, 30, 255).uv(x + .125f, y + .25f)
                            .uv2(7 << 4, 13 << 4).normal(0, 0, 1).endVertex();
                }
            }
            if (sorted) builder.setQuadSorting(VertexSorting.byDistance(0, 0, 0));
            var mesh = new SectionMesh(builder.end());
            try {
                check((mesh.indexBuffer() != null) == sorted, "implicit versus sorted buffer");
                var volume = SectionVoxels.capture(section, world, GlassFilterMaterials.EMPTY, capture);
                var frame = SectionMeshEncoder.encode(section, Map.of(layer, mesh), capture, volume);
                int tail = frame.limit() - volume.remaining();
                check(frame.getInt(tail) == SectionVoxels.MAGIC && frame.slice(tail, volume.remaining()).equals(volume),
                        "1.20.1 wire preserves VXG1 after the terrain buffers");
                check(frame.getInt(5 + 12 + 4 * bucket) == 8, "wire bucket vertex count");
                int start = 5 + BridgeWire.SECTION_HEADER_BYTES + 1;
                for (int i = 0; i < 2; i++) {
                    int at = start + i * BridgeWire.SECTION_QUAD_BYTES;
                    check(frame.getFloat(at + 8) == (sorted == (i == 0) ? 10 : 1), "quad order");
                    check(frame.getFloat(at + 12) == .125f && frame.getFloat(at + 16) == .25f, "wire UV");
                    check(frame.get(at + 20) == 10 && frame.get(at + 21) == 20 && frame.get(at + 22) == 30
                            && frame.get(at + 23) == -1 && frame.get(at + 24) == (byte) 0xd7, "wire RGBA and light");
                }
            } finally {
                mesh.source().release();
            }
        } finally {
            SectionCapture.end();
        }
    }
}
