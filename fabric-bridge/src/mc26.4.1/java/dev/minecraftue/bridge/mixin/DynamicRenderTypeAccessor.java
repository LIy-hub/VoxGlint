package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import net.minecraft.client.renderer.rendertype.RenderSetup;
import net.minecraft.client.renderer.rendertype.RenderType;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(RenderType.class)
public interface DynamicRenderTypeAccessor {
    @Accessor("nonOitPipeline")
    RenderPipeline minecraftUe$getPipeline();

    @Accessor("state")
    RenderSetup minecraftUe$getRenderSetup();
}
