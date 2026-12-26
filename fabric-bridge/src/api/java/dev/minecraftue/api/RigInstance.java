package dev.minecraftue.api;

import java.util.Map;
import java.util.Objects;

public record RigInstance(RigidRig rig, PartPose root, Map<String, PartPose> poses, Visibility visibility) {
    public RigInstance {
        Objects.requireNonNull(rig);
        Objects.requireNonNull(root);
        Objects.requireNonNull(visibility);
        poses = Map.copyOf(poses);
        if (!rig.parts().keySet().containsAll(poses.keySet())) throw new IllegalArgumentException("Unknown rig part");
    }

    /** Right-handed Minecraft space. Quaternion order is x, y, z, w. Scale is uniform. */
    public record PartPose(double x, double y, double z, float qx, float qy, float qz, float qw, float scale) {
        public static final PartPose IDENTITY = at(0, 0, 0);

        public PartPose {
            float norm = qx * qx + qy * qy + qz * qz + qw * qw;
            if (!(Math.abs(x) <= 32_000_000 && Math.abs(y) <= 32_000_000 && Math.abs(z) <= 32_000_000
                    && Math.abs(norm - 1) <= 0.005f && scale > 0 && scale <= 64)) {
                throw new IllegalArgumentException("Invalid rigid pose");
            }
            float inverse = (float) (1 / Math.sqrt(norm));
            qx *= inverse;
            qy *= inverse;
            qz *= inverse;
            qw *= inverse;
        }

        public static PartPose at(double x, double y, double z) {
            return new PartPose(x, y, z, 0, 0, 0, 1, 1);
        }

        public double[] transform(double localX, double localY, double localZ) {
            double dx = localX * scale, dy = localY * scale, dz = localZ * scale;
            double tx = 2 * (qy * dz - qz * dy);
            double ty = 2 * (qz * dx - qx * dz);
            double tz = 2 * (qx * dy - qy * dx);
            return new double[]{x + dx + qw * tx + qy * tz - qz * ty,
                    y + dy + qw * ty + qz * tx - qx * tz,
                    z + dz + qw * tz + qx * ty - qy * tx};
        }

        public PartPose compose(PartPose child) {
            double[] p = transform(child.x, child.y, child.z);
            return new PartPose(p[0], p[1], p[2],
                    qw * child.qx + qx * child.qw + qy * child.qz - qz * child.qy,
                    qw * child.qy - qx * child.qz + qy * child.qw + qz * child.qx,
                    qw * child.qz + qx * child.qy - qy * child.qx + qz * child.qw,
                    qw * child.qw - qx * child.qx - qy * child.qy - qz * child.qz, scale * child.scale);
        }
    }
}
