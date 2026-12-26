package dev.minecraftue.bridge;

import java.util.function.IntBinaryOperator;

/** Decodes the shaderLABS LabPBR 1.3 normal, specular and porosity channels used by the bridge. */
final class LabPbr {
    static final int FLAT_NORMAL = 0xff8080ff;

    private LabPbr() {}

    static int decodeNormal(int source) {
        return decodeNormal(source, 255);
    }

    static int decodeNormal(int source, int porosity) {
        // LabPBR and UE both use tangent X to the right and tangent Y down the texture.
        double x = normalComponent(source, 16);
        double y = normalComponent(source, 8);
        return normal(x, y, normalZ(x, y), porosity);
    }

    private static double normalComponent(int source, int shift) {
        return ((source >>> shift) & 255) * (2.0 / 255.0) - 1.0;
    }

    private static double normalZ(double x, double y) {
        return Math.sqrt(Math.max(0.0, 1.0 - x * x - y * y));
    }

    static int decodeSpecular(int source, int occlusion) {
        return withOcclusion(decodePacked(source), occlusion);
    }

    private static double linearRoughness(int source) {
        int inverseSmoothness = 255 - ((source >>> 16) & 255);
        return inverseSmoothness * inverseSmoothness / 255.0;
    }

    // Box filtering uses the spare high byte for porosity. The atlas stores AO there instead.
    static int decodePacked(int source) {
        // The metallic workflow uses the albedo as the conductor tint for all LabPBR metal codes.
        int metallic = ((source >>> 8) & 255) >= 230 ? 255 : 0;
        int alpha = source >>> 24;
        int emissive = alpha == 255 ? 0 : (alpha * 255 + 127) / 254;
        return packed((int) Math.round(linearRoughness(source)), metallic, emissive, decodePorosity(source));
    }

    /** LabPBR 1.3 encodes porosity in specular blue 0..64; values 65..255 encode SSS (non-porous). */
    static int decodePorosity(int specularSource) {
        int blue = specularSource & 255;
        return blue <= 64 ? (blue * 255 + 32) / 64 : 0;
    }

    static int withOcclusion(int packed, int occlusion) {
        return (packed & 0x00ff_ffff) | (occlusion << 24);
    }

    static int withPorosity(int normalPacked, int porosity) {
        return (normalPacked & 0x00ff_ffff) | ((porosity & 255) << 24);
    }

    static int packed(int roughness, int metallic, int emissive, int occlusion) {
        return ((occlusion & 255) << 24) | ((roughness & 255) << 16) | ((metallic & 255) << 8) | (emissive & 255);
    }

    static int normal(double x, double y, double z) {
        return normal(x, y, z, 255);
    }

    static int normal(double x, double y, double z, int porosity) {
        double length = Math.sqrt(x * x + y * y + z * z);
        if (length == 0.0) {
            return withPorosity(FLAT_NORMAL, porosity);
        }
        double scale = 127.5 / length;
        return packed((int) Math.round(x * scale + 127.5), (int) Math.round(y * scale + 127.5),
                (int) Math.round(z * scale + 127.5), porosity);
    }

    static int averageNormal(int a, int b, int c, int d) {
        return normal(sumChannel(a, b, c, d, 16) - 510, sumChannel(a, b, c, d, 8) - 510,
                sumChannel(a, b, c, d, 0) - 510, averageChannel(a, b, c, d, 24));
    }

    static int averagePacked(int a, int b, int c, int d) {
        return averagePacked(sumChannel(a, b, c, d, 16), sumChannel(a, b, c, d, 8),
                sumChannel(a, b, c, d, 0), sumChannel(a, b, c, d, 24), 4);
    }

    private static int averagePacked(double r, double g, double b, double a, double weight) {
        return packed((int) Math.round(r / weight), (int) Math.round(g / weight),
                (int) Math.round(b / weight), (int) Math.round(a / weight));
    }

    record BoxSample(int packed, int occlusion) {}

    /** Integrate the source texels covered by one destination pixel, including fractional edges. */
    static BoxSample sampleBox(IntBinaryOperator texel, int width, int height, int targetW, int targetH,
                               int x, int y, boolean normals) {
        // For an expanding axis, retain nearest-neighbor selection on that axis.
        double left = width > targetW ? (double) x * width / targetW : center(x, width, targetW);
        double top = height > targetH ? (double) y * height / targetH : center(y, height, targetH);
        double right = width > targetW ? (x + 1 == targetW ? width : (double) (x + 1) * width / targetW) : left + 1;
        double bottom = height > targetH ? (y + 1 == targetH ? height : (double) (y + 1) * height / targetH) : top + 1;
        double r = 0, g = 0, b = 0, a = 0;
        int stopX = Math.min(width, (int) Math.ceil(right)), stopY = Math.min(height, (int) Math.ceil(bottom));
        for (int sy = (int) top; sy < stopY; sy++) {
            double overlapY = Math.min(bottom, sy + 1.0) - Math.max(top, sy);
            for (int sx = (int) left; sx < stopX; sx++) {
                double weight = overlapY * (Math.min(right, sx + 1.0) - Math.max(left, sx));
                int source = texel.applyAsInt(sx, sy);
                if (normals) {
                    double nx = normalComponent(source, 16), ny = normalComponent(source, 8);
                    double nz = normalZ(nx, ny);
                    double unitWeight = weight / Math.sqrt(nx * nx + ny * ny + nz * nz);
                    r += nx * unitWeight;
                    g += ny * unitWeight;
                    b += nz * unitWeight;
                    a += (source & 255) * weight;
                } else {
                    int decoded = decodePacked(source);
                    r += linearRoughness(source) * weight;
                    g += ((decoded >>> 8) & 255) * weight;
                    b += (decoded & 255) * weight;
                    a += (decoded >>> 24) * weight;
                }
            }
        }
        double area = (right - left) * (bottom - top);
        if (normals) {
            return new BoxSample(normal(r, g, b), (int) Math.round(a / area));
        }
        return new BoxSample(averagePacked(r, g, b, a, area), 255);
    }

    static int center(int pixel, int source, int target) {
        return (int) (((2L * pixel + 1) * source) / (2L * target));
    }

    private static int averageChannel(int a, int b, int c, int d, int shift) {
        return (sumChannel(a, b, c, d, shift) + 2) / 4;
    }

    private static int sumChannel(int a, int b, int c, int d, int shift) {
        return ((a >>> shift) & 255) + ((b >>> shift) & 255) + ((c >>> shift) & 255) + ((d >>> shift) & 255);
    }
}
