package dev.minecraftue.bridge.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import dev.minecraftue.bridge.WorldBridge;
import dev.minecraftue.bridge.DirtyChunkSaves;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunk;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(LevelChunk.class)
abstract class LevelChunkMixin {
    @Inject(method = "replaceBiomes", at = @At("RETURN"))
    private void minecraftUe$recordBiomeChange(CallbackInfo ci) {
        WorldBridge.INSTANCE.chunkBiomesChanged((LevelChunk) (Object) this);
    }

    @Inject(method = "setBlockState", at = @At("RETURN"))
    private void minecraftUe$recordChange(CallbackInfoReturnable<BlockState> cir,
                                         @Local(argsOnly = true) BlockPos pos) {
        LevelChunk chunk = (LevelChunk) (Object) this;
        if (cir.getReturnValue() == null) return;
        if (chunk.getLevel() instanceof ClientLevel level) WorldBridge.INSTANCE.blockChanged(level, pos);
        else if (chunk.getLevel() instanceof ServerLevel level) DirtyChunkSaves.edit(level, chunk.getPos());
    }
}
