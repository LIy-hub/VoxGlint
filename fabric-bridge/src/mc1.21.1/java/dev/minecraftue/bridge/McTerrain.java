package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.SheetedDecalTextureGenerator;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.client.renderer.chunk.RenderChunkRegion;
import net.minecraft.client.renderer.chunk.RenderRegionCache;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.texture.OverlayTexture;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;

final class McTerrain extends LegacyTerrain {
    private McTerrain() {}

    static Block shortGrass() { return Blocks.SHORT_GRASS; }
    static SheetedDecalTextureGenerator decalGenerator(VertexConsumer writer, PoseStack.Pose pose) {
        return new SheetedDecalTextureGenerator(writer, pose, 1.0f);
    }
    static void decal(VertexConsumer out, PoseStack.Pose pose, BakedQuad quad, QuadLighting instance) {
        out.putBulkData(pose, quad, 1, 1, 1, 1, 0, OverlayTexture.NO_OVERLAY);
    }
    static PoseStack.Pose copy(PoseStack.Pose pose) { return pose.copy(); }
    static void emit(VertexConsumer out, PoseStack.Pose pose, BakedQuad quad, float[] brightness,
                     float r, float g, float b, float a, int[] light, int overlay, boolean readColor) {
        out.putBulkData(pose, quad, brightness, r, g, b, a, light, overlay, readColor);
    }
    static SectionCompiler compiler(Minecraft mc) {
        return new SectionCompiler(mc.getBlockRenderer(), mc.getBlockEntityRenderDispatcher());
    }
    static RenderChunkRegion region(RenderRegionCache cache, ClientLevel level, SectionPos pos) {
        return cache.createRegion(level, pos);
    }
}
