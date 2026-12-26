package dev.minecraftue.bridge.mixin;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.minecraftue.bridge.SectionCapture;
import net.minecraft.client.renderer.ItemBlockRenderTypes;
import net.minecraft.client.renderer.RenderType;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.block.BlockRenderDispatcher;
import net.minecraft.client.renderer.chunk.RenderChunkRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.BlockAndTintGetter;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.FluidState;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import java.util.Map;

@Mixin(SectionCompiler.class)
abstract class SectionCompilerMixin {
    @Shadow @Final private BlockRenderDispatcher blockRenderer;

    @Inject(method = "compile", at = @At("HEAD"))
    private void minecraftUe$useBakedModels(CallbackInfoReturnable<SectionCompiler.Results> cir) {
        SectionCapture capture = SectionCapture.active();
        if (capture != null) {
            capture.useBakedModels(blockRenderer.getBlockModelShaper());
        }
    }

    @Redirect(method = "compile", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/renderer/chunk/RenderChunkRegion;getBlockState(Lnet/minecraft/core/BlockPos;)Lnet/minecraft/world/level/block/state/BlockState;"))
    private BlockState minecraftUe$beginBlock(RenderChunkRegion region, BlockPos pos) {
        BlockState state = region.getBlockState(pos);
        SectionCapture capture = SectionCapture.active();
        if (capture != null && !state.isAir()) {
            capture.beginBlock(region, pos, state);
        }
        return state;
    }

    @Redirect(method = "compile", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/renderer/block/BlockRenderDispatcher;renderLiquid(Lnet/minecraft/core/BlockPos;Lnet/minecraft/world/level/BlockAndTintGetter;Lcom/mojang/blaze3d/vertex/VertexConsumer;Lnet/minecraft/world/level/block/state/BlockState;Lnet/minecraft/world/level/material/FluidState;)V"))
    private void minecraftUe$markFluid(BlockRenderDispatcher renderer, BlockPos pos, BlockAndTintGetter region,
                                       VertexConsumer output, BlockState block, FluidState fluid) {
        SectionCapture capture = SectionCapture.active();
        if (capture == null) {
            renderer.renderLiquid(pos, region, output, block, fluid);
            return;
        }
        capture.setFluid(fluid);
        try {
            capture.selectLayer(ItemBlockRenderTypes.getRenderLayer(fluid),
                    ((BufferBuilderAccessor) output).minecraftUe$getVertexCount());
            renderer.renderLiquid(pos, region, output, block, fluid);
        } finally {
            capture.setFluid(null);
        }
    }

    @Inject(method = "getOrBeginLayer", at = @At("RETURN"))
    private void minecraftUe$recordLayer(Map<RenderType, BufferBuilder> startedLayers,
                                        SectionBufferBuilderPack builders, RenderType layer,
                                        CallbackInfoReturnable<BufferBuilder> cir) {
        SectionCapture capture = SectionCapture.active();
        if (capture != null) {
            capture.selectLayer(layer, ((BufferBuilderAccessor) cir.getReturnValue()).minecraftUe$getVertexCount());
        }
    }
}
