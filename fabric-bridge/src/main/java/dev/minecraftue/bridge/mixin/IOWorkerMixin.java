package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.DirtyChunkSaves;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.storage.IOWorker;
import net.minecraft.world.level.chunk.storage.RegionFileStorage;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

import java.io.IOException;

@Mixin(IOWorker.class)
abstract class IOWorkerMixin {
    @Redirect(method = "runStore", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/world/level/chunk/storage/RegionFileStorage;write(Lnet/minecraft/world/level/ChunkPos;Lnet/minecraft/nbt/CompoundTag;)V"))
    private void minecraftUe$confirmRegionWrite(RegionFileStorage storage, ChunkPos pos, CompoundTag data) throws IOException {
        storage.write(pos, data);
        DirtyChunkSaves.TrackedSave save = DirtyChunkSaves.written(pos, data);
        if (save != null) {
            ((RegionFileStorageAccessor) (Object) storage).minecraftUe$region(pos).flush();
            save.flushed();
        }
    }
}
