package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.NativeImage;
import dev.minecraftue.bridge.mixin.SpriteContentsAccessor;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.resources.Identifier;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.List;

final class TerrainAtlas {
    static final int[] TEXTURES = {BridgeWire.ATLAS_ROWS, BridgeWire.NORMAL_ATLAS_ROWS, BridgeWire.PBR_ATLAS_ROWS};

    private TerrainAtlas() {}

    static ByteBuffer rowHeader(int type, int mip, int mipCount, int width, int height, int firstRow, int rows) {
        return BridgeWire.frame(type, BridgeWire.ATLAS_HEADER_BYTES + width * rows * Integer.BYTES)
                .putShort((short) mip).putShort((short) mipCount).putShort((short) width).putShort((short) height)
                .putShort((short) firstRow).putShort((short) rows);
    }

    static ByteBuffer encodeRows(int type, int mip, int mipCount, int width, int height, int firstRow, int rows,
                                 List<Sprite> sprites, TerrainMaterialAtlas materials) {
        return encodeRows(type, mip, mipCount, width, height, firstRow, rows, sprites, materials, 0);
    }

    static ByteBuffer encodeRows(int type, int mip, int mipCount, int width, int height, int firstRow, int rows,
                                 List<Sprite> sprites, TerrainMaterialAtlas materials, int scaleShift) {
        ByteBuffer frame = rowHeader(type, mip, mipCount, width, height, firstRow, rows);
        int pixelStart = frame.position();
        frame.order(ByteOrder.LITTLE_ENDIAN);
        boolean albedo = type == BridgeWire.ATLAS_ROWS;
        if (!albedo) {
            int fill = materials.fill(type);
            for (int offset = pixelStart; offset < frame.capacity(); offset += Integer.BYTES) {
                frame.putInt(offset, fill);
            }
        }
        // Fill the packet directly from Minecraft's generated sprite images, including cutout alpha coverage.
        for (int i = 0; i < sprites.size(); i++) {
            sprites.get(i).writeRows(frame, pixelStart, width, height, mip, scaleShift, firstRow, firstRow + rows,
                    albedo ? null : materials.tile(type, i));
        }
        return frame.order(ByteOrder.BIG_ENDIAN).position(frame.capacity()).flip();
    }

    static int averageArgb4(int p00, int p10, int p01, int p11) {
        int a0 = p00 >>> 24, a1 = p10 >>> 24, a2 = p01 >>> 24, a3 = p11 >>> 24;
        int sumA = a0 + a1 + a2 + a3;
        int a = (sumA + 2) / 4;
        int r, g, b;
        if (sumA > 0) {
            int half = sumA / 2;
            r = (((p00 >>> 16) & 255) * a0 + ((p10 >>> 16) & 255) * a1 + ((p01 >>> 16) & 255) * a2 + ((p11 >>> 16) & 255) * a3 + half) / sumA;
            g = (((p00 >>> 8) & 255) * a0 + ((p10 >>> 8) & 255) * a1 + ((p01 >>> 8) & 255) * a2 + ((p11 >>> 8) & 255) * a3 + half) / sumA;
            b = ((p00 & 255) * a0 + (p10 & 255) * a1 + (p01 & 255) * a2 + (p11 & 255) * a3 + half) / sumA;
        } else {
            r = (((p00 >>> 16) & 255) + ((p10 >>> 16) & 255) + ((p01 >>> 16) & 255) + ((p11 >>> 16) & 255) + 2) / 4;
            g = (((p00 >>> 8) & 255) + ((p10 >>> 8) & 255) + ((p01 >>> 8) & 255) + ((p11 >>> 8) & 255) + 2) / 4;
            b = ((p00 & 255) + (p10 & 255) + (p01 & 255) + (p11 & 255) + 2) / 4;
        }
        return (a << 24) | (r << 16) | (g << 8) | b;
    }

