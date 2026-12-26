package dev.minecraftue.bridge.mixin;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.IntegratedChunkPreloader;
import net.minecraft.client.server.IntegratedServer;
import net.minecraft.server.MinecraftServer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

import java.util.function.BooleanSupplier;

@Mixin(MinecraftServer.class)
abstract class MinecraftServerMixin {
    @Unique
    private boolean minecraftUe$preloadFailed;

    @Inject(method = "tickServer", at = @At("TAIL"))
    private void minecraftUe$preloadFarChunks(BooleanSupplier haveTime, CallbackInfo ci) {
        MinecraftServer server = (MinecraftServer) (Object) this;
        if (server instanceof IntegratedServer && !minecraftUe$preloadFailed) {
            try {
                IntegratedChunkPreloader.onServerTick(server);
            } catch (RuntimeException | LinkageError failure) {
                minecraftUe$preloadFailed = true;
                LogUtils.getLogger().error("VoxGlint disabled integrated preloading after a server hook failure", failure);
                minecraftUe$releasePreloadTickets(ci);
            }
        }
    }

    @Inject(method = "stopServer", at = @At("HEAD"))
    private void minecraftUe$releasePreloadTickets(CallbackInfo ci) {
        MinecraftServer server = (MinecraftServer) (Object) this;
        if (server instanceof IntegratedServer) {
            try {
                IntegratedChunkPreloader.onServerStop(server);
            } catch (RuntimeException | LinkageError failure) {
                LogUtils.getLogger().error("VoxGlint could not release integrated preload tickets", failure);
            }
        }
    }
}
