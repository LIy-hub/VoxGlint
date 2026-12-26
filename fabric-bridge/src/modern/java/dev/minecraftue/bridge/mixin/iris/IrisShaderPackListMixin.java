package dev.minecraftue.bridge.mixin.iris;

import dev.minecraftue.bridge.IrisCompat;
import net.minecraft.client.gui.components.AbstractSelectionList;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(targets = "net.irisshaders.iris.gui.element.ShaderPackSelectionList", remap = false)
abstract class IrisShaderPackListMixin implements IrisCompat.VirtualPackList {
    @Unique private Object voxGlint$virtualPack;

    @Override
    public Object voxGlint$virtualPack() { return voxGlint$virtualPack; }

    @Inject(method = "refresh", at = @At("HEAD"))
    private void voxGlint$forgetOldEntry(CallbackInfo ci) {
        voxGlint$virtualPack = null;
    }

    @Inject(method = "refresh", at = @At(value = "INVOKE",
            target = "Lnet/irisshaders/iris/gui/element/ShaderPackSelectionList;addEntry(Lnet/minecraft/client/gui/components/AbstractSelectionList$Entry;)I",
            ordinal = 0, shift = At.Shift.AFTER))
    private void voxGlint$addEntryBeforeRealPacks(CallbackInfo ci) {
        voxGlint$virtualPack = IrisCompat.addVirtualPack((AbstractSelectionList<?>) (Object) this);
    }

    @ModifyArg(method = "refresh", index = 0, at = @At(value = "INVOKE",
            target = "Lnet/irisshaders/iris/gui/element/ShaderPackSelectionList;addPackEntry(ILjava/lang/String;)Lnet/irisshaders/iris/gui/element/ShaderPackSelectionList$ShaderPackEntry;"))
    private int voxGlint$adjustRealPackIndex(int index) {
        // Iris uses the stored index to select children of the list in both mouse and keyboard handlers.
        return voxGlint$virtualPack == null ? index : index + 1;
    }

    @Inject(method = "refresh", at = @At("RETURN"))
    private void voxGlint$showCurrentSelection(CallbackInfo ci) {
        IrisCompat.selectVirtualPackWhileActive((AbstractSelectionList<?>) (Object) this);
    }
}
