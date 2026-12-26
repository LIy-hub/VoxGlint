package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

import static dev.minecraftue.bridge.BridgeWire.*;

/** The atlas patch layout and color filtering are identical for CPU and GPU sources. */
abstract class AtlasPatchCodec {
    static final int MAX_STAGING_READBACK_BYTES = 4 * 1024 * 1024;
    // Limit extra GPU traffic both per merge and across a whole patch packet.
    private static final int MAX_MERGE_PADDING = 128 * 1024;
    private static final int MAX_PACKET_PADDING = 1536 * 1024;

    private static int bound(int value, int min, int max) {
        return Math.max(min, Math.min(value, max));
    }

    static List<Region> regions(int spriteX, int spriteY, int widthPx, int heightPx, int padding,
                                int atlasW, int atlasH, int gpuMips, int mipCount, int scaleShift) {
        List<Region> regions = new ArrayList<>();
        for (int mip = 0; mip < mipCount; mip++) {
            int effectiveMip = mip + scaleShift;
            int mipW = Math.max(1, atlasW >> mip);
            int mipH = Math.max(1, atlasH >> mip);
            int ex = bound(spriteX >> effectiveMip, 0, mipW - 1);
            int ey = bound(spriteY >> effectiveMip, 0, mipH - 1);
            int ex1 = bound((spriteX + widthPx + 2 * padding) >> effectiveMip, ex, mipW);
            int ey1 = bound((spriteY + heightPx + 2 * padding) >> effectiveMip, ey, mipH);
            int width = ex1 - ex;
            int height = ey1 - ey;
            if (width <= 0 || height <= 0) {
                continue;
            }
            int srcMip = Math.min(effectiveMip, gpuMips - 1);
            int downsampleShift = effectiveMip - srcMip;
            splitRegion(regions, mip, ex, ey, width, height, srcMip, downsampleShift);
        }
        return regions;
    }

    static void splitRegion(List<Region> regions, int mip, int x, int y, int width, int height) {
        splitRegion(regions, mip, x, y, width, height, mip, 0);
    }

    static void splitRegion(List<Region> regions, int mip, int x, int y, int width, int height,
                            int srcMip, int downsampleShift) {
        int packetLimit = ATLAS_PACKET_BYTES - ATLAS_PATCH_HEADER_BYTES - ATLAS_PATCH_REGION_BYTES;
        int maxSliceWidth = Math.max(1, packetLimit / Integer.BYTES);
        for (int col = 0; col < width; col += maxSliceWidth) {
            int sliceW = Math.min(width - col, maxSliceWidth);
            int maxRows = Math.max(1, packetLimit / (sliceW * Integer.BYTES));
            if (downsampleShift > 0) {
                long scaleSq = 1L << (2 * downsampleShift);
                long maxSrcRows = Math.max(1, MAX_STAGING_READBACK_BYTES / (sliceW * scaleSq * Integer.BYTES));
                maxRows = (int) Math.min(maxRows, maxSrcRows);
            }
            for (int row = 0; row < height; row += maxRows) {
                regions.add(new Region(mip, x + col, y + row, sliceW, Math.min(height - row, maxRows),
                        srcMip, downsampleShift));
            }
        }
    }

    // Read adjacent source rectangles together. Only the original patch rectangles
    // go on the wire, in their original order, even if copies contain extra texels.
    record ReadPlan(List<Region> sources, List<Region> copies, int[] group, int[] offsets, int bytes) {}

    static ReadPlan plan(List<Region> sources, int stagingBytes) {
        List<Region> copies = new ArrayList<>();
        int[] group = new int[sources.size()];
        // stagingBytes already reserves space for every unprocessed region.
        int padding = Math.min(MAX_PACKET_PADDING, stagingBytes * 6);
        int limit = Math.min(MAX_STAGING_READBACK_BYTES, stagingBytes + padding);
        for (int i = 0; i < sources.size(); i++) {
            Region source = sources.get(i);
            int best = -1;
            long cost = Math.min(MAX_MERGE_PADDING, limit - stagingBytes);
            for (int k = 0; k < copies.size(); k++) {
                Region copy = copies.get(k);
                if (copy.mip() != source.mip()) continue;
                int w = Math.max(copy.x() + copy.width(), source.x() + source.width()) - Math.min(copy.x(), source.x());
                int h = Math.max(copy.y() + copy.height(), source.y() + source.height()) - Math.min(copy.y(), source.y());
                long extra = (long) w * h * Integer.BYTES - copy.pixelBytes() - source.pixelBytes();
                if (extra <= cost) {
                    best = k;
                    cost = extra;
                }
            }
            if (best < 0) {
                group[i] = copies.size();
                copies.add(source);
            } else {
                Region copy = copies.get(best);
                int x = Math.min(copy.x(), source.x()), y = Math.min(copy.y(), source.y());
                copies.set(best, new Region(source.mip(), x, y,
                        Math.max(copy.x() + copy.width(), source.x() + source.width()) - x,
                        Math.max(copy.y() + copy.height(), source.y() + source.height()) - y));
                group[i] = best;
                stagingBytes += (int) cost;
            }
        }
        int[] offsets = new int[copies.size()];
        for (int i = 1; i < copies.size(); i++) offsets[i] = offsets[i - 1] + copies.get(i - 1).pixelBytes();
        return new ReadPlan(sources, copies, group, offsets, stagingBytes);
    }

