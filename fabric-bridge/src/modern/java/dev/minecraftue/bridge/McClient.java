package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.Window;
import com.mojang.blaze3d.platform.WindowEventHandler;
import net.minecraft.client.Minecraft;
import net.minecraft.network.chat.Component;
import net.minecraft.network.chat.ClickEvent;
import net.minecraft.client.gui.screens.Overlay;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.InactivityFpsLimit;
import net.minecraft.client.Options;
import net.minecraft.client.gui.components.toasts.ToastManager;

import java.util.Optional;

public final class McClient {
    private McClient() {}

    static long handle(Window window) { return window.handle(); }
    static Screen screen(Minecraft mc) { return mc.gui.screen(); }
    static Overlay overlay(Minecraft mc) { return mc.gui.overlay(); }
    static void setScreen(Minecraft mc, Screen screen) { mc.gui.setScreen(screen); }
    static ToastManager toastManager(Minecraft mc) { return mc.gui.toastManager(); }
    static void resize(WindowEventHandler events) { events.framebufferSizeChanged(); }
    static void refreshSurface(Minecraft mc) { mc.invalidateSurfaceConfiguration(); }

    private static final Optional<IdleLimit> IDLE = Optional.of(new IdleLimit() {
        public boolean enabled(Options options) {
            return options.inactivityFpsLimit().get() == InactivityFpsLimit.AFK;
        }
        public void enable(Options options, boolean enabled) {
            options.inactivityFpsLimit().set(enabled ? InactivityFpsLimit.AFK : InactivityFpsLimit.MINIMIZED);
        }
        public void input(Minecraft mc) { mc.getFramerateLimitTracker().onInputReceived(); }
    });
    static Optional<IdleLimit> idleLimit() { return IDLE; }
    static int inversionFlags(Minecraft mc) {
        return (mc.options.invertMouseX().get() ? ControlSharedMemory.FLAG_INVERT_X : 0)
                | (mc.options.invertMouseY().get() ? ControlSharedMemory.FLAG_INVERT_Y : 0);
    }
    static ClickEvent runCommand(String command) { return new ClickEvent.RunCommand(command); }
    public static boolean message(Minecraft mc, Component message) {
        if (mc.gui.hud == null) return false;
        mc.gui.hud.getChat().addClientSystemMessage(message);
        return true;
    }
}
