package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.minecraftue.bridge.QuadLighting;
import dev.minecraftue.bridge.SectionCapture;
import net.minecraft.client.renderer.block.ModelBlockRenderer;
import net.minecraft.client.renderer.block.model.BakedQuad;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

@Mixin(ModelBlockRenderer.class)
abstract class TerrainModelRendererMixin {
    @Redirect(method = "putQuadData", at = @At(value = "INVOKE", target =
            "Lcom/mojang/blaze3d/vertex/VertexConsumer;putBulkData(Lcom/mojang/blaze3d/vertex/PoseStack$Pose;Lnet/minecraft/client/renderer/block/model/BakedQuad;[FFFF[IIZ)V"))
    private void minecraftUe$putTerrainQuad(VertexConsumer out, PoseStack.Pose pose, BakedQuad quad,
            float[] brightness, float r, float g, float b, int[] light, int overlay, boolean readColor) {
        var capture = SectionCapture.active();
        if (capture == null || !(out instanceof BufferBuilderAccessor)) {
            out.putBulkData(pose, quad, brightness, r, g, b, light, overlay, readColor);
        } else {
            new QuadLighting(brightness, r, g, b, 1, light, overlay, readColor).capture(capture, out, pose, quad);
        }
    }
}
