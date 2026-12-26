package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.InputConstants;
import com.mojang.blaze3d.platform.Window;
import com.mojang.logging.LogUtils;
import net.minecraft.client.KeyMapping;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.EditBox;
import net.minecraft.client.gui.components.MultiLineEditBox;
import net.minecraft.client.gui.components.events.ContainerEventHandler;
import net.minecraft.client.gui.components.events.GuiEventListener;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.inventory.AbstractSignEditScreen;
import net.minecraft.world.phys.BlockHitResult;
import net.minecraft.world.phys.HitResult;
import org.slf4j.Logger;

import java.util.BitSet;


/** Delivers UE input through Minecraft's keyboard, bindings and mouse look on the client thread. */
public final class RemoteControls {
    public static final RemoteControls INSTANCE = new RemoteControls();
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int GAMEPLAY = 1;
    private static final int SCREEN = 2;
    private static final int TEXT = 3;
    private static final int KEYBOARD = 4;

    private final BitSet heldKeys = new BitSet(BridgeWire.SCAN_CODES);
    private LocalTransport.Connection peer;
    private Window captureWindow;
    private int scene;
    private int capture;
    private int rejectedCapture;
    private int gameplayButtons;
    private Screen pointerScreen;
    private int pointerButtons;
    private boolean gameplayActive;
    private double dx;
    private double dy;
    private int lookSerial;

    private RemoteControls() {}

    static int inputMode(Minecraft minecraft) {
        if (McClient.overlay(minecraft) != null) {
            // Minecraft handles global shortcuts during an overlay and filters the other keys itself.
            return KEYBOARD;
        }
        Screen screen = McClient.screen(minecraft);
        if (screen != null) {
            GuiEventListener focused = screen.getFocused();
            while (focused instanceof ContainerEventHandler container) {
                focused = container.getFocused();
            }
            return focused instanceof EditBox || focused instanceof MultiLineEditBox
                    || screen instanceof AbstractSignEditScreen
                    || screen.children().stream().anyMatch(widget -> widget instanceof EditBox field && field.isFocused())
                    ? TEXT : SCREEN;
        }
        return acceptsGameplayInput(minecraft) ? GAMEPLAY : minecraft.player != null ? KEYBOARD : 0;
    }

    static boolean gameplayScreen(Minecraft minecraft) {
        return minecraft.player != null && minecraft.player.isAlive()
                && McClient.screen(minecraft) == null && McClient.overlay(minecraft) == null;
    }

    static boolean acceptsGameplayInput(Minecraft minecraft) {
        return !minecraft.isPaused() && gameplayScreen(minecraft);
    }

    public void beforeTick(Minecraft minecraft) {
        refresh(minecraft);
        if (gameplayActive) {
            boolean appliedShm = WorldBridge.INSTANCE.applyZeroLatencyLook(minecraft, capture, peer);
            if (!appliedShm && lookSerial != 0) {
                turn(minecraft);
            } else if (appliedShm) {
                dx = dy = 0;
                lookSerial = 0;
            }
        }
    }

    public void beforeRenderMouse(Minecraft minecraft) {
        refresh(minecraft);
        if (gameplayActive) {
            boolean appliedShm = WorldBridge.INSTANCE.applyZeroLatencyLook(minecraft, capture, peer);
            if (appliedShm) {
                dx = dy = 0;
                lookSerial = 0;
            } else {
                turn(minecraft);
            }
        }
    }

    private void refresh(Minecraft minecraft) {
        RenderModeController.INSTANCE.refreshRemoteFocus(minecraft);
        LocalTransport.Connection connection = WorldBridge.INSTANCE.inputConnection();
        if (connection != peer) {
            stop(minecraft);
            rejectedCapture = 0;
            peer = connection;
        }
        if (peer == null) {
            return;
        }
        WorldBridge.INSTANCE.deliverFileDrops(minecraft, peer);

        InputMailbox.Sample sample = peer.input.drain();
        if (scene != sample.scene()) {
            stop(minecraft);
            rejectedCapture = 0;
            scene = sample.scene();
        }
        if (sample.capture() == 0) {
            rejectedCapture = 0;
            stop(minecraft);
            return;
        }
        if (!sample.live()) {
            stop(minecraft);
            return;
        }
        if (hasLocalFocus(minecraft)) {
            revokeCapture(minecraft);
            return;
        }
        if (sample.capture() == rejectedCapture) {
            stop(minecraft);
            return;
        }
        if (capture != sample.capture()) {
            stop(minecraft);
            KeyMapping.releaseAll();
            captureWindow = minecraft.getWindow();
            capture = sample.capture();
            WorldBridge.INSTANCE.syncControlState(minecraft);
            LOGGER.info("Minecraft UE Bridge input captured ({})", Integer.toUnsignedString(capture));
        }

        for (InputMailbox.InputEvent event : sample.events()) {
            syncPointerScreen(minecraft);
            if (event.action() <= BridgeWire.CHARACTER) {
                dispatchKey(minecraft, event);
            } else {
                dispatchPointer(minecraft, event);
            }
            if (capture == 0) {
                return;
            }
        }
        syncPointerScreen(minecraft);
        boolean gameplay = acceptsGameplayInput(minecraft);
        if (!gameplay && gameplayActive) {
            ((RemoteMouse) minecraft.mouseHandler).minecraftUe$resetSmoothing();
        } else if (gameplay && !gameplayActive) {
            WorldBridge.INSTANCE.syncControlState(minecraft);
        }
        gameplayActive = gameplay;
        if (!gameplay) {
            clearGameplayButtons(minecraft);
        }
        if (gameplay) {
            dx += sample.mouseX();
            dy += sample.mouseY();
            if (sample.lookSerial() != 0) {
                lookSerial = sample.lookSerial();
            }
            if (gameplayButtons != 0 || dx != 0 || dy != 0 || !heldKeys.isEmpty()) {
                McClient.idleLimit().ifPresent(limit -> limit.input(minecraft));
            }
        } else {
            dx = dy = 0;
            lookSerial = 0;
        }
    }

