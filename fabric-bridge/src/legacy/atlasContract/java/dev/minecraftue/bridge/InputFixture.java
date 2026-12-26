package dev.minecraftue.bridge;

import org.lwjgl.glfw.GLFW;

final class InputFixture {
    static int[] buttons() {
        return new int[] {GLFW.GLFW_MOUSE_BUTTON_LEFT, GLFW.GLFW_MOUSE_BUTTON_RIGHT,
                GLFW.GLFW_MOUSE_BUTTON_MIDDLE, GLFW.GLFW_MOUSE_BUTTON_4, GLFW.GLFW_MOUSE_BUTTON_5};
    }
    static int[] modifiers() {
        return new int[] {GLFW.GLFW_MOD_SHIFT, GLFW.GLFW_MOD_CONTROL, GLFW.GLFW_MOD_ALT,
                GLFW.GLFW_MOD_SUPER, GLFW.GLFW_MOD_CAPS_LOCK, GLFW.GLFW_MOD_NUM_LOCK};
    }
}
