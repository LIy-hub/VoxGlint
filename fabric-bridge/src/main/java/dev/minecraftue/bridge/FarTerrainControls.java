package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.InputConstants;
import net.minecraft.client.Minecraft;
import net.minecraft.network.chat.Component;

public final class FarTerrainControls {
    private static boolean openNextTick;

    private FarTerrainControls() {}

    public static boolean handleCommand(String command) {
        String input = command.strip();
        if (input.equalsIgnoreCase("voxglint farcache clear")) {
            Minecraft minecraft = Minecraft.getInstance();
            var player = minecraft.player;
            WorldBridge.INSTANCE.remoteCache().clearCurrentCache().whenComplete((bytes, failure) -> minecraft.execute(() -> {
                if (player == null || player != minecraft.player) return;
                String message = failure == null ? "VoxGlint far cache cleared. Released " + bytes + " bytes."
                        : "VoxGlint far cache clear failed. " + failure.getMessage();
                player.sendSystemMessage(Component.literal(message));
            }));
            return true;
        }
        if (!input.equalsIgnoreCase("voxglint far")) {
            return false;
        }
        // ChatScreen closes after sendCommand returns.
        openNextTick = true;
        return true;
    }

    public static boolean handleKey(Minecraft minecraft, int action, int key, boolean ctrl,
                                    boolean shift, boolean alt, boolean superKey) {
        if (action != InputConstants.PRESS || key != InputConstants.KEY_F9
                || !ctrl || !shift || alt || superKey
                || minecraft.player == null || McClient.screen(minecraft) != null) {
            return false;
        }
        openNextTick = true;
        return true;
    }

    static void openRequestedScreen(Minecraft minecraft) {
        if (openNextTick) {
            openNextTick = false;
            if (minecraft.player != null) {
                McClient.setScreen(minecraft, UnrealSettingsScreen.createFarTerrain(McClient.screen(minecraft)));
            }
        }
    }
}
