package dev.minecraftue.bridge.mixin.lod;

import dev.minecraftue.bridge.ExternalLodHooks;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Coerce;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Pseudo
@Mixin(targets = "me.cortex.voxy.common.world.WorldEngine", remap = false)
abstract class VoxyEngineMixin {
    @Inject(method = "acquire(IIII)Lme/cortex/voxy/common/world/WorldSection;", at = @At("RETURN"))
    private void voxGlint$acquired(CallbackInfoReturnable<Object> cir) {
        ExternalLodHooks.voxyAcquired(this, cir.getReturnValue());
    }

    @Inject(method = "markDirty(Lme/cortex/voxy/common/world/WorldSection;II)V", at = @At("RETURN"))
    private void voxGlint$dirty(@Coerce Object section, int flags, int neighbors, CallbackInfo ci) {
        ExternalLodHooks.dirtyVoxy(this, section);
    }
}
