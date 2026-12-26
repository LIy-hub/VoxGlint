package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import static dev.minecraftue.bridge.BridgeWire.DYNAMIC_VERTEX_BYTES;
import static dev.minecraftue.bridge.RigidPoseRecovery.*;

public final class RigidPoseContract {
    private static final Point[] POINTS = {
            new Point(0, 0, 0), new Point(1.45, 0.1, 0.2), new Point(0.2, -0.2, 1.15),
            new Point(-0.12, 1.3, -0.1), new Point(0.32, 0.41, 0.53), new Point(0.5, 0.6, 0.25)
    };
    private static final Point NORMAL = new Point(0, 0, 1);
    private static final Pose TILTED = rotation(1, 2, -3, Math.toRadians(73), 2.3, -3.7, 1.1);

    public static void main(String[] args) {
        arbitraryRotation();
        singularRotations();
        vanillaItemYaw();
        degeneratePrefix();
        degenerateMeshes();
        nonRigidChanges();
        changedOverlay();
        changedAttributes();
        staleNormals();
        quaternionSign();
        composedTransform();
        phasedSampling();
        System.out.println("Rigid pose contract passed (12 cases)");
    }

    private static void arbitraryRotation() {
        // Exercise sliced ranges and ensure reads neither advance the buffers nor depend on the view's byte order.
        ByteBuffer ref = vertices(POINTS, Pose.IDENTITY, true, 7);
        ByteBuffer cur = vertices(POINTS, TILTED, true, 11);
        ref.order(ByteOrder.LITTLE_ENDIAN);
        Pose recovered = solve(ref, cur, POINTS.length);
        require(recovered != null && dot(recovered, TILTED) > 0.9999, "Arbitrary quaternion");
        require(ref.position() == 7 && cur.position() == 11, "Buffer positions");
        requireTransform(POINTS, recovered, TILTED, 1.0e-4);
        require(solve(ref, cur, POINTS.length - 1) == null, "Mismatched vertex count");
        ByteBuffer invalid = vertices(POINTS, TILTED, true, 0);
        invalid.putFloat(0, Float.POSITIVE_INFINITY);
        require(solve(vertices(POINTS, Pose.IDENTITY, true, 0), invalid, POINTS.length) == null, "Non-finite position");
    }

    private static void singularRotations() {
        Pose[] turns = {Pose.IDENTITY, new Pose(0, 0, 0, 1, 0, 0, 0), new Pose(0, 0, 0, 0, 1, 0, 0),
                new Pose(0, 0, 0, 0, 0, 1, 0)};
        ByteBuffer ref = vertices(POINTS, Pose.IDENTITY, true, 0);
        for (Pose turn : turns) {
            Pose recovered = solve(ref, vertices(POINTS, turn, true, 0), POINTS.length);
            require(recovered != null && Math.abs(dot(recovered, turn)) > 0.9999, "Shepperd branch for " + turn);
            require(Math.abs(dot(recovered, recovered) - 1) <= 1.0e-4, "Finite unit quaternion");
            requireTransform(POINTS, recovered, turn, 1.0e-4);
        }
    }

    private static void vanillaItemYaw() {
        double yaw = 1.23;
        Pose vanilla = new Pose(0, 0, 0, 0, (float) Math.sin(yaw / 2), 0, (float) Math.cos(yaw / 2));
        Pose recovered = solve(vertices(POINTS, Pose.IDENTITY, true, 0), vertices(POINTS, vanilla, true, 0), POINTS.length);
        require(recovered != null && Math.abs(dot(recovered, vanilla)) > 0.9999, "Positive vanilla item yaw");
        requireTransform(POINTS, recovered, vanilla, 1.0e-4);
    }

    private static void degeneratePrefix() {
        Point[] prefixed = {new Point(0, 0, 0), new Point(0.00001, 0, 0), new Point(0.00002, 0, 0),
                new Point(0.00003, 0, 0), POINTS[1], POINTS[2], POINTS[3]};
        ByteBuffer ref = vertices(prefixed, Pose.IDENTITY, true, 0);
        ByteBuffer cur = vertices(prefixed, TILTED, true, 0);
        Pose recovered = solve(ref, cur, prefixed.length);
        require(recovered != null, "Anchor search past degenerate prefix");
        requireTransform(prefixed, recovered, TILTED, 1.0e-4);
        ref.putFloat(0, Float.NaN);
        ref.putFloat(DYNAMIC_VERTEX_BYTES, Float.NEGATIVE_INFINITY);
        require(selectAnchors(ref, prefixed.length) != null, "Anchor selection skips non-finite points");
        require(solve(ref, cur, prefixed.length) == null, "Non-finite reference fails full validation");
    }

