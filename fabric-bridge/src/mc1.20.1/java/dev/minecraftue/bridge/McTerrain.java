package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.SheetedDecalTextureGenerator;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.client.renderer.chunk.RenderChunkRegion;
import net.minecraft.client.renderer.chunk.RenderRegionCache;
import net.minecraft.client.renderer.texture.OverlayTexture;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;

final class McTerrain extends LegacyTerrain {
    private McTerrain() {}

    static Block shortGrass() { return Blocks.GRASS; }
    static SheetedDecalTextureGenerator decalGenerator(VertexConsumer writer, PoseStack.Pose pose) {
        return new SheetedDecalTextureGenerator(writer, pose.pose(), pose.normal(), 1.0f);
    }
    static void decal(VertexConsumer out, PoseStack.Pose pose, BakedQuad quad, QuadLighting instance) {
        out.putBulkData(pose, quad, 1, 1, 1, 0, OverlayTexture.NO_OVERLAY);
    }
    static PoseStack.Pose copy(PoseStack.Pose pose) {
        var copy = new PoseStack().last();
        copy.pose().set(pose.pose());
        copy.normal().set(pose.normal());
        return copy;
    }
    static void emit(VertexConsumer out, PoseStack.Pose pose, BakedQuad quad, float[] brightness,
                     float r, float g, float b, float a, int[] light, int overlay, boolean readColor) {
        // 1.20.1 terrain quads are always opaque at the vertex level.
        out.putBulkData(pose, quad, brightness, r, g, b, light, overlay, readColor);
    }
    static RenderChunkRegion region(RenderRegionCache cache, ClientLevel level, SectionPos pos) {
        var origin = pos.origin();
        return cache.createRegion(level, origin.offset(-1, -1, -1), origin.offset(16, 16, 16), 1);
    }
}
