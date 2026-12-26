package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.InputConstants;

import static org.lwjgl.sdl.SDLKeyboard.SDL_GetKeyFromScancode;
import static org.lwjgl.sdl.SDLKeycode.*;
import static org.lwjgl.sdl.SDLScancode.*;

/** Convert the v30 Windows set-1 physical keys to SDL USB usage IDs, independent of keyboard layout. */
final class McInput {
    private McInput() {}
    private static final int[] SCAN = new int[BridgeWire.SCAN_CODES];
    static {
        // The index in each row is the low byte of the Windows make code.
        row(0x01, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
                SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9,
                SDL_SCANCODE_0, SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_BACKSPACE,
                SDL_SCANCODE_TAB);
        row(0x10, SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R, SDL_SCANCODE_T,
                SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_P,
                SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET, SDL_SCANCODE_RETURN, SDL_SCANCODE_LCTRL,
                SDL_SCANCODE_A, SDL_SCANCODE_S);
        row(0x20, SDL_SCANCODE_D, SDL_SCANCODE_F, SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_J,
                SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_APOSTROPHE,
                SDL_SCANCODE_GRAVE, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_BACKSLASH, SDL_SCANCODE_Z,
                SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_V);
        row(0x30, SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M, SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD,
                SDL_SCANCODE_SLASH, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_KP_MULTIPLY, SDL_SCANCODE_LALT,
                SDL_SCANCODE_SPACE, SDL_SCANCODE_CAPSLOCK, SDL_SCANCODE_F1, SDL_SCANCODE_F2, SDL_SCANCODE_F3,
                SDL_SCANCODE_F4, SDL_SCANCODE_F5);
        row(0x40, SDL_SCANCODE_F6, SDL_SCANCODE_F7, SDL_SCANCODE_F8, SDL_SCANCODE_F9, SDL_SCANCODE_F10,
                SDL_SCANCODE_PAUSE, SDL_SCANCODE_SCROLLLOCK, SDL_SCANCODE_KP_7, SDL_SCANCODE_KP_8,
                SDL_SCANCODE_KP_9, SDL_SCANCODE_KP_MINUS, SDL_SCANCODE_KP_4, SDL_SCANCODE_KP_5,
                SDL_SCANCODE_KP_6, SDL_SCANCODE_KP_PLUS, SDL_SCANCODE_KP_1);
        row(0x50, SDL_SCANCODE_KP_2, SDL_SCANCODE_KP_3, SDL_SCANCODE_KP_0, SDL_SCANCODE_KP_PERIOD,
                SDL_SCANCODE_PRINTSCREEN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_NONUSBACKSLASH, SDL_SCANCODE_F11,
                SDL_SCANCODE_F12);
        for (int i = 0; i < 11; i++) SCAN[0x64 + i] = SDL_SCANCODE_F13 + i;
        SCAN[0x76] = SDL_SCANCODE_F24;
        SCAN[0x70] = SDL_SCANCODE_INTERNATIONAL2;
        SCAN[0x73] = SDL_SCANCODE_INTERNATIONAL1;
        SCAN[0x79] = SDL_SCANCODE_INTERNATIONAL4;
        SCAN[0x7b] = SDL_SCANCODE_INTERNATIONAL5;
        SCAN[0x7d] = SDL_SCANCODE_INTERNATIONAL3;
        row(0x11c, SDL_SCANCODE_KP_ENTER, SDL_SCANCODE_RCTRL);
        row(0x135, SDL_SCANCODE_KP_DIVIDE, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_PRINTSCREEN, SDL_SCANCODE_RALT);
        row(0x145, SDL_SCANCODE_NUMLOCKCLEAR, SDL_SCANCODE_PAUSE, SDL_SCANCODE_HOME, SDL_SCANCODE_UP,
                SDL_SCANCODE_PAGEUP, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_UNKNOWN,
                SDL_SCANCODE_RIGHT, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_END, SDL_SCANCODE_DOWN,
                SDL_SCANCODE_PAGEDOWN, SDL_SCANCODE_INSERT, SDL_SCANCODE_DELETE);
        row(0x15b, SDL_SCANCODE_LGUI, SDL_SCANCODE_RGUI, SDL_SCANCODE_APPLICATION);
    }
    private static void row(int start, int... usages) { System.arraycopy(usages, 0, SCAN, start, usages.length); }
    static int scanCode(int wire) { return SCAN[wire]; }
    static int button(int wire) {
        return switch (wire) {
            case 0 -> InputConstants.MOUSE_BUTTON_LEFT;
            case 1 -> InputConstants.MOUSE_BUTTON_RIGHT;
            case 2 -> InputConstants.MOUSE_BUTTON_MIDDLE;
            case 3 -> InputConstants.MOUSE_BUTTON_4;
            case 4 -> InputConstants.MOUSE_BUTTON_5;
            default -> throw new IllegalArgumentException("Unsupported mouse button " + wire);
        };
    }
    static int modifiers(int flags) {
        return ((flags & 1) != 0 ? SDL_KMOD_LSHIFT : 0) | ((flags & 2) != 0 ? SDL_KMOD_LCTRL : 0)
                | ((flags & 4) != 0 ? SDL_KMOD_LALT : 0) | ((flags & 8) != 0 ? SDL_KMOD_LGUI : 0)
                | ((flags & 16) != 0 ? SDL_KMOD_CAPS : 0) | ((flags & 32) != 0 ? SDL_KMOD_NUM : 0);
    }
    static float horizontal(float amount) { return -amount; }
    record Key(int key, int keycode, int modifiers) {}
    static void dispatch(RemoteKeyboard keyboard, long window, int action, Key key) {
        keyboard.minecraftUe$key(window, action, McKeyEvent.create(key.key(), key.keycode(), key.modifiers(), action == com.mojang.blaze3d.platform.InputConstants.REPEAT));
    }
    static Key key(int wire, int flags) {
        int scan = scanCode(wire);
        if (scan == SDL_SCANCODE_UNKNOWN) return null;
        int mods = modifiers(flags);
        return new Key(scan, SDL_GetKeyFromScancode(scan, (short) mods, true), mods);
    }
}
