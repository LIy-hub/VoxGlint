package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.input.KeyEvent;
import org.lwjgl.glfw.GLFW;

public final class FarTerrainControls {
    private static boolean openNextTick;

    private FarTerrainControls() {}

    public static boolean handleCommand(String command) {
        if (!command.strip().equalsIgnoreCase("voxglint far")) {
            return false;
        }
        // ChatScreen closes after sendCommand returns.
        openNextTick = true;
        return true;
    }

    public static boolean handleKey(Minecraft minecraft, int action, KeyEvent event) {
        if (action != GLFW.GLFW_PRESS || event.key() != GLFW.GLFW_KEY_F9
                || (event.modifiers() & 0x0f) != (GLFW.GLFW_MOD_CONTROL | GLFW.GLFW_MOD_SHIFT)
                || minecraft.player == null || minecraft.gui.screen() != null) {
            return false;
        }
        openNextTick = true;
        return true;
    }

    static void openRequestedScreen(Minecraft minecraft) {
        if (openNextTick) {
            openNextTick = false;
            if (minecraft.player != null) {
                minecraft.gui.setScreen(UnrealSettingsScreen.createFarTerrain(minecraft.gui.screen()));
            }
        }
    }
}
