package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.InputConstants;
import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.Font;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.screens.Screen;
import org.slf4j.Logger;

import java.lang.reflect.Method;
import java.util.Map;

/**
 * Optional compatibility layer for Sodium's video settings screen.
 * Works offline without a hard Sodium compile dependency and adapts cleanly across Sodium 0.6/0.8/26.x.
 */
public final class SodiumCompat {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int BTN_HEIGHT = 20;
    private static final int BTN_MARGIN_RIGHT = 8;
    private static final int BTN_MARGIN_TOP = 6;
    private static Boolean sodiumLoaded;
    private static volatile String observedScreen;
    private static volatile String settingsAction = "not-observed";

    private SodiumCompat() {}

    static Map<String, Object> adaptationStatus() {
        String version = FabricLoader.getInstance().getModContainer("sodium")
                .map(container -> container.getMetadata().getVersion().getFriendlyString()).orElse("");
        return JsonWriter.object("id", "sodium", "installedVersion", version,
                "requiredCapabilities", java.util.List.of("recognized video settings screen", "screen overlay hook", "mouse dispatch"),
                "optionalCapabilities", java.util.List.of("apply pending Sodium settings before opening VoxGlint settings"),
                "observedVideoScreen", observedScreen, "settingsAction", settingsAction,
                "state", version.isEmpty() ? "not-installed"
                        : observedScreen == null ? "settings-screen-not-observed" : "settings-overlay-observed",
                "ownsPipeline", false, "screenValidation", "unverified", "recovery", "Minecraft video settings");
    }

    public static boolean isSodiumLoaded() {
        if (sodiumLoaded == null) {
            try {
                sodiumLoaded = FabricLoader.getInstance().isModLoaded("sodium");
            } catch (Throwable ignored) {
                sodiumLoaded = false;
            }
        }
        return sodiumLoaded;
    }

    public static boolean isSodiumVideoScreen(Screen screen) {
        if (screen == null || !isSodiumLoaded()) {
            return false;
        }
        return isSodiumVideoScreenClassName(screen.getClass().getName());
    }

    static boolean isSodiumVideoScreenClassName(String className) {
        if (className == null || className.isEmpty()) {
            return false;
        }
        boolean inSodiumPkg = className.startsWith("net.caffeinemc.mods.sodium.")
                || className.startsWith("me.jellysquid.mods.sodium.");
        if (!inSodiumPkg) {
            return false;
        }
        int dot = className.lastIndexOf('.');
        String simple = dot >= 0 ? className.substring(dot + 1) : className;
        if (simple.contains("Prompt") || simple.contains("Confirm") || simple.contains("Dialog")
                || simple.contains("Warning") || simple.contains("Donate")) {
            return false;
        }
        return simple.contains("OptionsGUI")
                || simple.contains("VideoSettings")
                || simple.contains("SodiumOptions")
                || simple.contains("ConfigScreen")
                || simple.contains("SettingsScreen");
    }

