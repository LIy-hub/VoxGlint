package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.DirtyChunkSaves;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.server.level.ChunkMap;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.storage.ChunkStorage;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

import java.util.concurrent.CompletableFuture;

@Mixin(ChunkMap.class)
abstract class ChunkMapMixin {
    @Shadow @Final private ServerLevel level;

    @Redirect(method = "save", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/server/level/ChunkMap;write(Lnet/minecraft/world/level/ChunkPos;Lnet/minecraft/nbt/CompoundTag;)Ljava/util/concurrent/CompletableFuture;"))
    private CompletableFuture<Void> minecraftUe$trackSavedBlockEdits(ChunkMap owner, ChunkPos pos,
                                                                   CompoundTag data) {
        DirtyChunkSaves.TrackedSave save = DirtyChunkSaves.track(level, pos, () -> data);
        CompletableFuture<Void> written = ((ChunkStorage) owner).write(pos, save == null ? data : save.get());
        if (save != null) written.whenComplete((ignored, failure) -> save.release());
        return written;
    }
}
