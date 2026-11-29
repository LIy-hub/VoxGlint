package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.network.chat.Component;
import net.minecraft.util.ARGB;
import net.minecraft.util.Mth;
import net.minecraft.util.Util;
import org.slf4j.Logger;

public final class VoxGlintLoadingScreen extends Screen {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final String MOD_ID = "minecraft_ue_bridge";
    private static final int BACKGROUND = 0xFF0E1420;
    private static final int TEXT_COLOR = 0xFFB8C4D8;
    private static final int CORNER_MARGIN = 10;
    private static final long CROSS_FADE_MS = 275;
    private static final long MIN_DISPLAY_MS = 450;
    private static final long SLOW_START_MS = 8_000;
    private static final long FAILURE_NOTICE_MS = 1_050;
    private static final long MISMATCH_NOTICE_MS = 5_000;
    private enum Stage {
        STARTING("starting", 0.09f, 0.28f),
        CONNECTING("connecting", 0.36f, 0.59f),
        FIRST_FRAME("first_frame", 0.68f, 0.95f),
        PRESENTING("first_frame", 1.0f, 1.0f),
        FAILED("failed", 0.0f, 0.0f);

        final String key;
        final float startProgress;
        final float progressLimit;

        Stage(String key, float startProgress, float progressLimit) {
            this.key = key;
            this.startProgress = startProgress;
            this.progressLimit = progressLimit;
        }
    }

    private final TitleScreen titleScreen;
    private final LocalTransport transport;
    private final Component slowStart = text("warming");
    private final Component continueLabel = text("continue");
    private final Component technologyCredits = text("technology_credits");
    private final Component version = text("version", FabricLoader.getInstance().getModContainer(MOD_ID)
            .map(mod -> mod.getMetadata().getVersion().getFriendlyString()).orElse("dev"));
    private Stage stage = Stage.STARTING;
    private Component statusLabel = text(stage.key);
    private long failureNoticeMs = FAILURE_NOTICE_MS;
    private long stageSince = Util.getMillis();
    private long shownAt = -1;
    private long lastFrameAt;
    private long failureDrawnAt = -1;
    private long leavingAt = -1;
    private float progress = 0.045f;
    private Button continueButton;

    VoxGlintLoadingScreen(TitleScreen titleScreen, LocalTransport transport) {
        super(text("title"));
        this.titleScreen = titleScreen;
        this.transport = transport;
    }

    private static Component text(String key, Object... arguments) {
        return VoxGlintLanguage.text("voxglint.loading." + key, arguments);
    }

