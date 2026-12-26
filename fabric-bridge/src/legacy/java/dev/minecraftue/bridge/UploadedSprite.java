package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;

/** Owned by the stitched sprite. Interpolated frames use their own row stride. */
public interface UploadedSprite {
    record Frame(int x, int y, NativeImage[] images) {}
    Frame minecraftUe$uploadedFrame();
}
