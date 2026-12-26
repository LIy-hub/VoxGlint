package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.TerrainAtlasCache;
import net.minecraft.client.renderer.texture.SpriteLoader;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.resources.ResourceLocation;
import net.minecraft.server.packs.metadata.MetadataSectionSerializer;
import net.minecraft.server.packs.resources.ResourceManager;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import java.util.Collection;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executor;

@Mixin(SpriteLoader.class)
abstract class TerrainAtlasPreparationMixin {
    @Shadow @Final private ResourceLocation location;

    @Inject(method = "loadAndStitch(Lnet/minecraft/server/packs/resources/ResourceManager;Lnet/minecraft/resources/ResourceLocation;ILjava/util/concurrent/Executor;Ljava/util/Collection;)Ljava/util/concurrent/CompletableFuture;", at = @At("RETURN"), cancellable = true)
    private void minecraftUe$prepareTerrainAtlas(ResourceManager resources, ResourceLocation atlasId, int mips, Executor executor,
            Collection<MetadataSectionSerializer<?>> metadata,
            CallbackInfoReturnable<CompletableFuture<SpriteLoader.Preparations>> callback) {
        if (!location.equals(TextureAtlas.LOCATION_BLOCKS)) {
            return;
        }
        // The reload owns the prepared sprites and the resource manager until this stage completes.
        // The atlas cannot upload or close its new sprite images while the worker is reading them.
        callback.setReturnValue(callback.getReturnValue().thenCompose(preparation ->
                preparation.readyForUpload().thenApplyAsync(ignored -> {
                    TerrainAtlasCache.prepare(preparation, resources);
                    return preparation;
                }, TerrainAtlasCache.PREPARE)));
    }
}
