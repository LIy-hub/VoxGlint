package dev.minecraftue.bridge;

/** Worker-side copy of Voxy's perspective footprint test. Coordinates remain camera-relative in double precision. */
final class VoxyLodProjection {
    record Camera(int scene, int teleport, int viewport, int width, int height,
                  double x, double y, double z, float fx, float fy, float fz, float ux, float uy, float uz,
                  float scaleX, float scaleY, float offsetX, float offsetY) {
        boolean sameView(Camera other) {
            if (other == null || scene != other.scene || teleport != other.teleport || viewport != other.viewport
                    || width != other.width || height != other.height) return false;
            double dx = x - other.x, dy = y - other.y, dz = z - other.z;
            return dx * dx + dy * dy + dz * dz < 16.0
                    && fx * other.fx + fy * other.fy + fz * other.fz > 0.9994
                    && ux * other.ux + uy * other.uy + uz * other.uz > 0.9994
                    && Math.abs(scaleX - other.scaleX) < other.scaleX * 0.01f
                    && Math.abs(scaleY - other.scaleY) < other.scaleY * 0.01f
                    && Math.abs(offsetX - other.offsetX) < 0.01f && Math.abs(offsetY - other.offsetY) < 0.01f;
        }
    }

    private final Camera camera;
    private final double rightX, rightY, rightZ;
    private final double threshold;
    private final double[] screenX = new double[8];
    private final double[] screenY = new double[8];

    VoxyLodProjection(Camera camera, float subdivisionSize) {
        this.camera = camera;
        rightX = camera.fy * camera.uz - camera.fz * camera.uy;
        rightY = camera.fz * camera.ux - camera.fx * camera.uz;
        rightZ = camera.fx * camera.uy - camera.fy * camera.ux;
        threshold = (double) subdivisionSize * subdivisionSize;
    }

    static VoxyLodProjection update(VoxyLodProjection current, Camera next, float subdivisionSize) {
        double threshold = (double) subdivisionSize * subdivisionSize;
        if (current != null && current.threshold == threshold && next.sameView(current.camera)) return current;
        return new VoxyLodProjection(next, subdivisionSize);
    }

    Camera camera() { return camera; }

    boolean splits(double area) { return area > threshold; }

    boolean wants(long key, int radius) {
        if (!VoxyLodIndex.within(key, camera.x, camera.z, radius) || area(key) < 0) return false;
        while (VoxyLodProvider.detail(key) < VoxyLodIndex.ROOT_DETAIL) {
            key = VoxyLodIndex.parent(key);
            if (!splits(area(key))) return false;
        }
        return true;
    }

    double area(long key) {
        int edge = VoxyLodProvider.EDGE << VoxyLodProvider.detail(key);
        return area(VoxyLodProvider.x(key) * edge, VoxyLodProvider.y(key) * edge, VoxyLodProvider.z(key) * edge, edge);
    }

    double area(int x, int y, int z, int edge) {
        double baseX = x - camera.x, baseY = y - camera.y, baseZ = z - camera.z;
        int outside = 31;
        boolean clipsNear = false;
        for (int corner = 0; corner < 8; corner++) {
            double dx = baseX + ((corner & 1) != 0 ? edge : 0);
            double dy = baseY + ((corner & 2) != 0 ? edge : 0);
            double dz = baseZ + ((corner & 4) != 0 ? edge : 0);
            double w = dx * camera.fx + dy * camera.fy + dz * camera.fz;
            double px = (dx * rightX + dy * rightY + dz * rightZ) * camera.scaleX + camera.offsetX * w;
            double py = (dx * camera.ux + dy * camera.uy + dz * camera.uz) * camera.scaleY + camera.offsetY * w;
            int planes = (px < -w ? 1 : 0) | (px > w ? 2 : 0) | (py < -w ? 4 : 0) | (py > w ? 8 : 0)
                    | (w <= 0.1 ? 16 : 0);
            outside &= planes;
            if (w <= 0.1) {
                clipsNear = true;
            } else {
                screenX[corner] = px / w;
                screenY[corner] = py / w;
            }
        }
        if (outside != 0) return -1;
        if (clipsNear) return Double.POSITIVE_INFINITY;
        // NDC covers [-1,1]. Voxy averages six projected faces before measuring them in viewport units.
        return (faces(0, 1, 2, 4) + faces(7, 6, 5, 3)) * (camera.width * (double) camera.height / 8);
    }

    private double faces(int origin, int a, int b, int c) {
        double ax = screenX[a] - screenX[origin], ay = screenY[a] - screenY[origin];
        double bx = screenX[b] - screenX[origin], by = screenY[b] - screenY[origin];
        double cx = screenX[c] - screenX[origin], cy = screenY[c] - screenY[origin];
        return Math.abs(ax * by - ay * bx) + Math.abs(ax * cy - ay * cx) + Math.abs(cx * by - cy * bx);
    }
}