    private static void degenerateMeshes() {
        Point[] line = {new Point(0, 0, 0), new Point(1, 0, 0), new Point(-1, 0, 0)};
        Point[] collapsed = {POINTS[1], POINTS[1], POINTS[1]};
        require(selectAnchors(vertices(line, Pose.IDENTITY, true, 0), line.length) == null, "Collinear vertices");
        require(selectAnchors(vertices(collapsed, Pose.IDENTITY, true, 0), collapsed.length) == null, "Collapsed vertices");
        require(selectAnchors(ByteBuffer.allocate(0), 0) == null, "Fewer than three vertices");
    }

    private static void nonRigidChanges() {
        ByteBuffer ref = vertices(POINTS, Pose.IDENTITY, true, 0);
        ByteBuffer displaced = vertices(POINTS, Pose.IDENTITY, true, 0);
        int offset = (POINTS.length - 1) * DYNAMIC_VERTEX_BYTES;
        displaced.putFloat(offset, displaced.getFloat(offset) + 0.005f);
        require(solve(ref, displaced, POINTS.length) == null, "Single-point deformation");
        Point[] scaled = new Point[POINTS.length];
        Point[] mirrored = new Point[POINTS.length];
        for (int i = 0; i < POINTS.length; i++) {
            Point p = POINTS[i];
            scaled[i] = p.times(1.02);
            mirrored[i] = new Point(-p.x, p.y, p.z);
        }
        require(solve(ref, vertices(scaled, Pose.IDENTITY, true, 0), POINTS.length) == null, "Uniform scale");
        require(solve(ref, vertices(mirrored, Pose.IDENTITY, true, 0), POINTS.length) == null, "Reflection");
    }

    private static void changedOverlay() {
        requireAttributeChangeRejected(28, "damage overlay on a non-anchor vertex");
    }

    private static void changedAttributes() {
        requireAttributeChangeRejected(27, "packed light");
        requireAttributeChangeRejected(20, "RGBA");
        requireAttributeChangeRejected(12, "U");
        requireAttributeChangeRejected(16, "V");
        requireAttributeChangeRejected(29, "glint");

        ByteBuffer ref = vertices(POINTS, Pose.IDENTITY, true, 0);
        ByteBuffer cur = vertices(POINTS, TILTED, true, 0);
        int uv = selectAnchors(ref, POINTS.length).i0() * DYNAMIC_VERTEX_BYTES + 12;
        ref.putFloat(uv, -0.0f);
        cur.putFloat(uv, +0.0f);
        require(solve(ref, cur, POINTS.length) != null, "Signed-zero UVs compare equal");
        ref.putFloat(uv, Float.NaN);
        cur.putFloat(uv, Float.NaN);
        require(solve(ref, cur, POINTS.length) == null, "NaN UVs are rejected");
    }

    private static void staleNormals() {
        ByteBuffer ref = vertices(POINTS, Pose.IDENTITY, true, 0);
        require(solve(ref, vertices(POINTS, TILTED, false, 0), POINTS.length) == null, "Stale normal after rotation");
    }

    private static void quaternionSign() {
        Pose negative = new Pose(TILTED.tx(), TILTED.ty(), TILTED.tz(), -TILTED.qx(), -TILTED.qy(), -TILTED.qz(), -TILTED.qw());
        require(dot(negative, TILTED) < 0, "Opposed representations");
        Pose aligned = alignSign(negative, TILTED.qx(), TILTED.qy(), TILTED.qz(), TILTED.qw());
        require(aligned.equals(TILTED), "Quaternion sign alignment preserves translation and rotation");
        require(alignSign(aligned, TILTED.qx(), TILTED.qy(), TILTED.qz(), TILTED.qw()).equals(aligned), "Positive dot stays aligned");
    }

    private static void composedTransform() {
        Pose base = rotation(-2, 1, 0.4, -1.4, 31, 48, -121);
        Pose total = compose(base.tx(), base.ty(), base.tz(), base.qx(), base.qy(), base.qz(), base.qw(), TILTED);
        require(total != null && Math.abs(dot(total, total) - 1) <= 1.0e-4, "Composed unit quaternion");
        for (Point point : POINTS) {
            require(apply(total, point).minus(apply(base, apply(TILTED, point))).length() < 1.0e-5, "Base/local composition order");
        }
    }