    public static void renderOverlayButton(Screen screen, GuiGraphicsExtractor graphics, int mouseX, int mouseY) {
        if (!isSodiumVideoScreen(screen)) {
            return;
        }
        observedScreen = screen.getClass().getName();
        Minecraft mc = Minecraft.getInstance();
        Font font = mc.font;
        boolean zh = mc.getLanguageManager().getSelected().equals("zh_cn");
        String label = VoxGlintOptionCatalog.summaryButtonLabel(zh).getString();
        int btnW = buttonWidth(font, label, screen.width);
        int x = screen.width - btnW - BTN_MARGIN_RIGHT;
        int y = BTN_MARGIN_TOP;
        var renderer = RenderModeController.INSTANCE;
        if (renderer.available()) {
            String toggle = renderer.label(zh).getString();
            int toggleW = buttonWidth(font, toggle, screen.width);
            int toggleX = toggleX(x, toggleW);
            int toggleY = toggleY(x, toggleW);
            boolean hot = !renderer.busy() && mouseX >= toggleX && mouseX < toggleX + toggleW
                    && mouseY >= toggleY && mouseY < toggleY + BTN_HEIGHT;
            graphics.fill(toggleX, toggleY, toggleX + toggleW, toggleY + BTN_HEIGHT, hot ? 0xEE2B6DC4 : 0xDE162338);
            graphics.outline(toggleX, toggleY, toggleW, BTN_HEIGHT, hot ? 0xFF70B8FF : 0xFF3E78C4);
            graphics.centeredText(font, font.plainSubstrByWidth(toggle, toggleW - 10), toggleX + toggleW / 2,
                    toggleY + (BTN_HEIGHT - font.lineHeight) / 2, renderer.busy() ? 0xFFACB6C5 : 0xFFF0F5FC);
        }
        boolean hovered = mouseX >= x && mouseX < x + btnW && mouseY >= y && mouseY < y + BTN_HEIGHT;

        int bg = hovered ? 0xEE2B6DC4 : 0xDE162338;
        int border = hovered ? 0xFF70B8FF : 0xFF3E78C4;
        graphics.fill(x, y, x + btnW, y + BTN_HEIGHT, bg);
        graphics.outline(x, y, btnW, BTN_HEIGHT, border);
        graphics.fill(x + 1, y + 1, x + 3, y + BTN_HEIGHT - 1, 0xFF4BA3FF);

        String trimmed = font.plainSubstrByWidth(label, btnW - 10);
        graphics.centeredText(font, trimmed, x + btnW / 2 + 1, y + (BTN_HEIGHT - font.lineHeight) / 2, 0xFFF0F5FC);

        if (hovered) {
            String tip = zh ? "打开 VoxGlint (UE5) 完整图形与光追设置" : "Open VoxGlint (UE5) Graphics & Ray-Tracing Settings";
            int tipW = font.width(tip) + 12;
            int tipX = Math.max(4, screen.width - tipW - BTN_MARGIN_RIGHT);
            int tipY = y + (renderer.available() ? 2 : 1) * (BTN_HEIGHT + 4);
            graphics.fill(tipX, tipY, tipX + tipW, tipY + 16, 0xEC0E141F);
            graphics.outline(tipX, tipY, tipW, 16, 0xFF3E78C4);
            graphics.text(font, tip, tipX + 6, tipY + 4, 0xFFD9E6F7);
        }
    }

    public static boolean handleMouseClick(Screen screen, double mouseX, double mouseY, int button) {
        if (button != InputConstants.MOUSE_BUTTON_LEFT || !isSodiumVideoScreen(screen)) {
            return false;
        }
        Minecraft mc = Minecraft.getInstance();
        Font font = mc.font;
        boolean zh = mc.getLanguageManager().getSelected().equals("zh_cn");
        String label = VoxGlintOptionCatalog.summaryButtonLabel(zh).getString();
        int btnW = buttonWidth(font, label, screen.width);
        int x = screen.width - btnW - BTN_MARGIN_RIGHT;
        int y = BTN_MARGIN_TOP;
        var renderer = RenderModeController.INSTANCE;
        int toggleW = buttonWidth(font, renderer.label(zh).getString(), screen.width);
        int toggleX = toggleX(x, toggleW);
        int toggleY = toggleY(x, toggleW);
        if (renderer.available() && mouseX >= toggleX && mouseX < toggleX + toggleW
                && mouseY >= toggleY && mouseY < toggleY + BTN_HEIGHT) {
            renderer.toggle();
            return true;
        }
        if (mouseX < x || mouseX >= x + btnW || mouseY < y || mouseY >= y + BTN_HEIGHT) {
            return false;
        }
        tryApplySodiumChanges(screen);
        McClient.setScreen(mc, UnrealSettingsScreen.create(screen));
        return true;
    }

    private static int buttonWidth(Font font, String label, int screenWidth) {
        int desired = font.width(label) + 16;
        return BridgeMath.clamp(desired, 118, Math.max(120, Math.min(220, screenWidth / 3)));
    }

    private static int toggleX(int settingsX, int width) {
        return settingsX - width >= 10 ? settingsX - width - 6 : settingsX;
    }

    private static int toggleY(int settingsX, int width) {
        return BTN_MARGIN_TOP + (settingsX - width >= 10 ? 0 : BTN_HEIGHT + 4);
    }

    private static void tryApplySodiumChanges(Screen screen) {
        for (String methodName : new String[]{"applyChanges", "saveChanges"}) {
            try {
                Method m = screen.getClass().getDeclaredMethod(methodName);
                m.setAccessible(true);
                m.invoke(screen);
                settingsAction = "pending-settings-applied";
                return;
            } catch (NoSuchMethodException ignored) {
                // Try next candidate name
            } catch (ReflectiveOperationException | RuntimeException | LinkageError t) {
                settingsAction = "apply-failed: " + t.getClass().getSimpleName();
                LOGGER.debug("Could not invoke Sodium {} before opening VoxGlint settings", methodName, t);
                return;
            }
        }
        settingsAction = "apply-method-unavailable";
    }
}
