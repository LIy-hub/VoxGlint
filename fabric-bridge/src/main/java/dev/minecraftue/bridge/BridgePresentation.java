package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.Window;
import com.mojang.blaze3d.platform.WindowEventHandler;
import com.mojang.logging.LogUtils;
import com.sun.jna.Native;
import com.sun.jna.Platform;
import com.sun.jna.Pointer;
import dev.minecraftue.bridge.RenderHandoff.CandidateWindow;
import com.sun.jna.platform.win32.User32;
import com.sun.jna.platform.win32.WinDef.HWND;
import com.sun.jna.platform.win32.WinUser.GUITHREADINFO;
import com.sun.jna.ptr.IntByReference;
import com.sun.jna.win32.StdCallLibrary;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.LoadingOverlay;
import net.minecraft.client.gui.screens.TitleScreen;
import org.lwjgl.system.MemoryStack;
import org.slf4j.Logger;

import static com.sun.jna.platform.win32.WinUser.SW_HIDE;
import static com.sun.jna.platform.win32.WinUser.SW_SHOWNA;
import static com.sun.jna.platform.win32.WinUser.SW_SHOWNOACTIVATE;

public final class BridgePresentation {
    private static final boolean LEGACY_SINGLE_WINDOW = (Platform.isWindows() || Platform.isMac()) && !RendererProcess.OFFSCREEN
            && !RendererProcess.autostartEnabled() && Boolean.getBoolean("minecraftue.singleWindow");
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
    private static WindowPlacement nativePlacement;
    private static boolean restoreNativeMode;
    private static boolean pendingNativeMode;
    private static boolean pendingNativeMaximize;

    private record WindowPlacement(NativeWindowMode.Bounds bounds, boolean maximized) {}

    record NativeRecovery(boolean drawable, boolean minimized, String rendererObstruction) {
        boolean rendererClear() { return rendererObstruction == null; }
    }

    private BridgePresentation() {}

    private interface WindowActivation extends StdCallLibrary {
        WindowActivation INSTANCE = Native.load("user32", WindowActivation.class);

        boolean EnableWindow(HWND window, boolean enable);
        boolean ShowWindowAsync(HWND window, int command);
        boolean IsIconic(HWND window);
    }

    private interface WindowComposition extends StdCallLibrary {
        WindowComposition INSTANCE = Native.load("dwmapi", WindowComposition.class);
        int DWMWA_CLOAKED = 14;

        int DwmGetWindowAttribute(HWND window, int attribute, IntByReference value, int bytes);
    }

    public static boolean legacySingleWindow() {
        return LEGACY_SINGLE_WINDOW;
    }

    static boolean wantsSingleWindow() {
        return LEGACY_SINGLE_WINDOW || RenderModeController.INSTANCE.managesWindow();
    }

    public static void start(long window) {
        if (RendererProcess.OFFSCREEN) {
            McWindow.hide(window);
            LOGGER.info("Minecraft UE Bridge started with the native window hidden for offscreen rendering");
        } else if (!(LEGACY_SINGLE_WINDOW && Platform.isMac())) {
            McWindow.show(window);
        }
        WorldBridge.INSTANCE.start();
    }

    static void updateStartupScreen(Minecraft minecraft, LocalTransport transport) {
        if (!LEGACY_SINGLE_WINDOW || Platform.isMac()) {
            return;
        }
        var overlay = McClient.overlay(minecraft);
        if (!startupReady && !startupScreenShown && McClient.screen(minecraft) instanceof TitleScreen title
                && (overlay == null || overlay instanceof LoadingOverlay)) {
            startupScreenShown = true;
            McClient.setScreen(minecraft, new VoxGlintLoadingScreen(title, () -> {
                transport.close();
                restoreNativeModeOnNextFrame();
            }));
        }
        if (McClient.screen(minecraft) instanceof VoxGlintLoadingScreen loading) {
            loading.updateLegacy(transport, hidden);
        }
    }

    static boolean canCapture(Minecraft minecraft) {
        if (LEGACY_SINGLE_WINDOW && !startupReady) {
            boolean initialGuiReady = McClient.screen(minecraft) instanceof VoxGlintLoadingScreen loading
                    ? loading.canCapture() : McClient.screen(minecraft) instanceof TitleScreen;
            startupReady = McClient.overlay(minecraft) == null
                    && (initialGuiReady || RemoteControls.acceptsGameplayInput(minecraft));
        }
        return !LEGACY_SINGLE_WINDOW || startupReady;
    }

