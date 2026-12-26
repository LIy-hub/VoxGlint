package dev.minecraftue.bridge.mixin.lod;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.minecraftue.bridge.VoxyClientIngest;
import net.minecraft.world.level.chunk.LevelChunkSection;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Coerce;

@Pseudo
@Mixin(targets = "me.cortex.voxy.common.world.service.VoxelIngestService", remap = false)
abstract class VoxyIngestMixin {
    @WrapOperation(method = "processJob()V", at = @At(value = "FIELD", target =
            "Lme/cortex/voxy/common/world/service/VoxelIngestService$IngestSection;section:Lnet/minecraft/world/level/chunk/LevelChunkSection;"),
            require = 1, remap = false)
    private LevelChunkSection voxGlint$captureIngestTask(@Coerce Object task, Operation<LevelChunkSection> original) {
        LevelChunkSection section = original.call(task);
        VoxyClientIngest.started(section);
        return section;
    }

    @WrapMethod(method = "processJob()V", remap = false)
    private void voxGlint$finishIngestTask(Operation<Void> original) {
        try {
            original.call();
        } finally {
            VoxyClientIngest.finished();
        }
    }
}
