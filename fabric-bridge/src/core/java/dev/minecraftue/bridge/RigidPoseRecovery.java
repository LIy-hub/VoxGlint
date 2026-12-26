package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

final class RigidPoseRecovery {
    private static final int DYNAMIC_VERTEX_BYTES = 30;
    static final double MAX_POSITION_ERROR = 1.0e-3;
    static final double MAX_POSITION_ERROR_SQ = 1.0e-6;
    static final double EDGE_LENGTH_TOLERANCE = 2.0e-3;
    static final double MIN_ANCHOR_SPAN = 0.05;
    static final double MIN_ANCHOR_ALTITUDE = 0.02;
    static final double MIN_NORMAL_DOT = 0.96;

    record Anchors(int i0, int i1, int i2,
                   double ax0, double ay0, double az0, double ax1, double ay1, double az1,
                   double ax2, double ay2, double az2, double d01, double d02, double d12,
                   double u1x, double u1y, double u1z, double u2x, double u2y, double u2z,
                   double u3x, double u3y, double u3z, double cx, double cy, double cz) {}

    record Pose(double tx, double ty, double tz, float qx, float qy, float qz, float qw) {
        static final Pose IDENTITY = new Pose(0, 0, 0, 0, 0, 0, 1);
    }

    private RigidPoseRecovery() {}

    static Anchors selectAnchors(ByteBuffer vertices, int vertexCount) {
        if (!hasVertices(vertices, vertexCount)) {
            return null;
        }
        ByteBuffer input = vertices.slice().order(ByteOrder.BIG_ENDIAN);
        int first = 0;
        Vector origin = point(input, first);
        while (!origin.finite() && ++first < vertexCount) {
            origin = point(input, first);
        }
        if (first == vertexCount) {
            return null;
        }
        int i0 = farthest(input, vertexCount, origin);
        Vector a0 = point(input, i0);
        int i1 = farthest(input, vertexCount, a0);
        Vector a1 = point(input, i1);
        Vector edge = a1.minus(a0);
        double span = edge.length();
        if (span < MIN_ANCHOR_SPAN) {
            return null;
        }
        Vector u1 = edge.times(1 / span);
        int i2 = i0;
        double altitudeSq = 0;
        for (int i = 0; i < vertexCount; i++) {
            Vector candidate = point(input, i);
            if (candidate.finite()) {
                double distanceSq = candidate.minus(a0).cross(u1).lengthSquared();
                if (distanceSq > altitudeSq) {
                    altitudeSq = distanceSq;
                    i2 = i;
                }
            }
        }
        if (altitudeSq < MIN_ANCHOR_ALTITUDE * MIN_ANCHOR_ALTITUDE) {
            return null;
        }
        Vector a2 = point(input, i2);
        Vector secondEdge = a2.minus(a0);
        Vector perpendicular = secondEdge.minus(u1.times(secondEdge.dot(u1)));
        Vector u2 = perpendicular.times(1 / perpendicular.length());
        Vector u3 = u1.cross(u2);
        return new Anchors(i0, i1, i2, a0.x, a0.y, a0.z, a1.x, a1.y, a1.z, a2.x, a2.y, a2.z,
                span, secondEdge.length(), a2.minus(a1).length(), u1.x, u1.y, u1.z, u2.x, u2.y, u2.z,
                u3.x, u3.y, u3.z, (a0.x + a1.x + a2.x) / 3, (a0.y + a1.y + a2.y) / 3,
                (a0.z + a1.z + a2.z) / 3);
    }

