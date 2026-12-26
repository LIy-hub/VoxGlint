package dev.minecraftue.bridge.mixin.lod;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.minecraftue.bridge.ExternalLodHooks;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Coerce;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(targets = "com.seibel.distanthorizons.core.api.internal.ClientApi", remap = false)
abstract class DhDrawMixin {
    @WrapOperation(method = "renderLodLayer(Z)V", at = @At(value = "INVOKE", target =
            "Lcom/seibel/distanthorizons/core/render/renderer/LodRenderer;render(Lcom/seibel/distanthorizons/core/render/RenderParam;Lcom/seibel/distanthorizons/core/wrapperInterfaces/minecraft/IProfilerWrapper;)V"),
            require = 1, remap = false)
    private void voxGlint$opaque(@Coerce Object renderer, @Coerce Object params, @Coerce Object profiler,
                                  Operation<Void> original) {
        if (!ExternalLodHooks.skipDhDraw()) original.call(renderer, params, profiler);
    }

    @WrapOperation(method = "renderLodLayer(Z)V", at = @At(value = "INVOKE", target =
            "Lcom/seibel/distanthorizons/core/render/renderer/LodRenderer;renderDeferred(Lcom/seibel/distanthorizons/core/render/RenderParam;Lcom/seibel/distanthorizons/core/wrapperInterfaces/minecraft/IProfilerWrapper;)V"),
            require = 1, remap = false)
    private void voxGlint$deferred(@Coerce Object renderer, @Coerce Object params, @Coerce Object profiler,
                                    Operation<Void> original) {
        if (!ExternalLodHooks.skipDhDraw()) original.call(renderer, params, profiler);
    }

    @WrapOperation(method = "renderLodLayer(Z)V", at = @At(value = "INVOKE", target =
            "Lcom/seibel/distanthorizons/api/interfaces/render/renderDef/IDhApiTestTriangleRenderer;render(Lcom/seibel/distanthorizons/api/methods/events/sharedParameterObjects/DhApiRenderParam;)V"),
            require = 1, remap = false)
    private void voxGlint$debugDraw(@Coerce Object renderer, @Coerce Object params, Operation<Void> original) {
        if (!ExternalLodHooks.skipDhDraw()) original.call(renderer, params);
    }

    @Inject(method = "renderFadePass", at = @At("HEAD"), cancellable = true)
    private void voxGlint$fade(CallbackInfo ci) {
        if (ExternalLodHooks.skipDhDraw()) ci.cancel();
    }
}