    static void restoreNativeModeOnNextFrame() {
        restoreNativeMode = true;
    }

    static void beforeFrame(Minecraft minecraft) {
        if (restoreNativeMode) {
            restoreNativeMode = false;
            syncNativeFramebuffer(minecraft);
        }
    }

    private static void syncNativeFramebuffer(Minecraft minecraft) {
        Window window = minecraft.getWindow();
        ((NativeWindowMode) (Object) window).minecraftUe$syncNativeFullscreen(McWindow.fullscreen(window));
        try (MemoryStack stack = MemoryStack.stackPush()) {
            var width = stack.mallocInt(1);
            var height = stack.mallocInt(1);
            McWindow.framebuffer(McClient.handle(window), width, height);
            if (width.get(0) > 0 && height.get(0) > 0) {
                resizeFramebuffer(window, minecraft, width.get(0), height.get(0));
            }
        }
    }

    static void update(Minecraft minecraft, LocalTransport.Connection connection) {
        if (!LEGACY_SINGLE_WINDOW) {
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
            hidden = true;
        }
        if (connection != null && connection.presentingWindow != 0) {
            disconnectedAt = 0;
            updateFramebuffer(window, minecraft, connection.viewport, now);
        } else if (disconnectedAt == 0) {
            resizeTarget = confirmedViewport = null;
            disconnectedAt = now;
        } else if (now - disconnectedAt >= RECONNECT_TIMEOUT && minecraft.isRunning()) {
            LOGGER.warn("Minecraft UE Bridge viewer did not reconnect; saving and stopping the client");
            minecraft.stop();
        }
    }

    static RenderHandoff.Focus foreground(Minecraft minecraft, long viewerHandle, long rendererPid) {
        HWND foreground = User32.INSTANCE.GetForegroundWindow();
        if (foreground == null || foreground.getPointer() == null) return RenderHandoff.Focus.UNKNOWN;
        if (nativeHwnd(minecraft).equals(foreground)) return RenderHandoff.Focus.MINECRAFT;
        if ((viewerHandle == 0 || hwnd(viewerHandle).equals(foreground)) && ownedBy(foreground, rendererPid)) {
            return RenderHandoff.Focus.RENDERER;
        }
        return RenderHandoff.Focus.OTHER;
    }

    static void saveNativeWindow(Minecraft minecraft) {
        Window window = minecraft.getWindow();
        if (McWindow.minimized(McClient.handle(window))) {
            nativePlacement = null;
            return;
        }
        nativePlacement = snapshot(window);
        NativeWindowMode.Bounds bounds = nativePlacement.bounds();
        LOGGER.info("VoxGlint saved the native Minecraft window ({}x{} at {},{}, fullscreen={}, maximized={})",
                bounds.width(), bounds.height(), bounds.x(), bounds.y(), McWindow.fullscreen(window), nativePlacement.maximized());
    }

    static CandidateWindow inspectCandidate(long viewerHandle, long rendererPid) {
        User32 windows = User32.INSTANCE;
        HWND viewer = hwnd(viewerHandle);
        if (viewerHandle == 0 || !windows.IsWindow(viewer)) return CandidateWindow.MISSING;
        if (!ownedBy(viewer, rendererPid)) return CandidateWindow.WRONG_PROCESS;
        if (!windows.IsWindowVisible(viewer) || isCloaked(viewer)) return CandidateWindow.INVISIBLE;
        if (!windows.IsWindowEnabled(viewer)) return CandidateWindow.DISABLED;
        if (WindowActivation.INSTANCE.IsIconic(viewer)) return CandidateWindow.MINIMIZED;
        return CandidateWindow.VALID;
    }

    static boolean requestRendererForeground(Minecraft minecraft, long viewerHandle, long rendererPid) {
        return inspectCandidate(viewerHandle, rendererPid) == CandidateWindow.VALID
                && foreground(minecraft, viewerHandle, rendererPid) == RenderHandoff.Focus.MINECRAFT
                && User32.INSTANCE.SetForegroundWindow(hwnd(viewerHandle));
    }

