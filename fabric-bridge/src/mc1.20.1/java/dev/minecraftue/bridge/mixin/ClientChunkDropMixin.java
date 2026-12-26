package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.WorldBridge;
import net.minecraft.client.multiplayer.ClientChunkCache;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.world.level.ChunkPos;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ClientChunkCache.class)
abstract class ClientChunkDropMixin {
    @Shadow @Final private ClientLevel level;

    @Inject(method = "drop", at = @At("RETURN"))
    private void minecraftUe$recordDrop(int x, int z, CallbackInfo ci) {
        WorldBridge.INSTANCE.chunkDropped(level, new ChunkPos(x, z));
    }
}
