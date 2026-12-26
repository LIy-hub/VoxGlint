package dev.minecraftue.bridge.mixin.lod;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import dev.minecraftue.bridge.ExternalLodHooks;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.Coerce;

@Pseudo
@Mixin(targets = "me.cortex.voxy.common.world.WorldUpdater", remap = false)
abstract class VoxyUpdaterMixin {
    @WrapMethod(method = "insertUpdate(Lme/cortex/voxy/common/world/WorldEngine;Lme/cortex/voxy/common/voxelization/VoxelizedSection;)V", remap = false)
    private static void voxGlint$write(@Coerce Object engine, @Coerce Object data, Operation<Void> original) {
        ExternalLodHooks.beginVoxyUpdate(engine);
        try {
            original.call(engine, data);
        } finally {
            ExternalLodHooks.endVoxyUpdate();
        }
    }
}
