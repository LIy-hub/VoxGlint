package dev.minecraftue.bridge.mixin;

import net.minecraft.client.gui.components.debug.DebugColumn;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(DebugColumn.class)
public interface DebugColumnAccessor {
    @Accessor("heightSoFar")
    void minecraftUe$setHeight(int height);
}
