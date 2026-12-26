package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import net.minecraft.client.gui.Font;
import net.minecraft.client.gui.GuiGraphics;
import net.minecraft.network.chat.Component;
import net.minecraft.util.FormattedCharSequence;

/** Immediate HUD drawing. Flush before changing layers or firing a texture operation. */
public record LegacyGraphics(GuiGraphics raw) {
    void fill(int x, int y, int right, int bottom, int color) { raw.fill(x, y, right, bottom, color); }
    void fillGradient(int x, int y, int right, int bottom, int start, int end) {
        raw.fillGradient(x, y, right, bottom, start, end);
    }
    void outline(int x, int y, int w, int h, int color) { raw.renderOutline(x, y, w, h, color); }
    void enableScissor(int x, int y, int right, int bottom) { raw.enableScissor(x, y, right, bottom); }
    void disableScissor() { raw.disableScissor(); }
    void nextStratum() { raw.flush(); }
    Transform pose() { return new Transform(raw.pose()); }

    record Transform(PoseStack stack) {
        Transform pushMatrix() { stack.pushPose(); return this; }
        Transform translate(float x, float y) { stack.translate(x, y, 0); return this; }
        Transform rotate(float radians) { stack.last().pose().rotateZ(radians); return this; }
        Transform scale(float scale) { stack.scale(scale, scale, 1); return this; }
        Transform shearX(float shear) { stack.last().pose().mul(new org.joml.Matrix4f().m10(shear)); return this; }
        void popMatrix() { stack.popPose(); }
    }
    void centeredText(Font font, String text, int x, int y, int color) {
        raw.drawCenteredString(font, text, x, y, color);
    }
    void text(Font font, String text, int x, int y, int color) {
        raw.drawString(font, text, x, y, color);
    }
    void text(Font font, String text, int x, int y, int color, boolean shadow) {
        raw.drawString(font, text, x, y, color, shadow);
    }
    void centeredText(Font font, Component text, int x, int y, int color) {
        raw.drawCenteredString(font, text, x, y, color);
    }
    void text(Font font, Component text, int x, int y, int color) {
        raw.drawString(font, text, x, y, color);
    }
    void text(Font font, Component text, int x, int y, int color, boolean shadow) {
        raw.drawString(font, text, x, y, color, shadow);
    }
    void centeredText(Font font, FormattedCharSequence text, int x, int y, int color) {
        raw.drawCenteredString(font, text, x, y, color);
    }
    void text(Font font, FormattedCharSequence text, int x, int y, int color) {
        raw.drawString(font, text, x, y, color);
    }
    void text(Font font, FormattedCharSequence text, int x, int y, int color, boolean shadow) {
        raw.drawString(font, text, x, y, color, shadow);
    }
}
