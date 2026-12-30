package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.io.ByteArrayOutputStream;

/** Transform the logical P3 fixture through the same final-order run encoder as Minecraft. */
public final class FluidWorldFixture {
    private static final int QUAD = 101;

    public static void main(String[] args) throws Exception {
        var src = ByteBuffer.wrap(Files.readAllBytes(Path.of(args[0])));
        int kinds = Integer.parseInt(args[2]);
        boolean optics = args.length > 3 && args[3].equals("appearance");
        boolean vanilla = args.length > 3 && args[3].equals("vanilla");
        var water = new FluidRuns.Profile[kinds];
        for (int i=0; i<kinds; i++)
            water[i] = optics ? new FluidRuns.Profile("lab:pool_" + i, 2,
                    i%2==0 ? 0xb41206 : 0x19a3dd, 60, i%2==0 ? 0x4205 : 0x6650, 0x301000)
                    : new FluidRuns.Profile("lab:pool_" + i, 2, 0xff2244, 60);
        var melt = optics ? new FluidRuns.Profile("lab:melt", 3, 0xffaaaa, 192, 0x4dcf, 0xc65522)
                : new FluidRuns.Profile("lab:melt", 3, 0xffffff, 192);
        var output = new ByteArrayOutputStream();
        int before=0, after=0, sections=0;
        while (src.hasRemaining()) {
            int length = src.getInt(src.position())+4;
            var frame = ByteBuffer.wrap(new byte[length]);
            src.get(frame.array());
            if (frame.get(4)==2) {
                int[] sizes = new int[6];
                int geo = 36;
                for (int i=0; i<6; i++) {
                    sizes[i] = frame.getInt(17+i*4)/4;
                    geo += sizes[i]*QUAD;
                }
                int shores = frame.getInt(5+geo+4);
                int voxels = frame.limit() - (5+geo+8+sizes[4]*16+shores*17);
                var runs = new FluidRuns(2);
                if (sizes[5]>0) {
                    // Turn the glass island into negotiated solid lava, preserving its positions and atlas UVs.
                    if (shores != 0) throw new AssertionError("fixture needs shore remapping");
                    int at = 41+sizes[0]*QUAD;
                    int bytes = sizes[5]*QUAD;
                    var data = frame.array();
                    byte[] original = data.clone();
                    System.arraycopy(original,5+geo-bytes,data,at,bytes);
                    System.arraycopy(original,at,data,at+bytes,5+geo-bytes-at);
                    frame.putInt(17,(sizes[0]+sizes[5])*4).putInt(37,0);
                    runs.select(0,0,melt,5);
                    for(int q=0; q<sizes[5]; q++) {
                        int pos = at+q*QUAD;
                        frame.put(pos,(byte)(0x80 | (data[pos]&7)));
                        for (int v=0; v<4; v++) frame.putInt(pos+21+v*25,0x80900000);
                        runs.emit(0,q,0,sizes[0]+q);
                    }
                }
                if (frame.getInt(5)<0) {
                    for (int q=0;q<sizes[4];q++) {
                        // A top and its reverse-wound underside must have the same identity.
                        runs.select(1,q,water[q/2%kinds],5);
                        runs.emit(1,q,4,q);
                    }
                }
                var next = vanilla ? frame : runs.finish(frame,geo,voxels,35389485);
                if (next==null) throw new AssertionError("unexpected overflow");
                before += frame.limit();
                after += next.limit();
                if (frame!=next) ++sections;
                frame = next;
            }
            output.write(frame.array());
        }
        if (!vanilla && sections==0) throw new AssertionError("no mixed sections");
        System.out.println("fluid profiles="+kinds+" sections="+sections+" meshBytes="+before+" extendedBytes="+after);
        Files.write(Path.of(args[1]),output.toByteArray());
    }
}
