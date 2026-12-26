package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.Window;
import com.sun.jna.platform.win32.User32;
import com.sun.jna.platform.win32.WinDef.HWND;
import net.minecraft.util.Util;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.util.tinyfd.TinyFileDialogs;

import java.nio.IntBuffer;
import java.nio.file.Path;

import static org.lwjgl.glfw.GLFW.*;
import static org.lwjgl.glfw.GLFWNativeWin32.glfwGetWin32Window;

final class McWindow {
    private McWindow() {}

    static long hwnd(long w) { return glfwGetWin32Window(w); }
    static void show(long w) { glfwShowWindow(w); }
    static void hide(long w) { glfwHideWindow(w); }
    static void restore(long w, HWND hwnd, int command) { User32.INSTANCE.ShowWindow(hwnd, command); }
    static void maximize(long w) { glfwMaximizeWindow(w); }
    static boolean maximized(long w) { return glfwGetWindowAttrib(w, GLFW_MAXIMIZED) == GLFW_TRUE; }
    static boolean minimized(long w) { return glfwGetWindowAttrib(w, GLFW_ICONIFIED) == GLFW_TRUE; }
    static boolean focused(long w) { return glfwGetWindowAttrib(w, GLFW_FOCUSED) == GLFW_TRUE; }
    static void framebuffer(long w, IntBuffer x, IntBuffer y) { glfwGetFramebufferSize(w, x, y); }
    static void position(long w, IntBuffer x, IntBuffer y) { glfwGetWindowPos(w, x, y); }
    static void size(long w, IntBuffer x, IntBuffer y) { glfwGetWindowSize(w, x, y); }
    static void setPosition(long w, int x, int y) { glfwSetWindowPos(w, x, y); }
    static void setSize(long w, int x, int y) { glfwSetWindowSize(w, x, y); }
    static boolean fullscreen(Window window) { return window.isFullscreen(); }
    static void requestFullscreen(Window window, boolean value) {
        if (window.isFullscreen() != value) window.toggleFullScreen();
    }
    static NativeWindowMode.Bounds primaryDisplay() {
        long monitor = glfwGetPrimaryMonitor();
        var mode = monitor == 0 ? null : glfwGetVideoMode(monitor);
        return mode == null ? null : new NativeWindowMode.Bounds(0, 0, mode.width(), mode.height());
    }
    static void open(String url) { Util.getPlatform().openUri(url); }
    static void open(Path path) { Util.getPlatform().openUri(path.toUri()); }
    static Path selectZip(String title) {
        try (MemoryStack stack = MemoryStack.stackPush()) {
            String selected = TinyFileDialogs.tinyfd_openFileDialog(title, "",
                    stack.pointers(stack.UTF8("*.zip")), "VoxGlint renderer ZIP", false);
            return selected == null ? null : Path.of(selected);
        }
    }
}