    static ByteBuffer encode(int scene, int id, List<Region> regions, int pixelBytes, ByteBuffer rgba, ReadPlan plan) {
        ByteBuffer frame = begin(scene, id, regions.size(), pixelBytes);
        for (int i = 0; i < regions.size(); i++) {
            Region region = regions.get(i);
            int group = plan.group[i];
            Region source = plan.sources.get(i);
            Region copy = plan.copies.get(group);
            int stride = copy.width() * Integer.BYTES;
            int baseOffset = rgba.position() + plan.offsets[group] + (source.y() - copy.y()) * stride
                    + (source.x() - copy.x()) * Integer.BYTES;
            append(frame, region, rgba, baseOffset, stride, source.width(), source.height());
        }
        return frame.flip();
    }

    static ByteBuffer begin(int scene, int id, int count, int pixelBytes) {
        int size = ATLAS_PATCH_HEADER_BYTES + count * ATLAS_PATCH_REGION_BYTES + pixelBytes;
        return BridgeWire.frame(ATLAS_PATCH, size).putInt(scene).putInt(id).putShort((short) count);
    }

    static void append(ByteBuffer frame, Region region, ByteBuffer rgba, int baseOffset, int stride,
                       int copyW, int copyH) {
        frame.putShort((short) region.mip()).putShort((short) region.x()).putShort((short) region.y())
                .putShort((short) region.width()).putShort((short) region.height());
        if (region.downsampleShift() == 0) {
            for (int y = 0; y < region.height(); y++) {
                int pixel = baseOffset + y * stride;
                for (int x = 0; x < region.width(); x++, pixel += Integer.BYTES) {
                    frame.put(rgba.get(pixel + 2)).put(rgba.get(pixel + 1)).put(rgba.get(pixel)).put(rgba.get(pixel + 3));
                }
            }
            return;
        }
        int scale = 1 << region.downsampleShift();
        for (int dy = 0; dy < region.height(); dy++) {
            int sy0 = Math.min(dy * scale, copyH - 1);
            int sy1 = Math.min(copyH, Math.max(sy0 + 1, (dy + 1) * scale));
            for (int dx = 0; dx < region.width(); dx++) {
                int sx0 = Math.min(dx * scale, copyW - 1);
                int sx1 = Math.min(copyW, Math.max(sx0 + 1, (dx + 1) * scale));
                long sumA = 0, sumR = 0, sumG = 0, sumB = 0;
                long rawR = 0, rawG = 0, rawB = 0;
                int count = 0;
                for (int sy = sy0; sy < sy1; sy++) {
                    int rowOffset = baseOffset + sy * stride;
                    for (int sx = sx0; sx < sx1; sx++) {
                        int pxOff = rowOffset + sx * Integer.BYTES;
                        int r = Byte.toUnsignedInt(rgba.get(pxOff));
                        int g = Byte.toUnsignedInt(rgba.get(pxOff + 1));
                        int b = Byte.toUnsignedInt(rgba.get(pxOff + 2));
                        int a = Byte.toUnsignedInt(rgba.get(pxOff + 3));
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
                frame.put((byte) b).put((byte) g).put((byte) r).put((byte) a);
            }
        }
    }

    record Region(int mip, int x, int y, int width, int height, int srcMip, int downsampleShift) {
        Region(int mip, int x, int y, int width, int height) {
            this(mip, x, y, width, height, mip, 0);
        }

        int pixelBytes() { return width * height * Integer.BYTES; }

        int readWidth(int gpuWidth) {
            int srcX = Math.min(Math.max(0, gpuWidth - 1), x << downsampleShift);
            return Math.max(1, Math.min(gpuWidth - srcX, width << downsampleShift));
        }

        int readHeight(int gpuHeight) {
            int srcY = Math.min(Math.max(0, gpuHeight - 1), y << downsampleShift);
            return Math.max(1, Math.min(gpuHeight - srcY, height << downsampleShift));
        }

        Region source(int gpuWidth, int gpuHeight) {
            if (downsampleShift == 0 && mip == srcMip) return this;
            return new Region(srcMip, Math.min(gpuWidth - 1, x << downsampleShift),
                    Math.min(gpuHeight - 1, y << downsampleShift), readWidth(gpuWidth), readHeight(gpuHeight));
        }
    }
}
