package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.Window;
import com.mojang.blaze3d.platform.WindowEventHandler;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.toasts.ToastComponent;
import net.minecraft.client.gui.screens.Overlay;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.ClickEvent;
import net.minecraft.network.chat.Component;

import java.util.Optional;

public final class McClient {
    private McClient() {}

    static long handle(Window window) { return window.getWindow(); }
    static Screen screen(Minecraft mc) { return mc.screen; }
    static Overlay overlay(Minecraft mc) { return mc.getOverlay(); }
    static void setScreen(Minecraft mc, Screen screen) { mc.setScreen(screen); }
    static ToastComponent toastManager(Minecraft mc) { return mc.getToasts(); }
    static void resize(WindowEventHandler events) { events.resizeDisplay(); }
    static void refreshSurface(Minecraft mc) { mc.resizeDisplay(); }
    // Vanilla has no AFK limiter option or input timer in this renderer generation.
    static Optional<IdleLimit> idleLimit() { return Optional.empty(); }
    static int inversionFlags(Minecraft mc) {
        return mc.options.invertYMouse().get() ? ControlSharedMemory.FLAG_INVERT_Y : 0;
    }
    static ClickEvent runCommand(String command) { return new ClickEvent(ClickEvent.Action.RUN_COMMAND, command); }
    public static boolean message(Minecraft mc, Component message) {
        if (mc.gui == null) return false;
        mc.gui.getChat().addMessage(message);
        return true;
    }
}
