package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.Window;
import com.mojang.blaze3d.platform.WindowEventHandler;
import com.mojang.logging.LogUtils;
import com.sun.jna.Native;
import com.sun.jna.Platform;
import com.sun.jna.Pointer;
import com.sun.jna.platform.win32.User32;
import com.sun.jna.platform.win32.WinDef.HWND;
import com.sun.jna.win32.StdCallLibrary;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.LoadingOverlay;
import net.minecraft.client.gui.screens.TitleScreen;
import org.lwjgl.system.MemoryStack;
import org.slf4j.Logger;

import static org.lwjgl.glfw.GLFW.*;
import static org.lwjgl.glfw.GLFWNativeWin32.glfwGetWin32Window;

public final class BridgePresentation {
    public static final boolean REQUESTED = (Platform.isWindows() || Platform.isMac()) && !RendererProcess.OFFSCREEN
            && Boolean.parseBoolean(System.getProperty("minecraftue.singleWindow",
                    Boolean.toString(RendererProcess.INSTANCE.enabled())));
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final long RECONNECT_TIMEOUT = 20_000_000_000L;
    private static final long RESIZE_SETTLE_TIME = 100_000_000L;
    private static final long VIEWER_PID = Long.getLong("minecraftue.viewerPid", 0L);
    private static long nextViewerCheck;
    private static final long FOCUS_HANDOFF_TIMEOUT = 500_000_000L;
    private static long disconnectedAt;
    private static long resizeAt;
    private static LocalTransport.Viewport resizeTarget;
    private static volatile LocalTransport.Viewport confirmedViewport;
    private static HWND pendingFocusViewer;
    private static long focusRequestedAt;
    private static volatile boolean hidden;
    private static boolean startupReady;
    private static boolean startupScreenShown;
    private static boolean restoreNativeMode;
    private static LocalTransport.Connection handedOffConnection;

    private BridgePresentation() {}

    private interface WindowActivation extends StdCallLibrary {
        WindowActivation INSTANCE = Native.load("user32", WindowActivation.class);

        boolean EnableWindow(HWND window, boolean enable);
    }

    public static void start(long window) {
        if (RendererProcess.OFFSCREEN) {
            LOGGER.info("Minecraft UE Bridge started with the native window hidden for offscreen rendering");
        } else if (!(REQUESTED && Platform.isMac())) {
            glfwShowWindow(window);
        }
        WorldBridge.INSTANCE.start();
    }

    static void updateStartupScreen(Minecraft minecraft, LocalTransport transport) {
        if (!REQUESTED || Platform.isMac()) {
            return;
        }
        var overlay = minecraft.gui.overlay();
        if (!startupReady && !startupScreenShown && minecraft.gui.screen() instanceof TitleScreen title
                && (overlay == null || overlay instanceof LoadingOverlay)) {
            startupScreenShown = true;
            minecraft.gui.setScreen(new VoxGlintLoadingScreen(title, transport));
        }
        if (minecraft.gui.screen() instanceof VoxGlintLoadingScreen loading) {
            loading.update(hidden);
        }
    }

    static boolean canCapture(Minecraft minecraft) {
        if (REQUESTED && !startupReady) {
            boolean initialGuiReady = minecraft.gui.screen() instanceof VoxGlintLoadingScreen loading
                    ? loading.canCapture() : minecraft.gui.screen() instanceof TitleScreen;
            startupReady = minecraft.gui.overlay() == null
                    && (initialGuiReady || RemoteControls.acceptsGameplayInput(minecraft));
        }
        return !REQUESTED || startupReady;
    }

    static void restoreNativeModeOnNextFrame() {
        restoreNativeMode = true;
    }

    static void beforeFrame(Minecraft minecraft, LocalTransport transport) {
        LocalTransport.Connection active = transport.current();
        // The worker publishes Close before clearing the connection. Read them in that order.
        if (transport.takeCloseRequest() && isHidden()) {
            minecraft.stop();
            return;
        }
        if (!minecraft.isRunning()) {
            return;
        }
        if (restoreNativeMode) {
            restoreNativeMode = false;
            syncNativeFramebuffer(minecraft);
        }
        RendererProcess renderer = RendererProcess.INSTANCE;
        if (hidden && renderer.enabled() && active != handedOffConnection) {
            Window window = minecraft.getWindow();
            HWND nativeWindow = hwnd(glfwGetWin32Window(window.handle()));
            HWND foreground = User32.INSTANCE.GetForegroundWindow();
            boolean viewerHadFocus = hwnd(handedOffConnection.presentingWindow).equals(foreground);
            renderer.markDisconnected();
            transport.close();
            RemoteControls.INSTANCE.disconnect(minecraft);
            UiCapture.INSTANCE.setConnection(null);
            handedOffConnection = null;
            pendingFocusViewer = null;
            resizeTarget = confirmedViewport = null;
            hidden = false;
            WindowActivation.INSTANCE.EnableWindow(nativeWindow, true);
            glfwShowWindow(window.handle());
            syncNativeFramebuffer(minecraft);
            if (viewerHadFocus) {
                User32.INSTANCE.SetForegroundWindow(nativeWindow);
            }
            LOGGER.warn("VoxGlint renderer disconnected; restored the native Minecraft window");
            RendererSetupScreen.showRestoredNotice(minecraft);
        }
    }

