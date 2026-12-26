package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.DirtyChunkSaves;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.storage.ChunkStorage;
import net.minecraft.world.level.chunk.storage.IOWorker;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

import java.util.concurrent.CompletableFuture;

// ChunkMap inherits ChunkStorage.write, which discards the IOWorker future in 1.20.1.
// Observe it before it is discarded, including writes that are coalesced or fail.
@Mixin(ChunkStorage.class)
abstract class ChunkMapMixin {
    @Redirect(method = "write", at = @At(value = "INVOKE", target =
            "Lnet/minecraft/world/level/chunk/storage/IOWorker;store(Lnet/minecraft/world/level/ChunkPos;Lnet/minecraft/nbt/CompoundTag;)Ljava/util/concurrent/CompletableFuture;"))
    private CompletableFuture<Void> minecraftUe$trackSavedBlockEdits(IOWorker worker, ChunkPos pos, CompoundTag data) {
        if (!((Object) this instanceof UpdatingChunkAccessor owner)) return worker.store(pos, data);
        var save = DirtyChunkSaves.track(owner.minecraftUe$level(), pos, () -> data);
        if (save == null) return worker.store(pos, data);
        try {
            var written = worker.store(pos, save.get());
            written.whenComplete((ignored, failure) -> save.release());
            return written;
        } catch (RuntimeException | Error failure) {
            save.release();
            throw failure;
        }
    }
}
