package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.Window;
import com.sun.jna.platform.win32.Shell32;
import com.sun.jna.platform.win32.User32;
import com.sun.jna.platform.win32.WinDef.HWND;
import net.minecraft.client.Minecraft;

import java.io.IOException;
import java.nio.IntBuffer;
import java.nio.file.Path;

import static org.lwjgl.sdl.SDLError.SDL_GetError;
import static org.lwjgl.sdl.SDLProperties.SDL_GetPointerProperty;
import static org.lwjgl.sdl.SDLVideo.*;

final class McWindow {
    private McWindow() {}

    static long hwnd(long w) {
        long nativeHandle = SDL_GetPointerProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_WIN32_HWND_POINTER, 0L);
        if (nativeHandle == 0L) throw new IllegalStateException("SDL Win32 HWND unavailable: " + SDL_GetError());
        return nativeHandle;
    }

    static void show(long w) { check(SDL_ShowWindow(w), "show"); }
    static void hide(long w) { check(SDL_HideWindow(w), "hide"); }
    static void restore(long w, HWND hwnd, int command) {
        // Update SDL's hidden flag as well as the Win32 visibility state.
        show(w);
        User32.INSTANCE.ShowWindow(hwnd, command);
    }
    static void maximize(long w) { check(SDL_MaximizeWindow(w), "maximize"); }
    static boolean maximized(long w) { return (SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED) != 0; }
    static boolean minimized(long w) { return (SDL_GetWindowFlags(w) & SDL_WINDOW_MINIMIZED) != 0; }
    static boolean focused(long w) { return (SDL_GetWindowFlags(w) & SDL_WINDOW_INPUT_FOCUS) != 0; }
    static void framebuffer(long w, IntBuffer x, IntBuffer y) { check(SDL_GetWindowSizeInPixels(w, x, y), "drawable size"); }
    static void position(long w, IntBuffer x, IntBuffer y) { check(SDL_GetWindowPosition(w, x, y), "position"); }
    static void size(long w, IntBuffer x, IntBuffer y) { check(SDL_GetWindowSize(w, x, y), "size"); }
    static void setPosition(long w, int x, int y) { check(SDL_SetWindowPosition(w, x, y), "move"); }
    static void setSize(long w, int x, int y) { check(SDL_SetWindowSize(w, x, y), "resize"); }
    static boolean fullscreen(Window window) { return Minecraft.getInstance().options.fullscreen().get(); }
    static void requestFullscreen(Window window, boolean value) { window.setFullscreen(value); }
    static NativeWindowMode.Bounds primaryDisplay() {
        var mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
        return mode == null ? null : new NativeWindowMode.Bounds(0, 0, mode.w(), mode.h());
    }
    private static void check(boolean ok, String operation) {
        if (!ok) throw new IllegalStateException("SDL window " + operation + ": " + SDL_GetError());
    }
    static void open(Path path) { open(path.toAbsolutePath().toString()); }
    static void open(String target) {
        var result = Shell32.INSTANCE.ShellExecute(null, "open", target, null, null, 1);
        if (result.longValue() <= 32) throw new IllegalStateException("Unable to open " + target);
    }
    static Path selectZip(String title) throws IOException { return Win32ZipPicker.select(title); }
}
