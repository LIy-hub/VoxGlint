package dev.minecraftue.bridge;

final class LegacyColor {
    private LegacyColor() {}
    static int fromABGR(int value) { return (value & 0xff00ff00) | (red(value) | (blue(value) << 16)); }
    static int red(int color) { return color >> 16 & 255; }
    static int green(int color) { return color >> 8 & 255; }
    static int blue(int color) { return color & 255; }
    static int alpha(int color) { return color >>> 24; }
    static int color(int alpha, int rgb) { return alpha << 24 | rgb & 0xffffff; }
    static int scaleRGB(int color, float shade) {
        return color(alpha(color), (int) (red(color) * shade) << 16
                | (int) (green(color) * shade) << 8 | (int) (blue(color) * shade));
    }
    private static final double[] LINEAR = new double[256];
    static {
        for (int i = 0; i < LINEAR.length; i++) LINEAR[i] = Math.pow(i / 255.0, 2.2);
    }
    private static int mean(int a, int b, int c, int d) {
        double value = (LINEAR[a] + LINEAR[b] + LINEAR[c] + LINEAR[d]) * 0.25;
        return (int) Math.round(Math.pow(value, 1.0 / 2.2) * 255.0);
    }
    static int meanLinear(int a, int b, int c, int d) {
        return mean(red(a), red(b), red(c), red(d)) << 16 | mean(green(a), green(b), green(c), green(d)) << 8
                | mean(blue(a), blue(b), blue(c), blue(d));
    }
    static int color(float alpha, int rgb) { return color(BridgeMath.clamp((int) (alpha * 255), 0, 255), rgb); }
    static int multiplyAlpha(int argb, float factor) { return color(Math.round(alpha(argb) * factor), argb); }
    static int white(float alpha) { return color(alpha, 0xffffff); }
}