    static boolean takeManagedWindow(Minecraft minecraft, long viewerHandle, long rendererPid) {
        if (inspectCandidate(viewerHandle, rendererPid) != CandidateWindow.VALID
                || foreground(minecraft, viewerHandle, rendererPid) != RenderHandoff.Focus.RENDERER) return false;
        Window window = minecraft.getWindow();
        HWND nativeWindow = nativeHwnd(minecraft);
        ((NativeWindowMode) (Object) window).minecraftUe$syncNativeFullscreen(false);
        // Treat partial hide or disable as interrupted native presentation so rollback repairs both.
        hidden = true;
        McWindow.hide(McClient.handle(window));
        WindowActivation.INSTANCE.EnableWindow(nativeWindow, false);
        User32 windows = User32.INSTANCE;
        return !windows.IsWindowVisible(nativeWindow) && !windows.IsWindowEnabled(nativeWindow)
                && foreground(minecraft, viewerHandle, rendererPid) == RenderHandoff.Focus.RENDERER;
    }

    static void updateManagedFramebuffer(Minecraft minecraft, LocalTransport.Connection connection) {
        if (hidden && connection != null) {
            updateFramebuffer(minecraft.getWindow(), minecraft, connection.viewport, System.nanoTime());
        }
    }

    static void restoreNativeWindow(Minecraft minecraft, boolean needsRepair) {
        WindowPlacement placement = nativePlacement;
        nativePlacement = null;
        resizeTarget = confirmedViewport = null;
        if (!hidden && !needsRepair) {
            return;
        }
        Window window = minecraft.getWindow();
        long handle = McClient.handle(window);
        User32 windows = User32.INSTANCE;
        HWND nativeWindow = nativeHwnd(minecraft);
        boolean wasHidden = hidden;
        hidden = false;
        WindowActivation.INSTANCE.EnableWindow(nativeWindow, true);
        if (wasHidden && placement != null && !placement.maximized()) {
            NativeWindowMode.Bounds bounds = placement.bounds();
            if (bounds.width() > 0 && bounds.height() > 0) {
                McWindow.setPosition(handle, bounds.x(), bounds.y());
                McWindow.setSize(handle, bounds.width(), bounds.height());
            }
        }
        if (wasHidden || !windows.IsWindowVisible(nativeWindow)) {
            McWindow.restore(handle, nativeWindow, wasHidden && WindowActivation.INSTANCE.IsIconic(nativeWindow)
                    ? SW_SHOWNOACTIVATE : SW_SHOWNA);
        }
        pendingNativeMode |= wasHidden && McWindow.fullscreen(window);
        pendingNativeMaximize |= wasHidden && placement != null && placement.maximized();
        applyDeferredNativeMode(minecraft);
        syncNativeSize(minecraft);
        McClient.refreshSurface(minecraft);
    }

    static boolean requestNativeForeground(Minecraft minecraft, long viewerHandle, long rendererPid) {
        return foreground(minecraft, viewerHandle, rendererPid) == RenderHandoff.Focus.RENDERER
                && User32.INSTANCE.SetForegroundWindow(nativeHwnd(minecraft));
    }

    static void requestRendererHide(long viewerHandle, long rendererPid) {
        HWND viewer = managedWindow(viewerHandle, rendererPid);
        if (viewer != null) WindowActivation.INSTANCE.ShowWindowAsync(viewer, SW_HIDE);
    }

    static void applyDeferredNativeMode(Minecraft minecraft) {
        if (!(pendingNativeMode || pendingNativeMaximize) || hidden
                || !nativeHwnd(minecraft).equals(User32.INSTANCE.GetForegroundWindow())) return;
        Window window = minecraft.getWindow();
        if (pendingNativeMode) ((NativeWindowMode) (Object) window).minecraftUe$syncNativeFullscreen(McWindow.fullscreen(window));
        if (pendingNativeMaximize && !McWindow.fullscreen(window)
                && !McWindow.maximized(McClient.handle(window))) McWindow.maximize(McClient.handle(window));
        pendingNativeMode = pendingNativeMaximize = false;
        syncNativeSize(minecraft);
        McClient.refreshSurface(minecraft);
    }

    private static void syncNativeSize(Minecraft minecraft) {
        Window window = minecraft.getWindow();
        try (MemoryStack stack = MemoryStack.stackPush()) {
            var width = stack.mallocInt(1);
            var height = stack.mallocInt(1);
            McWindow.framebuffer(McClient.handle(window), width, height);
            if (width.get(0) > 0 && height.get(0) > 0) {
                resizeFramebuffer(window, minecraft, width.get(0), height.get(0));
            }
        }
    }

    static NativeRecovery nativeRecovery(Minecraft minecraft, long rendererPid) {
        var window = minecraft.getWindow();
        HWND nativeWindow = nativeHwnd(minecraft);
        User32 windows = User32.INSTANCE;
        boolean minimized = WindowActivation.INSTANCE.IsIconic(nativeWindow);
        boolean drawable = !hidden && !minimized && windows.IsWindowVisible(nativeWindow)
                && windows.IsWindowEnabled(nativeWindow) && window.getWidth() > 0 && window.getHeight() > 0;
        return new NativeRecovery(drawable, minimized, rendererObstruction(rendererPid));
    }

