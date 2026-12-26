package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.toasts.SystemToast;
import net.minecraft.network.chat.Component;

/** One updatable notification per purpose, plus independent one-shot messages. */
final class McToast {
    private final SystemToast.SystemToastId id = new SystemToast.SystemToastId();

    void update(Minecraft client, Component title, Component message) {
        SystemToast.addOrUpdate(McClient.toastManager(client), id, title, message);
    }

    static void notify(Minecraft client, Component title, Component message) {
        SystemToast.add(McClient.toastManager(client), SystemToast.SystemToastId.PERIODIC_NOTIFICATION, title, message);
    }
}
