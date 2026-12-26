package dev.minecraftue.bridge.mixin;

import dev.minecraftue.bridge.RemoteMouse;
import net.minecraft.client.MouseHandler;
import net.minecraft.client.input.MouseButtonInfo;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;

@Mixin(MouseHandler.class)
abstract class MouseButtonStateMixin implements RemoteMouse {
    @Shadow private MouseButtonInfo activeButton;
    @Shadow private boolean isLeftPressed;
    @Shadow private boolean isMiddlePressed;
    @Shadow private boolean isRightPressed;

    @Override
    public void minecraftUe$clearGameplayButtons() {
        activeButton = null;
        isLeftPressed = isMiddlePressed = isRightPressed = false;
    }
}