    static Pose recover(ByteBuffer refVertices, Anchors anchors, ByteBuffer curVertices, int vertexCount) {
        if (anchors == null || refVertices.remaining() != curVertices.remaining()
                || !hasVertices(refVertices, vertexCount)) {
            return null;
        }
        ByteBuffer ref = refVertices.slice().order(ByteOrder.BIG_ENDIAN);
        ByteBuffer cur = curVertices.slice().order(ByteOrder.BIG_ENDIAN);
        int i0 = anchors.i0, i1 = anchors.i1, i2 = anchors.i2;
        if (!validIndex(i0, vertexCount) || !validIndex(i1, vertexCount) || !validIndex(i2, vertexCount)
                || !sameAttributes(ref, cur, i0 * DYNAMIC_VERTEX_BYTES)
                || !sameAttributes(ref, cur, i1 * DYNAMIC_VERTEX_BYTES)
                || !sameAttributes(ref, cur, i2 * DYNAMIC_VERTEX_BYTES)) {
            return null;
        }
        Vector b0 = point(cur, i0), b1 = point(cur, i1), b2 = point(cur, i2);
        Vector edge = b1.minus(b0), secondEdge = b2.minus(b0);
        double span = edge.length();
        if (!matchesLength(span, anchors.d01) || !matchesLength(secondEdge.length(), anchors.d02)
                || !matchesLength(b2.minus(b1).length(), anchors.d12)) {
            return null;
        }
        Vector w1 = edge.times(1 / span);
        Vector perpendicular = secondEdge.minus(w1.times(secondEdge.dot(w1)));
        double altitude = perpendicular.length();
        if (!(altitude >= MIN_ANCHOR_ALTITUDE * 0.5)) {
            return null;
        }
        Vector w2 = perpendicular.times(1 / altitude), w3 = w1.cross(w2);

        // Each row of W * U^T maps reference column vectors to current column vectors.
        double r00 = w1.x * anchors.u1x + w2.x * anchors.u2x + w3.x * anchors.u3x;
        double r01 = w1.x * anchors.u1y + w2.x * anchors.u2y + w3.x * anchors.u3y;
        double r02 = w1.x * anchors.u1z + w2.x * anchors.u2z + w3.x * anchors.u3z;
        double r10 = w1.y * anchors.u1x + w2.y * anchors.u2x + w3.y * anchors.u3x;
        double r11 = w1.y * anchors.u1y + w2.y * anchors.u2y + w3.y * anchors.u3y;
        double r12 = w1.y * anchors.u1z + w2.y * anchors.u2z + w3.y * anchors.u3z;
        double r20 = w1.z * anchors.u1x + w2.z * anchors.u2x + w3.z * anchors.u3x;
        double r21 = w1.z * anchors.u1y + w2.z * anchors.u2y + w3.z * anchors.u3y;
        double r22 = w1.z * anchors.u1z + w2.z * anchors.u2z + w3.z * anchors.u3z;
        double tx = (b0.x + b1.x + b2.x) / 3 - (r00 * anchors.cx + r01 * anchors.cy + r02 * anchors.cz);
        double ty = (b0.y + b1.y + b2.y) / 3 - (r10 * anchors.cx + r11 * anchors.cy + r12 * anchors.cz);
        double tz = (b0.z + b1.z + b2.z) / 3 - (r20 * anchors.cx + r21 * anchors.cy + r22 * anchors.cz);

        for (int offset = 0; offset < ref.limit(); offset += DYNAMIC_VERTEX_BYTES) {
            if (!sameAttributes(ref, cur, offset)) {
                return null;
            }
            double x = ref.getFloat(offset), y = ref.getFloat(offset + 4), z = ref.getFloat(offset + 8);
            double dx = r00 * x + r01 * y + r02 * z + tx - cur.getFloat(offset);
            double dy = r10 * x + r11 * y + r12 * z + ty - cur.getFloat(offset + 4);
            double dz = r20 * x + r21 * y + r22 * z + tz - cur.getFloat(offset + 8);
            if (!(dx * dx + dy * dy + dz * dz <= MAX_POSITION_ERROR_SQ)) {
                return null;
            }
            double nx = ref.get(offset + 24) / 127.0, ny = ref.get(offset + 25) / 127.0;
            double nz = ref.get(offset + 26) / 127.0;
            double mx = cur.get(offset + 24) / 127.0, my = cur.get(offset + 25) / 127.0;
            double mz = cur.get(offset + 26) / 127.0;
            double refLengthSq = nx * nx + ny * ny + nz * nz, curLengthSq = mx * mx + my * my + mz * mz;
            if (refLengthSq >= 0.25 && curLengthSq >= 0.25) {
                double dot = (r00 * nx + r01 * ny + r02 * nz) * mx + (r10 * nx + r11 * ny + r12 * nz) * my
                        + (r20 * nx + r21 * ny + r22 * nz) * mz;
                if (dot < MIN_NORMAL_DOT * Math.sqrt(refLengthSq * curLengthSq)) {
                    return null;
                }
            }
        }

        // Shepperd's branches divide by the largest usable quaternion component.
        double trace = r00 + r11 + r22;
        double qx, qy, qz, qw;
        if (trace > 0) {
            double s = 2 * Math.sqrt(1 + trace);
            qx = (r21 - r12) / s;
            qy = (r02 - r20) / s;
            qz = (r10 - r01) / s;
            qw = s / 4;
        } else if (r00 >= r11 && r00 >= r22) {
            double s = 2 * Math.sqrt(1 + r00 - r11 - r22);
            qx = s / 4;
            qy = (r01 + r10) / s;
            qz = (r02 + r20) / s;
            qw = (r21 - r12) / s;
        } else if (r11 >= r22) {
            double s = 2 * Math.sqrt(1 + r11 - r00 - r22);
            qx = (r01 + r10) / s;
            qy = s / 4;
            qz = (r12 + r21) / s;
            qw = (r02 - r20) / s;
        } else {
            double s = 2 * Math.sqrt(1 + r22 - r00 - r11);
            qx = (r02 + r20) / s;
            qy = (r12 + r21) / s;
            qz = s / 4;
            qw = (r10 - r01) / s;
        }
        return normalizedPose(tx, ty, tz, qx, qy, qz, qw);
    }