    static int averageArgbBox(NativeImage image, int baseX, int baseY, int x0, int y0, int x1, int y1) {
        int imgMaxX = Math.max(0, image.getWidth() - 1);
        int imgMaxY = Math.max(0, image.getHeight() - 1);
        long sumA = 0, sumR = 0, sumG = 0, sumB = 0;
        long rawR = 0, rawG = 0, rawB = 0;
        int count = 0;
        for (int sy = y0; sy < y1; sy++) {
            int py = BridgeMath.clamp(baseY + sy, 0, imgMaxY);
            for (int sx = x0; sx < x1; sx++) {
                int px = BridgeMath.clamp(baseX + sx, 0, imgMaxX);
                int pixel = McAtlas.pixel(image, px, py);
                int a = pixel >>> 24;
                int r = (pixel >>> 16) & 255;
                int g = (pixel >>> 8) & 255;
                int b = pixel & 255;
                sumA += a;
                sumR += (long) r * a;
                sumG += (long) g * a;
                sumB += (long) b * a;
                rawR += r;
                rawG += g;
                rawB += b;
                count++;
            }
        }
        if (count == 0) {
            return 0;
        }
        int a = (int) ((sumA + count / 2) / count);
        int r, g, b;
        if (sumA > 0) {
            long half = sumA / 2;
            r = (int) ((sumR + half) / sumA);
            g = (int) ((sumG + half) / sumA);
            b = (int) ((sumB + half) / sumA);
        } else {
            long half = count / 2;
            r = (int) ((rawR + half) / count);
            g = (int) ((rawG + half) / count);
            b = (int) ((rawB + half) / count);
        }
        return (a << 24) | (r << 16) | (g << 8) | b;
    }

    /** Outer edges include both gutters. Shift the two endpoints independently, as for animated patches. */
    record SpriteBounds(int minX, int minY, int maxX, int maxY) {
        SpriteBounds project(int atlasWidth, int atlasHeight, int shift) {
            int x = BridgeMath.clamp(minX >> shift, 0, atlasWidth);
            int y = BridgeMath.clamp(minY >> shift, 0, atlasHeight);
            return new SpriteBounds(x, y, BridgeMath.clamp(maxX >> shift, x, atlasWidth),
                    BridgeMath.clamp(maxY >> shift, y, atlasHeight));
        }

        boolean empty() { return maxX <= minX || maxY <= minY; }
    }

