package dev.minecraftue.bridge.mixin.lod;

import dev.minecraftue.bridge.ExternalLodHooks;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;

@Pseudo
@Mixin(targets = "me.cortex.voxy.common.world.WorldSection", remap = false)
abstract class VoxySectionMixin implements ExternalLodHooks.VoxySection {
    @Shadow @Final public long key;
    @Unique private volatile long voxGlint$writeStamp;
    @Unique private volatile boolean voxGlint$knownPresent;
    @Unique private static final VarHandle voxGlint$WRITE_STAMP = ExternalLodHooks.writeStamp(MethodHandles.lookup());

    @Override public long voxGlint$key() { return key; }
    @Override public long voxGlint$stamp() { return (long) voxGlint$WRITE_STAMP.getAcquire(this); }
    @Override public void voxGlint$writeBegin() { ExternalLodHooks.startWrite(voxGlint$WRITE_STAMP, this); }
    @Override public void voxGlint$writeEnd() { ExternalLodHooks.endWrite(voxGlint$WRITE_STAMP, this); }
    @Override public boolean voxGlint$present() { return voxGlint$knownPresent; }
    @Override public void voxGlint$markPresent() { voxGlint$knownPresent = true; }

    @Inject(method = "release()I", at = @At("HEAD"))
    private void voxGlint$release(CallbackInfoReturnable<Integer> cir) {
        ExternalLodHooks.voxyReleasing(this);
    }
}
