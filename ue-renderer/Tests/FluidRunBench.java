package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.Arrays;

/** Additional section metadata only. No MC tessellation, upload or frame-rate claims. */
public final class FluidRunBench {
    static volatile ByteBuffer sink;
    static final int QUADS = 2048;

    static ByteBuffer encode(ByteBuffer mesh, FluidRuns.Profile[] profiles, int width) {
        var runs = new FluidRuns(1);
        for (int i = 0; i < QUADS; ++i)
            runs.select(0, i, profiles[(i/width)%profiles.length], 5);
        for (int i = 0; i < QUADS; ++i)
            runs.emit(0, i, 5, i);
        return runs.finish(mesh, 36 + 101*QUADS, 0, 35389485);
    }

    public static void main(String[] args) {
        var mesh = ByteBuffer.allocate(5+36+101*QUADS+8);
        mesh.putInt(0,mesh.limit()-4).put(4,(byte)2).putInt(37,QUADS*4);
        var profiles = new FluidRuns.Profile[100];
        for (int i=0; i<profiles.length; ++i)
            profiles[i] = new FluidRuns.Profile("lab:pool_" + i, 1, 0xffffff, 255);
        for (int width : new int[]{2048, 16, 1}) {
            for (int j=0;j<500;j++) sink = encode(mesh,profiles,width);
            long[] data = new long[1000];
            for (int j=0;j<data.length;j++) {
                long start=System.nanoTime();
                sink=encode(mesh,profiles,width);
                data[j]=System.nanoTime()-start;
            }
            Arrays.sort(data);
            System.out.printf("width=%d quads=%d deltaBytes=%d p50_us=%.2f p95_us=%.2f%n",
                width, QUADS, sink.remaining()-mesh.remaining(), data[500]/1000.0, data[950]/1000.0);
        }
    }
}