    private static void phasedSampling() {
        double near = 24 * 24, middle = 40 * 40, far = 64 * 64;
        require(DynamicSelection.samplingStrideForDistanceSq(0) == 1, "Zero distance");
        require(DynamicSelection.samplingStrideForDistanceSq(near) == 1, "24 m boundary");
        require(DynamicSelection.samplingStrideForDistanceSq(Math.nextUp(near)) == 2, "Beyond 24 m");
        require(DynamicSelection.samplingStrideForDistanceSq(middle) == 2, "40 m boundary");
        require(DynamicSelection.samplingStrideForDistanceSq(Math.nextUp(middle)) == 4, "Beyond 40 m");
        require(DynamicSelection.samplingStrideForDistanceSq(far) == 4, "64 m boundary");
        int[] phases = new int[4];
        for (int i = 0; i < 100; i++) {
            int hash = (i - 50) << 12;
            int middleSamples = 0, farSamples = 0;
            for (int tick = 0; tick < 4; tick++) {
                require(DynamicSelection.shouldSampleThisTick(tick, hash, 4, false), "Immediate capture on cache miss");
                require(DynamicSelection.shouldSampleThisTick(tick, hash, 1, true), "Full-rate near tier");
                if (DynamicSelection.shouldSampleThisTick(tick, hash, 2, true)) middleSamples++;
                if (DynamicSelection.shouldSampleThisTick(tick, hash, 4, true)) {
                    farSamples++;
                    phases[tick]++;
                }
            }
            require(middleSamples == 2 && farSamples == 1, "One stable phase per object and stride");
        }
        for (int count : phases) {
            require(count >= 15 && count <= 35, "Balanced phases, got " + count + " of 100");
        }
    }

    private static void requireAttributeChangeRejected(int field, String label) {
        ByteBuffer ref = vertices(POINTS, Pose.IDENTITY, true, 0);
        ByteBuffer cur = vertices(POINTS, TILTED, true, 0);
        Anchors anchors = selectAnchors(ref, POINTS.length);
        int nonAnchor = 0;
        while (nonAnchor == anchors.i0() || nonAnchor == anchors.i1() || nonAnchor == anchors.i2()) nonAnchor++;
        int offset = nonAnchor * DYNAMIC_VERTEX_BYTES + field;
        cur.put(offset, (byte) (cur.get(offset) ^ 1));
        require(recover(ref, anchors, cur, POINTS.length) == null, "Reject changed " + label);
    }

    private static ByteBuffer vertices(Point[] points, Pose pose, boolean rotateNormal, int prefix) {
        ByteBuffer data = ByteBuffer.allocate(prefix + points.length * DYNAMIC_VERTEX_BYTES).position(prefix);
        Point normal = rotateNormal ? rotate(pose, NORMAL) : NORMAL;
        for (int i = 0; i < points.length; i++) {
            Point p = apply(pose, points[i]);
            data.putFloat((float) p.x).putFloat((float) p.y).putFloat((float) p.z)
                    .putFloat(i * 0.1f).putFloat(i * 0.17f).putInt(0xA34158FF - 256 * i)
                    .put(pack(normal.x)).put(pack(normal.y)).put(pack(normal.z))
                    .put((byte) (200 + i)).put((byte) 0).put((byte) 127);
        }
        return data.flip().position(prefix);
    }

    private static byte pack(double component) {
        return (byte) Math.round(127 * component);
    }

    private static Pose solve(ByteBuffer ref, ByteBuffer cur, int count) {
        return recover(ref, selectAnchors(ref, count), cur, count);
    }

    private static Pose rotation(double x, double y, double z, double angle, double tx, double ty, double tz) {
        double scale = Math.sin(angle / 2) / Math.sqrt(x * x + y * y + z * z);
        return new Pose(tx, ty, tz, (float) (x * scale), (float) (y * scale), (float) (z * scale), (float) Math.cos(angle / 2));
    }

    private static Point apply(Pose pose, Point p) {
        Point rotated = rotate(pose, p);
        return new Point(rotated.x + pose.tx(), rotated.y + pose.ty(), rotated.z + pose.tz());
    }

    private static Point rotate(Pose pose, Point p) {
        double x = pose.qx(), y = pose.qy(), z = pose.qz(), w = pose.qw();
        return new Point((1 - 2 * (y * y + z * z)) * p.x + 2 * (x * y - w * z) * p.y + 2 * (x * z + w * y) * p.z,
                2 * (x * y + w * z) * p.x + (1 - 2 * (x * x + z * z)) * p.y + 2 * (y * z - w * x) * p.z,
                2 * (x * z - w * y) * p.x + 2 * (y * z + w * x) * p.y + (1 - 2 * (x * x + y * y)) * p.z);
    }

    private static double dot(Pose a, Pose b) {
        return (double) a.qx() * b.qx() + (double) a.qy() * b.qy() + (double) a.qz() * b.qz() + (double) a.qw() * b.qw();
    }

    private static void requireTransform(Point[] points, Pose actual, Pose expected, double tolerance) {
        for (Point point : points) {
            require(apply(actual, point).minus(apply(expected, point)).length() < tolerance, "Vertex residual below " + tolerance);
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private record Point(double x, double y, double z) {
        Point times(double scale) { return new Point(x * scale, y * scale, z * scale); }
        Point minus(Point other) { return new Point(x - other.x, y - other.y, z - other.z); }
        double length() { return Math.sqrt(x * x + y * y + z * z); }
    }
}
