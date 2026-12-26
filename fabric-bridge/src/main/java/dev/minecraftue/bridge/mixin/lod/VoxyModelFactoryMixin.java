package dev.minecraftue.bridge.mixin.lod;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.minecraftue.bridge.VoxyModelSnapshots;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.world.level.block.state.BlockState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Coerce;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import java.util.concurrent.ConcurrentLinkedDeque;

import static org.lwjgl.opengl.GL11C.*;
import static org.lwjgl.opengl.GL15C.glBindBuffer;
import static org.lwjgl.opengl.GL21C.GL_PIXEL_UNPACK_BUFFER;
import static org.lwjgl.opengl.GL21C.GL_PIXEL_UNPACK_BUFFER_BINDING;

@Pseudo
@Mixin(targets = "me.cortex.voxy.client.core.model.ModelFactory", remap = false)
abstract class VoxyModelFactoryMixin implements VoxyModelSnapshots.NativeFactory {
    @Unique private VoxyModelSnapshots.Catalog voxGlint$models;
    @Unique private int voxGlint$uploadBudget = -1;

    @Shadow public abstract void processUploads();

    @Inject(method = "<init>", at = @At("RETURN"), require = 1)
    private void voxGlint$attachModels(CallbackInfo ci) {
        voxGlint$models = VoxyModelSnapshots.attach(this);
    }

    @Coerce
    @WrapOperation(method = "processModelResult()Z", at = @At(value = "INVOKE", target =
            "Lme/cortex/voxy/client/core/model/ModelFactory;processTextureBakeResult("
                    + "ILnet/minecraft/world/level/block/state/BlockState;"
                    + "[Lme/cortex/voxy/client/core/model/ColourDepthTextureData;ZZ"
                    + "Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;)"
                    + "Lme/cortex/voxy/client/core/model/ModelFactory$ModelBakeResultUpload;"),
            require = 1, remap = false)
    private Object voxGlint$captureModel(@Coerce Object factory, int blockId, BlockState state,
                                       @Coerce Object[] faces, boolean shaded, boolean darkened,
                                       ChunkSectionLayer layer, Operation<Object> original) {
        Object result = original.call(factory, blockId, state, faces, shaded, darkened, layer);
        if (voxGlint$models != null) voxGlint$models.capture(factory, blockId, state, faces, darkened, result);
        return result;
    }

    @Override
    public VoxyModelSnapshots.Catalog voxGlint$modelCatalog() {
        return voxGlint$models;
    }

    @Override
    public void voxGlint$drainModelUploads(int count) {
        int row = glGetInteger(GL_UNPACK_ROW_LENGTH);
        int x = glGetInteger(GL_UNPACK_SKIP_PIXELS);
        int y = glGetInteger(GL_UNPACK_SKIP_ROWS);
        int alignment = glGetInteger(GL_UNPACK_ALIGNMENT);
        int pbo = glGetInteger(GL_PIXEL_UNPACK_BUFFER_BINDING);
        voxGlint$uploadBudget = count;
        try {
            if (pbo != 0) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            processUploads();
        } finally {
            voxGlint$uploadBudget = -1;
            glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, x);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, y);
            glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
            if (pbo != 0) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
        }
    }

    @WrapOperation(method = "processUploads()V", at = @At(value = "INVOKE",
            target = "Ljava/util/concurrent/ConcurrentLinkedDeque;poll()Ljava/lang/Object;"), require = 2, remap = false)
    private Object voxGlint$budgetUpload(ConcurrentLinkedDeque<?> queue, Operation<Object> original) {
        if (voxGlint$uploadBudget == 0) return null;
        Object result = original.call(queue);
        if (result != null && voxGlint$uploadBudget > 0) voxGlint$uploadBudget--;
        return result;
    }

    @WrapOperation(method = "processUploads()V", at = @At(value = "INVOKE", target =
            "Lme/cortex/voxy/client/core/model/ModelFactory$ResultUploader;upload("
                    + "Lme/cortex/voxy/client/core/model/ModelStore;)V"), require = 1, remap = false)
    private void voxGlint$uploaded(@Coerce Object result, @Coerce Object storage, Operation<Void> original) {
        original.call(result, storage);
        if (voxGlint$models != null) voxGlint$models.uploaded(result);
    }

    @Inject(method = "free()V", at = @At("HEAD"), require = 1)
    private void voxGlint$freeModels(CallbackInfo ci) {
        if (voxGlint$models != null) {
            voxGlint$models.close();
            voxGlint$models = null;
        }
    }
}
