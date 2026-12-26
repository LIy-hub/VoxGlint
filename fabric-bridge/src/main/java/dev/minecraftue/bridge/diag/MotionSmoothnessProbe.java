package dev.minecraftue.bridge.diag;

import java.util.Arrays;

public final class MotionSmoothnessProbe {
    public static final int CAPACITY = 4096;
    private static final long MAX_GAP = 250_000_000L;
    private static final double MIN_STEP = 1e-6;
    private final long[] time = new long[CAPACITY];
    private final long[] epoch = new long[CAPACITY];
    private final boolean[] paused = new boolean[CAPACITY];
    private final double[][] pose = new double[6][CAPACITY];
    private final long[][] phases = new long[4][CAPACITY];
    private int next;
    private int size;

    public record Percentiles(int samples, double p50Ms, double p95Ms, double p99Ms, double maxMs) {}
    public record Summary(int frames, int linearSamples, int angularSamples, int reversals, int angularReversals,
                          double linearCvPercent, double angularCvPercent,
                          int linearStutterFrames, int angularStutterFrames, boolean truncated, double coveredSeconds,
                          Percentiles frameSetup, Percentiles extraction, Percentiles dynamicCapture,
                          Percentiles renderAndPresent) {}

    public void sample(long now, long teleportEpoch, boolean isPaused, double x, double y, double z,
                       double fx, double fy, double fz, long setup, long extract, long dynamic, long present) {
        time[next] = now;
        epoch[next] = teleportEpoch;
        paused[next] = isPaused;
        pose[0][next] = x;
        pose[1][next] = y;
        pose[2][next] = z;
        pose[3][next] = fx;
        pose[4][next] = fy;
        pose[5][next] = fz;
        phases[0][next] = setup;
        phases[1][next] = extract;
        phases[2][next] = dynamic;
        phases[3][next] = present;
        next = (next + 1) % CAPACITY;
        if (size < CAPACITY) size++;
    }

    public Summary summarize(long since, long through) {
        Movement linear = new Movement();
        Movement angular = new Movement();
        long[][] values = new long[4][size];
        int[] counts = new int[4];
        int frames = 0;
        int previous = -1;
        int first = -1;
        int oldest = (next - size + CAPACITY) % CAPACITY;
        boolean truncated = size == CAPACITY && time[oldest] > since;
        for (int offset = 0; offset < size; offset++) {
            int i = (oldest + offset) % CAPACITY;
            if (time[i] < since || time[i] > through) continue;
            if (first < 0) first = i;
            frames++;
            for (int stage = 0; stage < phases.length; stage++) {
                long value = phases[stage][i];
                if (value >= 0) values[stage][counts[stage]++] = value;
            }
            long dt = previous < 0 ? 0 : time[i] - time[previous];
            if (dt > 0 && dt <= MAX_GAP && !paused[i] && !paused[previous] && epoch[i] == epoch[previous]) {
                double rate = 1e9 / dt;
                linear.step(pose[0][i] - pose[0][previous], pose[1][i] - pose[1][previous],
                        pose[2][i] - pose[2][previous], rate, Double.NaN);
                double ax = pose[3][previous], ay = pose[4][previous], az = pose[5][previous];
                double bx = pose[3][i], by = pose[4][i], bz = pose[5][i];
                angular.step(ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx,
                        rate, ax * bx + ay * by + az * bz);
            } else {
                linear.end();
                angular.end();
            }
            previous = i;
        }
        linear.end();
        angular.end();
        return new Summary(frames, linear.samples, angular.samples, linear.reversals, angular.reversals,
                linear.cv(), angular.cv(), linear.stutterFrames, angular.stutterFrames, truncated,
                first < 0 ? 0 : (time[previous] - time[first]) / 1e9,
                percentiles(values[0], counts[0]), percentiles(values[1], counts[1]),
                percentiles(values[2], counts[2]), percentiles(values[3], counts[3]));
    }

    private static Percentiles percentiles(long[] values, int count) {
        if (count == 0) return new Percentiles(0, 0, 0, 0, 0);
        Arrays.sort(values, 0, count);
        return new Percentiles(count, percentile(values, count, .50), percentile(values, count, .95),
                percentile(values, count, .99), values[count - 1] / 1e6);
    }

    private static double percentile(long[] data, int n, double quantile) {
        return data[(int) Math.ceil(n * quantile) - 1] / 1e6;
    }

    private static final class Movement {
        private int segmentCount;
        private double mean, m2, normalizedVariance;
        private int samples, reversals, varianceSamples;
        private int pendingZeros, stutterFrames;
        private int backwards, forward;
        private double dx, dy, dz;

        void step(double x, double y, double z, double rate, double angularDot) {
            double length = Math.sqrt(x*x + y*y + z*z);
            if (!Double.isFinite(length) || (!Double.isNaN(angularDot) && !Double.isFinite(angularDot))) {
                end();
                return;
            }
            double step = Double.isNaN(angularDot) ? length : Math.toDegrees(Math.atan2(length, angularDot));
            if (step <= MIN_STEP) {
                if (segmentCount > 0 && ++pendingZeros == 3) end();
                return;
            }
            stutterFrames += pendingZeros;
            while (pendingZeros > 0) {
                addSpeed(0);
                pendingZeros--;
            }
            addSpeed(step * rate);
            if (length <= MIN_STEP) return;
            x /= length;
            y /= length;
            z /= length;
            double dot = x*dx + y*dy + z*dz;
            if (forward >= 2 && dot < -.75) {
                if (++backwards == 3) {
                    // A sustained turn establishes a new direction.
                    dx = x;
                    dy = y;
                    dz = z;
                    forward = 1;
                    backwards = 0;
                }
            } else {
                if (backwards > 0 && dot > .75) reversals++;
                backwards = 0;
                forward = dot > .75 ? forward + 1 : 1;
                dx = x;
                dy = y;
                dz = z;
            }
        }

        private void addSpeed(double speed) {
            double delta = speed - mean;
            mean += delta / ++segmentCount;
            m2 += delta * (speed - mean);
        }

        void end() {
            // Pool within-segment relative variance. Different steady speeds across cuts do not add jitter.
            if (segmentCount >= 2 && mean > 0) {
                normalizedVariance += m2 / (mean * mean);
                samples += segmentCount;
                varianceSamples += segmentCount - 1;
            }
            pendingZeros = 0;
            segmentCount = 0;
            mean = m2 = 0;
            forward = backwards = 0;
            dx = dy = dz = 0;
        }

        double cv() { return varianceSamples == 0 ? 0 : 100 * Math.sqrt(Math.max(0, normalizedVariance / varianceSamples)); }
    }
}
