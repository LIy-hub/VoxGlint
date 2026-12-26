package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.SceneReady;
import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.multiplayer.LevelLoadStatusManager;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.core.BlockPos;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

@Mixin(LevelLoadStatusManager.class)
abstract class LevelLoadStatusMixin implements SceneReady {
    @Unique private boolean minecraftUe$ready;

    @Override public void minecraftUe$compiled() { minecraftUe$ready = true; }

    @Redirect(method = "tick", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/client/renderer/LevelRenderer;isSectionCompiled(Lnet/minecraft/core/BlockPos;)Z"))
    private boolean minecraftUe$sectionReady(LevelRenderer renderer, BlockPos pos) {
        return WorldBridge.INSTANCE.isSceneBridged() ? minecraftUe$ready : renderer.isSectionCompiled(pos);
    }
}