    private void dispatchPointer(Minecraft minecraft, InputMailbox.InputEvent event) {
        RemoteMouse mouse = (RemoteMouse) minecraft.mouseHandler;
        int value = event.value();
        long window = McClient.handle(captureWindow);
        switch (event.action()) {
            case BridgeWire.POINTER_MOVE -> {
                if (pointerScreen != null) {
                    var timing = pointerButtons == 0 ? null : BridgeLatencyCapture.current(peer);
                    long eventId = hudHandlerBegin(timing, event.action());
                    mouse.minecraftUe$moveInScreen((short) (value >>> 16) / (double) BridgeWire.POINTER_SCALE,
                            (short) value / (double) BridgeWire.POINTER_SCALE);
                    hudHandlerEnd(timing, eventId, event.action());
                }
            }
            case BridgeWire.POINTER_DOWN, BridgeWire.POINTER_UP -> {
                var timing = BridgeLatencyCapture.current(peer);
                if (pointerScreen == null) {
                    if (timing != null) timing.event("hudInputNoScreen", 0, capture, event.action());
                    return;
                }
                int bit = 1 << value;
                boolean down = event.action() == BridgeWire.POINTER_DOWN;
                if (((pointerButtons & bit) != 0) != down) {
                    pointerButtons ^= bit;
                    long eventId = hudHandlerBegin(timing, event.action());
                    mouse.minecraftUe$button(window, McInput.button(value), McInput.modifiers(event.flags()), down);
                    hudHandlerEnd(timing, eventId, event.action());
                } else if (timing != null) {
                    timing.event("hudInputDuplicate", 0, capture, event.action());
                }
            }
            case BridgeWire.GAMEPLAY_DOWN, BridgeWire.GAMEPLAY_UP -> {
                if (!acceptsGameplayInput(minecraft)) {
                    return;
                }
                int bit = 1 << value;
                boolean down = event.action() == BridgeWire.GAMEPLAY_DOWN;
                if (((gameplayButtons & bit) != 0) != down) {
                    gameplayButtons ^= bit;
                    var timing = down ? BridgeLatencyCapture.current(peer) : null;
                    if (timing != null && minecraft.hitResult instanceof BlockHitResult hit && hit.getType() == HitResult.Type.BLOCK) {
                        timing.event("editButtonDown", timing.nextId(), hit.getBlockPos().asLong(), value);
                    }
                    mouse.minecraftUe$button(window, McInput.button(value), McInput.modifiers(event.flags()), down);
                }
            }
            case BridgeWire.SCROLL -> {
                boolean screen = (event.flags() & BridgeWire.SCROLL_SCREEN) != 0;
                if (screen ? pointerScreen != null : acceptsGameplayInput(minecraft)) {
                    var timing = screen ? BridgeLatencyCapture.current(peer) : null;
                    long eventId = hudHandlerBegin(timing, event.action());
                    float amount = Float.intBitsToFloat(value);
                    boolean horizontal = (event.flags() & BridgeWire.SCROLL_HORIZONTAL) != 0;
                    mouse.minecraftUe$scroll(window, horizontal ? McInput.horizontal(amount) : 0, horizontal ? 0 : amount);
                    hudHandlerEnd(timing, eventId, event.action());
                }
            }
            default -> { }
        }
    }

    private long hudHandlerBegin(BridgeLatencyCapture.Session timing, int action) {
        if (timing == null) return 0;
        long id = timing.nextId();
        timing.event("hudHandlerBegin", id, capture, action);
        return id;
    }

    private void hudHandlerEnd(BridgeLatencyCapture.Session timing, long id, int action) {
        if (timing != null) timing.event("hudHandlerEnd", id, capture, action);
    }

