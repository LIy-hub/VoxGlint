package dev.minecraftue.bridge;

import java.util.Arrays;

import static org.lwjgl.glfw.GLFW.*;

final class GlfwKeys {
    private GlfwKeys() {}

    static int key(int scan) { return Keys.BY_SCAN[scan]; }

    private static final class Keys {
        static final int[] BY_SCAN = new int[BridgeWire.SCAN_CODES];
        static {
            Arrays.fill(BY_SCAN, GLFW_KEY_UNKNOWN);
            for (int key = GLFW_KEY_SPACE; key <= GLFW_KEY_LAST; key++) {
                int scan = glfwGetKeyScancode(key);
                if (scan >= 0 && scan < BY_SCAN.length) BY_SCAN[scan] = key;
            }
        }
    }
}
