package dev.minecraftue.bridge;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import dev.minecraftue.bridge.mixin.DynamicRenderTypeAccessor;
import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.rendertype.RenderType;

final class McPipelines {
    private McPipelines() {}

    static RenderPipeline pipeline(RenderType type) {
        return ((DynamicRenderTypeAccessor) type).minecraftUe$getPipeline();
    }

    static RenderPipeline particle(SingleQuadParticle.Layer layer) {
        return layer.pipelineProvider().apply(null);
    }
}