    record Sprite(Identifier name, NativeImage[] images, int x, int y, int width, int height, int padding,
                  int frameX, int frameY, int[] frames) {
        static Sprite from(TextureAtlasSprite sprite) {
            var contents = sprite.contents();
            NativeImage[] images = ((SpriteContentsAccessor) contents).minecraftUe$getMipImages();
            // The same first valid frame is used in every level, even when metadata starts at a nonzero index.
            int[] frames = McAtlas.frames(contents);
            if (frames.length == 0) {
                frames = new int[] {0};
            }
            int frame = frames[0];
            int spriteWidth = Math.max(1, contents.width());
            int spriteHeight = Math.max(1, contents.height());
            int framesPerRow = Math.max(1, images[0].getWidth() / spriteWidth);
            return new Sprite(contents.name(), images, sprite.getX(), sprite.getY(), spriteWidth, spriteHeight,
                    McAtlas.padding(sprite),
                    frame % framesPerRow * spriteWidth, frame / framesPerRow * spriteHeight, frames);
        }

        Sprite(Identifier name, NativeImage[] images, int x, int y, int width, int height, int padding,
               int frameX, int frameY) {
            this(name, images, x, y, width, height, padding, frameX, frameY,
                    new int[] {(frameY / Math.max(1, height)) * Math.max(1, images[0].getWidth() / Math.max(1, width))
                            + frameX / Math.max(1, width)});
        }

        int frameX(int frame) {
            int spriteWidth = Math.max(1, width);
            return frame % Math.max(1, images[0].getWidth() / spriteWidth) * spriteWidth;
        }

        int frameY(int frame) {
            int spriteWidth = Math.max(1, width);
            return frame / Math.max(1, images[0].getWidth() / spriteWidth) * Math.max(1, height);
        }

        SpriteBounds bounds() {
            return new SpriteBounds(x, y, x + width + 2 * padding, y + height + 2 * padding);
        }

        void writeRows(ByteBuffer frame, int pixelStart, int atlasWidth, int mip, int firstRow, int endRow,
                       TerrainMaterialAtlas.Tile material) {
            writeRows(frame, pixelStart, atlasWidth, Integer.MAX_VALUE, mip, 0, firstRow, endRow, material);
        }

        void writeRows(ByteBuffer frame, int pixelStart, int atlasWidth, int atlasHeight, int exportMip, int scaleShift,
                       int firstRow, int endRow, TerrainMaterialAtlas.Tile material) {
            if (width <= 0 || height <= 0 || atlasWidth <= 0 || atlasHeight <= 0) {
                return;
            }
            int effectiveMip = exportMip + scaleShift;
            var rect = bounds().project(atlasWidth, atlasHeight, effectiveMip);
            int x0 = rect.minX(), y0 = rect.minY(), x1 = rect.maxX(), y1 = rect.maxY();
            if (rect.empty() || y1 <= firstRow || y0 >= endRow) {
                return;
            }

            int contentW = Math.max(1, width >> effectiveMip);
            int contentH = Math.max(1, height >> effectiveMip);
            int gutter = padding >> effectiveMip;
            int lastX = contentW - 1;
            int lastY = contentH - 1;

            if (material != null) {
                for (int row = Math.max(y0, firstRow); row < Math.min(y1, endRow); row++) {
                    int offset = pixelStart + ((row - firstRow) * atlasWidth + x0) * Integer.BYTES;
                    int sampleY = BridgeMath.clamp(row - y0 - gutter, 0, lastY);
                    for (int column = x0; column < x1; column++) {
                        int sampleX = BridgeMath.clamp(column - x0 - gutter, 0, lastX);
                        frame.putInt(offset, material.sample(exportMip, sampleY * contentW + sampleX));
                        offset += Integer.BYTES;
                    }
                }
                return;
            }

            int srcMip = 0;
            for (int candidate = Math.min(effectiveMip, images.length - 1); candidate >= 0; candidate--) {
                if (images[candidate] != null && (width >> candidate) > 0 && (height >> candidate) > 0) {
                    srcMip = candidate;
                    break;
                }
            }
            NativeImage image = images[srcMip];
            if (image == null) {
                return;
            }
            if (srcMip == effectiveMip && (width >> effectiveMip) > 0 && (height >> effectiveMip) > 0) {
                int sourceX = frameX >> effectiveMip;
                int sourceY = frameY >> effectiveMip;
                int maxImgX = Math.max(0, image.getWidth() - 1);
                int maxImgY = Math.max(0, image.getHeight() - 1);
                for (int row = Math.max(y0, firstRow); row < Math.min(y1, endRow); row++) {
                    int offset = pixelStart + ((row - firstRow) * atlasWidth + x0) * Integer.BYTES;
                    int sampleY = BridgeMath.clamp(row - y0 - gutter, 0, lastY);
                    int py = BridgeMath.clamp(sourceY + sampleY, 0, maxImgY);
                    for (int column = x0; column < x1; column++) {
                        int sampleX = BridgeMath.clamp(column - x0 - gutter, 0, lastX);
                        int px = BridgeMath.clamp(sourceX + sampleX, 0, maxImgX);
                        // NativeImage exposes ARGB ints. Little-endian storage writes BGRA bytes.
                        frame.putInt(offset, McAtlas.pixel(image, px, py));
                        offset += Integer.BYTES;
                    }
                }
                return;
            }

            int srcBaseX = frameX >> srcMip;
            int srcBaseY = frameY >> srcMip;
            int srcW = Math.max(1, width >> srcMip);
            int srcH = Math.max(1, height >> srcMip);
            for (int row = Math.max(y0, firstRow); row < Math.min(y1, endRow); row++) {
                int offset = pixelStart + ((row - firstRow) * atlasWidth + x0) * Integer.BYTES;
                int sampleY = BridgeMath.clamp(row - y0 - gutter, 0, lastY);
                int sy0 = BridgeMath.clamp((sampleY * srcH) / contentH, 0, srcH - 1);
                int sy1 = BridgeMath.clamp(Math.max(sy0 + 1, ((sampleY + 1) * srcH + contentH - 1) / contentH), sy0 + 1, srcH);
                for (int column = x0; column < x1; column++) {
                    int sampleX = BridgeMath.clamp(column - x0 - gutter, 0, lastX);
                    int sx0 = BridgeMath.clamp((sampleX * srcW) / contentW, 0, srcW - 1);
                    int sx1 = BridgeMath.clamp(Math.max(sx0 + 1, ((sampleX + 1) * srcW + contentW - 1) / contentW), sx0 + 1, srcW);
                    frame.putInt(offset, averageArgbBox(image, srcBaseX, srcBaseY, sx0, sy0, sx1, sy1));
                    offset += Integer.BYTES;
                }
            }
        }
    }
}
