package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.InputConstants;

final class InputFixture {
    static int[] buttons() {
        return new int[] {InputConstants.MOUSE_BUTTON_LEFT, InputConstants.MOUSE_BUTTON_RIGHT,
                InputConstants.MOUSE_BUTTON_MIDDLE, InputConstants.MOUSE_BUTTON_4, InputConstants.MOUSE_BUTTON_5};
    }
    static int[] modifiers() {
        return new int[] {InputConstants.MOD_SHIFT, InputConstants.MOD_CONTROL, InputConstants.MOD_ALT,
                InputConstants.MOD_SUPER, InputConstants.MOD_CAPS_LOCK, InputConstants.MOD_NUM_LOCK};
    }
}
