package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.toasts.SystemToast;
import net.minecraft.client.gui.components.toasts.Toast;
import net.minecraft.client.gui.components.toasts.ToastComponent;
import net.minecraft.client.gui.GuiGraphics;
import net.minecraft.network.chat.Component;

import static net.minecraft.client.gui.components.toasts.SystemToast.SystemToastIds.PERIODIC_NOTIFICATION;

/** Vanilla IDs are an enum here. Keep each updatable toast distinct from vanilla and other notices. */
final class McToast implements Toast {
    private SystemToast notice;

    void update(Minecraft client, Component title, Component message) {
        ToastComponent toasts = McClient.toastManager(client);
        if (toasts.getToast(McToast.class, this) == null) {
            notice = new SystemToast(PERIODIC_NOTIFICATION, title, message);
            toasts.addToast(this);
        } else {
            notice.reset(title, message);
        }
    }

    @Override public Object getToken() { return this; }
    @Override public int width() { return notice.width(); }
    @Override public int height() { return notice.height(); }
    @Override public Visibility render(GuiGraphics graphics, ToastComponent toasts, long elapsed) {
        return notice.render(graphics, toasts, elapsed);
    }

    static void notify(Minecraft client, Component title, Component message) {
        SystemToast.add(McClient.toastManager(client), PERIODIC_NOTIFICATION, title, message);
    }
}
