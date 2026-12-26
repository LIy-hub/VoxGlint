package dev.minecraftue.bridge;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.rendertype.RenderType;

final class McPipelines {
    private McPipelines() {}

    static RenderPipeline pipeline(RenderType type) {
        return type.pipeline();
    }

    static RenderPipeline particle(SingleQuadParticle.Layer layer) {
        return layer.pipeline();
    }
}