    private void syncPointerScreen(Minecraft minecraft) {
        Screen screen = McClient.overlay(minecraft) == null ? McClient.screen(minecraft) : null;
        if (screen != pointerScreen) {
            clearPointer(minecraft);
            pointerScreen = screen;
            if (screen != null) {
                clearGameplayButtons(minecraft);
            }
        }
    }

    private void clearPointer(Minecraft minecraft) {
        if (pointerButtons != 0) {
            ((RemoteMouse) minecraft.mouseHandler).minecraftUe$cancelScreenDrag(pointerScreen);
        }
        pointerButtons = 0;
        pointerScreen = null;
    }

    public boolean ownsPointer(Minecraft minecraft) {
        return capture != 0 && !hasLocalFocus(minecraft);
    }

    private void dispatchKey(Minecraft minecraft, InputMailbox.InputEvent event) {
        RemoteKeyboard keyboard = (RemoteKeyboard) minecraft.keyboardHandler;
        long window = McClient.handle(captureWindow);
        if (event.action() == BridgeWire.CHARACTER) {
            keyboard.minecraftUe$character(window, event.value());
            return;
        }
        var key = McInput.key(event.value(), event.flags());
        if (key == null) return; // Unmapped physical key, e.g. a media button with no game binding.
        if (key.key() >= 0) heldKeys.set(key.key(), event.action() != InputConstants.RELEASE);
        int action = event.action() == 2 ? InputConstants.REPEAT : event.action();
        McInput.dispatch(keyboard, window, action, key);
    }

    private void clearGameplayButtons(Minecraft minecraft) {
        if (gameplayButtons == 0 && !gameplayActive) {
            return;
        }
        for (int button = 0; button < BridgeWire.MOUSE_BUTTONS; button++) {
            if ((gameplayButtons & (1 << button)) != 0) {
                KeyMapping.set(InputConstants.Type.MOUSE.getOrCreate(McInput.button(button)), false);
            }
        }
        gameplayButtons = 0;
        ((RemoteMouse) minecraft.mouseHandler).minecraftUe$clearGameplayButtons();
    }

    private void turn(Minecraft minecraft) {
        ((RemoteMouse) minecraft.mouseHandler).minecraftUe$turn(dx, dy);
        if (lookSerial != 0) {
            peer.recordAppliedLook(capture, lookSerial);
            lookSerial = 0;
        }
        dx = dy = 0;
    }

    void disconnect(Minecraft minecraft) {
        stop(minecraft);
        peer = null;
        rejectedCapture = 0;
    }

    public void returnToMinecraft(Minecraft minecraft) {
        if (capture != 0 && hasLocalFocus(minecraft)) {
            revokeCapture(minecraft);
        }
    }

    void releaseForHandoff(Minecraft minecraft) {
        revokeCapture(minecraft);
        peer = null;
        KeyMapping.releaseAll();
        var mouse = (RemoteMouse) minecraft.mouseHandler;
        Screen screen = McClient.screen(minecraft);
        if (screen != null) mouse.minecraftUe$cancelScreenDrag(screen);
        mouse.minecraftUe$clearGameplayButtons();
        mouse.minecraftUe$resetSmoothing();
        ((RemoteKeyboard) minecraft.keyboardHandler).minecraftUe$resetDebugKeys();
    }

    private static boolean hasLocalFocus(Minecraft minecraft) {
        // Minecraft's cached flag starts true even if its window was opened in the background.
        return !BridgePresentation.isHidden()
                && McWindow.focused(McClient.handle(minecraft.getWindow()));
    }

    private void revokeCapture(Minecraft minecraft) {
        if (capture != 0) {
            rejectedCapture = capture;
            stop(minecraft);
        }
    }

    private void stop(Minecraft minecraft) {
        if (capture == 0) {
            return;
        }
        LOGGER.info("Minecraft UE Bridge input released ({})", Integer.toUnsignedString(capture));
        clearPointer(minecraft);
        clearGameplayButtons(minecraft);
        capture = 0;
        captureWindow = null;
        heldKeys.clear();
        gameplayActive = false;
        dx = dy = 0;
        lookSerial = 0;
        KeyMapping.releaseAll();
        ((RemoteKeyboard) minecraft.keyboardHandler).minecraftUe$resetDebugKeys();
        ((RemoteMouse) minecraft.mouseHandler).minecraftUe$resetSmoothing();
    }

    public boolean isGameplayActive() {
        return gameplayActive;
    }

    public Boolean keyDown(int key) { return keyDown(captureWindow, key); }

    public Boolean keyDown(Window window, int key) {
        if (captureWindow != null && window == captureWindow) {
            return key >= 0 && key < BridgeWire.SCAN_CODES && heldKeys.get(key);
        }
        return RenderModeController.INSTANCE.blocksNativeInput() ? Boolean.FALSE : null;
    }
}