    private static String rendererObstruction(long rendererPid) {
        if (rendererPid <= 0) return null;
        User32 windows = User32.INSTANCE;
        if (ownedBy(windows.GetForegroundWindow(), rendererPid)) return "renderer-still-foreground";
        String[] blocker = new String[1];
        boolean complete = windows.EnumWindows((handle, data) -> {
            var pid = new IntByReference();
            int thread = windows.GetWindowThreadProcessId(handle, pid);
            if (thread == 0 || Integer.toUnsignedLong(pid.getValue()) != rendererPid) return true;
            if (windows.IsWindowVisible(handle) && !isCloaked(handle)) {
                blocker[0] = "renderer-window-still-visible";
                return false;
            }
            var info = new GUITHREADINFO();
            if (!windows.GetGUIThreadInfo(thread, info) && windows.IsWindow(handle)) {
                blocker[0] = "renderer-capture-unverified";
                return false;
            }
            if (ownedBy(info.hwndCapture, rendererPid)) {
                blocker[0] = "renderer-still-capturing";
                return false;
            }
            return true;
        }, null);
        return blocker[0] != null || complete ? blocker[0] : "renderer-windows-unverified";
    }

    private static boolean isCloaked(HWND window) {
        var value = new IntByReference();
        return WindowComposition.INSTANCE.DwmGetWindowAttribute(window, WindowComposition.DWMWA_CLOAKED,
                value, Integer.BYTES) == 0 && value.getValue() != 0;
    }

    private static WindowPlacement snapshot(Window window) {
        long handle = McClient.handle(window);
        if (McWindow.fullscreen(window)) {
            return new WindowPlacement(((NativeWindowMode) (Object) window).minecraftUe$windowedBounds(), false);
        }
        boolean maximized = McWindow.maximized(handle);
        try (MemoryStack stack = MemoryStack.stackPush()) {
            var x = stack.mallocInt(1);
            var y = stack.mallocInt(1);
            var width = stack.mallocInt(1);
            var height = stack.mallocInt(1);
            McWindow.position(handle, x, y);
            McWindow.size(handle, width, height);
            return new WindowPlacement(new NativeWindowMode.Bounds(x.get(0), y.get(0), width.get(0), height.get(0)),
                    maximized);
        }
    }

    private static HWND managedWindow(long window, long pid) {
        if (window == 0 || pid <= 0) {
            return null;
        }
        HWND handle = hwnd(window);
        return ownedBy(handle, pid) ? handle : null;
    }

    private static boolean ownedBy(HWND handle, long pid) {
        if (handle == null || handle.getPointer() == null || pid <= 0) return false;
        IntByReference owner = new IntByReference();
        return User32.INSTANCE.GetWindowThreadProcessId(handle, owner) != 0
                && Integer.toUnsignedLong(owner.getValue()) == pid;
    }

    private static HWND nativeHwnd(Minecraft minecraft) {
        return hwnd(McWindow.hwnd(McClient.handle(minecraft.getWindow())));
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
            McWindow.hide(McClient.handle(window));
            LOGGER.info("Minecraft UE Bridge handed off presentation; native window hidden");
            return true;
        }
        User32 windows = User32.INSTANCE;
        HWND viewer = hwnd(viewerHandle);
        if (!windows.IsWindowVisible(viewer) || !windows.IsWindowEnabled(viewer)) {
            pendingFocusViewer = null;
            return false;
        }

        HWND nativeWindow = hwnd(McWindow.hwnd(McClient.handle(window)));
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
        McWindow.hide(McClient.handle(window));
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
            // The hidden native surface can report 0x0 while Minecraft renders into an offscreen target.
            // Resize that target through Minecraft's framebuffer callback using the UE viewport size.
            resizeFramebuffer(window, windowEvents, viewport.packedSize() >>> 16, viewport.packedSize() & 0xffff);
        }
        confirmedViewport = viewport;
    }

    private static void resizeFramebuffer(Window window, WindowEventHandler windowEvents, int width, int height) {
        if (window.getWidth() != width || window.getHeight() != height) {
            window.setWidth(width);
            window.setHeight(height);
            McClient.resize(windowEvents);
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

    public static boolean isHidden() { return RendererProcess.OFFSCREEN || hidden; }
}