    public static float fade(float elapsedMs) {
        float t = Mth.clamp(elapsedMs / CROSS_FADE_MS, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    boolean canCapture() {
        // Give the initial fade time to finish before a fast external renderer can reveal its window.
        return stage != Stage.FAILED && leavingAt < 0 && shownAt >= 0 && Util.getMillis() - shownAt >= MIN_DISPLAY_MS;
    }

    void update(boolean handedOff) {
        long now = Util.getMillis();
        if (leavingAt >= 0) {
            if (now - leavingAt >= CROSS_FADE_MS) {
                minecraft.gui.setScreen(titleScreen);
            }
            return;
        }
        if (stage == Stage.FAILED) {
            if (minecraft.gui.overlay() == null && failureDrawnAt >= 0 && now - failureDrawnAt >= failureNoticeMs) {
                beginExit(now);
            }
            return;
        }
        if (handedOff) {
            changeStage(Stage.PRESENTING, now);
            beginExit(now);
            return;
        }
        if (transport.startupFailed() || (shownAt >= 0 && now - shownAt >= RendererProcess.STARTUP_TIMEOUT.toMillis())) {
            LOGGER.warn("VoxGlint renderer did not complete startup; returning to the Minecraft title screen");
            transport.close();
            BridgePresentation.restoreNativeModeOnNextFrame();
            changeStage(Stage.FAILED, now);
            String incompatibleProtocol = RendererProcess.INSTANCE.incompatibleProtocol();
            if (incompatibleProtocol != null) {
                statusLabel = RendererSetupScreen.protocolMismatch(incompatibleProtocol);
                failureNoticeMs = MISMATCH_NOTICE_MS;
            }
            return;
        }
        RendererProcess renderer = RendererProcess.INSTANCE;
        changeStage(transport.current() != null ? Stage.FIRST_FRAME :
                renderer.enabled() && !renderer.isListening() ? Stage.STARTING : Stage.CONNECTING, now);
    }

    private void changeStage(Stage next, long now) {
        if (stage != next) {
            stage = next;
            statusLabel = text(next.key);
            stageSince = now;
        }
    }

    private void continueInVanilla() {
        transport.close();
        BridgePresentation.restoreNativeModeOnNextFrame();
        LOGGER.info("Continuing in vanilla mode before VoxGlint window handoff");
        beginExit(Util.getMillis());
    }

    private void beginExit(long now) {
        leavingAt = now;
        continueButton.active = false;
        resizeTitle();
    }

    private void resizeTitle() {
        if (titleScreen.width != width || titleScreen.height != height) {
            titleScreen.resize(width, height);
        }
    }

    @Override
    protected void init() {
        VoxGlintWordmark.load();
        continueButton = addRenderableWidget(new Button(0, 0, font.width(continueLabel) + 16, 18, continueLabel,
                button -> continueInVanilla(), narration -> narration.get()) {
            @Override
            protected void extractContents(GuiGraphicsExtractor graphics, int mouseX, int mouseY, float partialTick) {
                boolean highlighted = active && isHoveredOrFocused();
                if (highlighted) {
                    graphics.fill(getX(), getY(), getRight(), getBottom(), ARGB.color(alpha * 0.08f, TEXT_COLOR));
                    graphics.outline(getX(), getY(), getWidth(), getHeight(), ARGB.color(alpha * 0.32f, TEXT_COLOR));
                }
                graphics.text(font, getMessage(), getX() + 8, getY() + 5,
                        ARGB.color(alpha * (highlighted ? 1.0f : 0.61f), TEXT_COLOR), false);
            }
        });
        continueButton.visible = false;
        continueButton.active = false;
        repositionElements();
    }

    @Override
    public void removed() {
        if (!BridgePresentation.isHidden()) {
            VoxGlintWordmark.release();
        }
    }

    @Override
    protected void repositionElements() {
        continueButton.setPosition(width - CORNER_MARGIN - continueButton.getWidth(), height - CORNER_MARGIN - 18);
        if (leavingAt >= 0) {
            resizeTitle();
        }
    }

    @Override
    public boolean shouldCloseOnEsc() {
        return false;
    }

    @Override
    public void extractBackground(GuiGraphicsExtractor graphics, int mouseX, int mouseY, float partialTick) {
        if (leavingAt >= 0) {
            titleScreen.extractBackground(graphics, -1, -1, partialTick);
            titleScreen.extractRenderState(graphics, -1, -1, partialTick);
            graphics.nextStratum();
        }
        int background = minecraft.options.darkMojangStudiosBackground().get() ? 0xFF000000 : BACKGROUND;
        graphics.fill(0, 0, width, height, ARGB.multiplyAlpha(background, visibility(Util.getMillis())));
    }

    @Override
    public void extractRenderState(GuiGraphicsExtractor graphics, int mouseX, int mouseY, float partialTick) {
        // The resource-reload overlay renders above this screen and hides its contents.
        if (minecraft.gui.overlay() != null) {
            return;
        }
        long now = Util.getMillis();
        if (shownAt < 0) {
            shownAt = lastFrameAt = now;
        }
        if (stage == Stage.FAILED && failureDrawnAt < 0) {
            failureDrawnAt = now;
        }
        long age = now - shownAt;
        float alpha = visibility(now);
        if (alpha <= 0.01f) {
            return;
        }

        int contentWidth = Math.min((int) (width * 0.75f), height);
        int barY = Math.min(Math.round(height * 0.8325f) - 5, height - 54);
        int wordmarkHalf = (VoxGlintWordmark.imageHeight(contentWidth) + 1) / 2;
        int creditsY = barY - 24;
        int wordmarkY = Math.min(Math.round(height * 0.48f), creditsY - wordmarkHalf - 8);
        VoxGlintWordmark.extract(graphics, width, wordmarkY, contentWidth, alpha);
        drawText(graphics, technologyCredits, width / 2, creditsY, width - 2 * CORNER_MARGIN,
                0.90f, alpha * 0.80f, true);

        if (stage != Stage.FAILED) {
            float waiting = (float) -Math.expm1(-(now - stageSince) / 13_000.0);
            float target = Mth.lerp(waiting, stage.startProgress, stage.progressLimit);
            float blend = (float) -Math.expm1(-(now - lastFrameAt) / (stage == Stage.PRESENTING ? 65.0 : 165.0));
            progress = Mth.lerp(blend, progress, Math.max(progress, target));
        }
        lastFrameAt = now;
        extractProgress(graphics, (width - contentWidth) / 2, barY, contentWidth, age, alpha);
        drawText(graphics, statusLabel, width / 2, barY + 18, width - 2 * CORNER_MARGIN, 1.0f, alpha, true);

        float slowFade = stage == Stage.FAILED ? 0.0f : fade(age - SLOW_START_MS);
        drawText(graphics, slowStart, width / 2, barY + 32, width - 2 * CORNER_MARGIN, 0.86f, alpha * slowFade * 0.63f, true);
        int versionMaxWidth = width - continueButton.getWidth() - 3 * CORNER_MARGIN;
        drawText(graphics, version, CORNER_MARGIN, height - CORNER_MARGIN - 7, versionMaxWidth, 0.82f, alpha * 0.35f, false);
        continueButton.visible = slowFade > 0.01f;
        continueButton.active = continueButton.visible && leavingAt < 0;
        continueButton.setAlpha(alpha * slowFade);
        super.extractRenderState(graphics, mouseX, mouseY, partialTick);
    }

    private float visibility(long now) {
        return leavingAt < 0 ? 1.0f : 1.0f - fade(now - leavingAt);
    }

    private void extractProgress(GuiGraphicsExtractor graphics, int x, int y, int width, long age, float alpha) {
        int filled = Math.round((width - 4) * progress);
        graphics.outline(x, y, width, 10, ARGB.white(0.85f * alpha));
        if (filled <= 0) {
            return;
        }

        // The GUI supplies vertical gradients. Rotating the quad makes the same interpolation horizontal.
        var pose = graphics.pose();
        pose.pushMatrix().translate(x + 2, y + 8).rotate(-(float) Math.PI / 2);
        graphics.fillGradient(0, 0, 6, filled, ARGB.color(alpha, 0x0078FF), ARGB.color(alpha, 0x2EE5B5));
        pose.popMatrix();

        long sweep = age % 2_650;
        if (stage == Stage.FAILED || sweep >= 1_650) {
            return;
        }
        int halfWidth = Mth.clamp(width / 28, 5, 28);
        float point = Mth.lerp(sweep / 1_650.0f, -halfWidth - 5, filled + halfWidth + 5);
        int highlight = ARGB.color(alpha * 0.17f, 0xF2FBFF);
        int clear = 0x00F2FBFF;
        graphics.enableScissor(x + 2, y + 2, x + 2 + filled, y + 8);
        pose.pushMatrix().translate(x + 2 + point, y + 8).shearX(-0.68f).rotate(-(float) Math.PI / 2);
        graphics.fillGradient(0, -halfWidth, 6, 0, clear, highlight);
        graphics.fillGradient(0, 0, 6, halfWidth, highlight, clear);
        pose.popMatrix();
        graphics.disableScissor();
    }

    private void drawText(GuiGraphicsExtractor graphics, Component label, int x, int y, int maxWidth,
                          float size, float alpha, boolean centered) {
        if (alpha <= 0.01f || maxWidth <= 0) {
            return;
        }
        int textWidth = font.width(label);
        float scale = Math.min(size, maxWidth / (float) Math.max(1, textWidth));
        graphics.pose().pushMatrix().translate(centered ? x - textWidth * scale / 2 : x, y).scale(scale);
        graphics.text(font, label, 0, 0, ARGB.color(alpha, TEXT_COLOR), false);
        graphics.pose().popMatrix();
    }
}
