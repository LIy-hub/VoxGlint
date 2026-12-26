package dev.minecraftue.bridge.mixin.lod;

import dev.minecraftue.bridge.DhRenderTaskEvent;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Coerce;
import org.spongepowered.asm.mixin.injection.Redirect;

@Pseudo
@Mixin(targets = "com.seibel.distanthorizons.core.render.RenderThreadTaskHandler", remap = false)
abstract class DhRenderTaskMixin {
    @Redirect(method = "runRenderThreadTasks(J)V", at = @At(value = "INVOKE", target =
            "Lcom/seibel/distanthorizons/core/render/RenderThreadTaskHandler$QueuedRunnable;run()V"),
            require = 1, remap = false)
    private void voxGlint$observeRenderTask(@Coerce Object task) {
        DhRenderTaskEvent.run((Runnable) task);
    }
}