    static Pose alignSign(Pose pose, float prevQx, float prevQy, float prevQz, float prevQw) {
        double dot = (double) pose.qx * prevQx + (double) pose.qy * prevQy
                + (double) pose.qz * prevQz + (double) pose.qw * prevQw;
        return dot < 0 ? new Pose(pose.tx, pose.ty, pose.tz, -pose.qx, -pose.qy, -pose.qz, -pose.qw) : pose;
    }

    static Pose compose(double baseX, double baseY, double baseZ,
                        float baseQx, float baseQy, float baseQz, float baseQw, Pose localPose) {
        double bx = baseQx, by = baseQy, bz = baseQz, bw = baseQw;
        double inverseLength = 1 / Math.sqrt(bx * bx + by * by + bz * bz + bw * bw);
        bx *= inverseLength;
        by *= inverseLength;
        bz *= inverseLength;
        bw *= inverseLength;
        Vector axis = new Vector(bx, by, bz);
        Vector localPosition = new Vector(localPose.tx, localPose.ty, localPose.tz);
        Vector twiceCross = axis.cross(localPosition).times(2);
        Vector crossAgain = axis.cross(twiceCross);
        double lx = localPose.qx, ly = localPose.qy, lz = localPose.qz, lw = localPose.qw;
        return normalizedPose(baseX + localPosition.x + bw * twiceCross.x + crossAgain.x,
                baseY + localPosition.y + bw * twiceCross.y + crossAgain.y,
                baseZ + localPosition.z + bw * twiceCross.z + crossAgain.z,
                bw * lx + bx * lw + by * lz - bz * ly, bw * ly - bx * lz + by * lw + bz * lx,
                bw * lz + bx * ly - by * lx + bz * lw, bw * lw - bx * lx - by * ly - bz * lz);
    }

    private static Pose normalizedPose(double tx, double ty, double tz, double qx, double qy, double qz, double qw) {
        double length = Math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
        if (!Double.isFinite(tx) || !Double.isFinite(ty) || !Double.isFinite(tz)
                || !Double.isFinite(length) || length == 0) {
            return null;
        }
        float x = (float) (qx / length), y = (float) (qy / length), z = (float) (qz / length), w = (float) (qw / length);
        double lengthSq = (double) x * x + (double) y * y + (double) z * z + (double) w * w;
        return Math.abs(lengthSq - 1) <= 1.0e-4 ? new Pose(tx, ty, tz, x, y, z, w) : null;
    }

    private static boolean hasVertices(ByteBuffer input, int count) {
        return count >= 3 && input.remaining() == (long) count * DYNAMIC_VERTEX_BYTES;
    }

    private static boolean validIndex(int index, int count) {
        return index >= 0 && index < count;
    }

    private static boolean matchesLength(double current, double reference) {
        return Math.abs(current - reference) <= EDGE_LENGTH_TOLERANCE;
    }

    private static boolean sameAttributes(ByteBuffer a, ByteBuffer b, int offset) {
        // Float comparison accepts signed zero and rejects NaN, including identical NaN bit patterns.
        return a.getFloat(offset + 12) == b.getFloat(offset + 12) && a.getFloat(offset + 16) == b.getFloat(offset + 16)
                && a.getInt(offset + 20) == b.getInt(offset + 20) && a.get(offset + 27) == b.get(offset + 27)
                && a.getShort(offset + 28) == b.getShort(offset + 28);
    }

    private static Vector point(ByteBuffer input, int index) {
        int offset = index * DYNAMIC_VERTEX_BYTES;
        return new Vector(input.getFloat(offset), input.getFloat(offset + 4), input.getFloat(offset + 8));
    }

    private static int farthest(ByteBuffer input, int count, Vector origin) {
        int bestIndex = 0;
        double bestDistanceSq = -1;
        for (int i = 0; i < count; i++) {
            Vector candidate = point(input, i);
            if (candidate.finite()) {
                double distanceSq = candidate.minus(origin).lengthSquared();
                if (distanceSq > bestDistanceSq) {
                    bestDistanceSq = distanceSq;
                    bestIndex = i;
                }
            }
        }
        return bestIndex;
    }

    private record Vector(double x, double y, double z) {
        boolean finite() {
            return Double.isFinite(x) && Double.isFinite(y) && Double.isFinite(z);
        }

        Vector minus(Vector other) {
            return new Vector(x - other.x, y - other.y, z - other.z);
        }

        Vector times(double scale) {
            return new Vector(x * scale, y * scale, z * scale);
        }

        Vector cross(Vector other) {
            return new Vector(y * other.z - z * other.y, z * other.x - x * other.z, x * other.y - y * other.x);
        }

        double dot(Vector other) {
            return x * other.x + y * other.y + z * other.z;
        }

        double lengthSquared() {
            return dot(this);
        }

        double length() {
            return Math.sqrt(lengthSquared());
        }
    }
}