    private static void syncNativeFramebuffer(Minecraft minecraft) {
        Window window = minecraft.getWindow();
        ((NativeWindowMode) (Object) window).minecraftUe$syncNativeFullscreen(window.isFullscreen());
        try (MemoryStack stack = MemoryStack.stackPush()) {
            var width = stack.mallocInt(1);
            var height = stack.mallocInt(1);
            glfwGetFramebufferSize(window.handle(), width, height);
            if (width.get(0) > 0 && height.get(0) > 0) {
                resizeFramebuffer(window, minecraft, width.get(0), height.get(0));
            }
        }
    }

    static void update(Minecraft minecraft, LocalTransport.Connection connection) {
        if (!REQUESTED) {
            return;
        }
        long now = System.nanoTime();
        if (!hidden && VIEWER_PID > 0 && now - nextViewerCheck >= 0) {
            nextViewerCheck = now + 1_000_000_000L;
            if (ProcessHandle.of(VIEWER_PID).filter(ProcessHandle::isAlive).isEmpty()) {
                LOGGER.error("UE window closed before presentation handoff. Stopping the background client.");
                minecraft.stop();
                return;
            }
        }
        Window window = minecraft.getWindow();
        if (!hidden) {
            long viewerHandle = startupReady && connection != null && connection.viewport.generation() != 0
                    ? connection.presentingWindow : 0;
            if (!handOffWindow(window, viewerHandle, now)) {
                return;
            }
            handedOffConnection = connection;
            hidden = true;
        }
        if (connection != null && connection.presentingWindow != 0) {
            disconnectedAt = 0;
            updateFramebuffer(window, minecraft, connection.viewport, now);
        } else if (RendererProcess.INSTANCE.enabled()) {
            // Managed recovery checks the TCP session identity at the start of each frame.
            return;
        } else if (disconnectedAt == 0) {
            resizeTarget = confirmedViewport = null;
            disconnectedAt = now;
        } else if (now - disconnectedAt >= RECONNECT_TIMEOUT && minecraft.isRunning()) {
            LOGGER.warn("Minecraft UE Bridge viewer did not reconnect; saving and stopping the client");
            minecraft.stop();
        }
    }

    private static HWND hwnd(long handle) {
        return new HWND(Pointer.createConstant(handle));
    }

    private static boolean handOffWindow(Window window, long viewerHandle, long now) {
        if (viewerHandle == 0) {
            pendingFocusViewer = null;
            return false;
        }
        if (Platform.isMac()) {
            ((NativeWindowMode) (Object) window).minecraftUe$syncNativeFullscreen(false);
            glfwHideWindow(window.handle());
            LOGGER.info("Minecraft UE Bridge handed off presentation; native window hidden");
            return true;
        }
        User32 windows = User32.INSTANCE;
        HWND viewer = hwnd(viewerHandle);
        if (!windows.IsWindowVisible(viewer) || !windows.IsWindowEnabled(viewer)) {
            pendingFocusViewer = null;
            return false;
        }

        HWND nativeWindow = hwnd(glfwGetWin32Window(window.handle()));
        HWND foreground = windows.GetForegroundWindow();
        if (!viewer.equals(pendingFocusViewer)) {
            if (nativeWindow.equals(foreground) && windows.SetForegroundWindow(viewer)) {
                // Windows activates the other process asynchronously. Hiding Minecraft can activate a different window.
                pendingFocusViewer = viewer;
                focusRequestedAt = now;
                return false;
            }
        } else if ((foreground == null || nativeWindow.equals(foreground))
                && now - focusRequestedAt < FOCUS_HANDOFF_TIMEOUT) {
            return false;
        }

        pendingFocusViewer = null;
        ((NativeWindowMode) (Object) window).minecraftUe$syncNativeFullscreen(false);
        glfwHideWindow(window.handle());
        WindowActivation.INSTANCE.EnableWindow(nativeWindow, false);
        LOGGER.info("Minecraft UE Bridge handed off presentation; native window hidden (UE foreground: {})",
                viewer.equals(windows.GetForegroundWindow()));
        return true;
    }

    private static void updateFramebuffer(Window window, WindowEventHandler windowEvents, LocalTransport.Viewport viewport, long now) {
        if (resizeTarget != viewport) {
            resizeAt = resizeTarget == null ? now : now + RESIZE_SETTLE_TIME;
            resizeTarget = viewport;
        }
        if (viewport.generation() == 0) {
            confirmedViewport = null;
            return;
        }
        if (!viewport.matches(window.getWidth(), window.getHeight())) {
            confirmedViewport = null;
            if (now - resizeAt < 0) {
                return;
            }
            // The hidden GLFW surface can report 0x0 while Minecraft renders into an offscreen target.
            // Resize that target through Minecraft's framebuffer callback using the UE viewport size.
            resizeFramebuffer(window, windowEvents, viewport.packedSize() >>> 16, viewport.packedSize() & 0xffff);
        }
        confirmedViewport = viewport;
    }

    private static void resizeFramebuffer(Window window, WindowEventHandler windowEvents, int width, int height) {
        if (window.getWidth() != width || window.getHeight() != height) {
            window.setWidth(width);
            window.setHeight(height);
            windowEvents.framebufferSizeChanged();
        }
    }

    static int viewportGeneration(LocalTransport.Connection connection, int width, int height) {
        LocalTransport.Viewport viewport = confirmedViewport;
        return viewport != null && viewport == connection.viewport && viewport.matches(width, height)
                ? viewport.generation() : 0;
    }

    static boolean hasHandedOff(LocalTransport.Connection connection) {
        return hidden && connection.presentingWindow != 0;
    }

    static boolean hasHandedOff() { return hidden; }

    public static boolean isHidden() { return RendererProcess.OFFSCREEN || hidden; }
}
