package dev.minecraftue.bridge;

import com.mojang.blaze3d.pipeline.RenderTarget;

import java.nio.ByteBuffer;
import java.util.function.Consumer;

/** A reusable readback ticket. Pixels are valid only within the render-thread callback. */
interface HudReadback {
    void request(RenderTarget target, Consumer<ByteBuffer> consume);
    /** Poll in submission order so an older PBO cannot overwrite a newer HUD. */
    boolean pollPending();
    void release();
}
