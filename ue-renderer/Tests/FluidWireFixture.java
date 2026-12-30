package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;

public final class FluidWireFixture {
    public static void main(String[] args) throws Exception {
        var water = new FluidRuns.Profile("lab:water", 2, 0x80ffde, 123);
        var lava = new FluidRuns.Profile("lab:melt", 3, 0xffffff, 51);
        var runs = new FluidRuns(2);
        runs.select(1, 0, water, 5);
        runs.select(1, 2, null, 5);
        runs.select(1, 3, water, 5);
        runs.select(1, 3, lava, 5); // empty selection at same vertex
        runs.select(1, 4, null, 5);
        runs.emit(1, 3, 5, 0);
        runs.emit(1, 2, 5, 1);
        runs.emit(1, 1, 4, 0);
        runs.emit(1, 0, 4, 1);
        runs.emit(1, 4, 5, 2);
        int geo=36+5*101;
        var body=ByteBuffer.allocate(5+geo+8+32+4);
        body.putInt(0, body.capacity()-4).put(4,(byte)2);
        body.putInt(33,8).putInt(37,12).putInt(5+geo,2).putInt(body.capacity()-4,0x10203040);
        if (new FluidRuns(1).finish(body,geo,4,1000)!=body) throw new AssertionError();
        if (runs.finish(body,geo,4,body.capacity())!=null || body.getInt(5+geo+4)!=0) throw new AssertionError();
        var wire=runs.finish(body,geo,4,1000);
        if (wire.getInt(0)!=wire.remaining()-4 || wire.getInt(5+geo+4)!=Integer.MIN_VALUE) throw new AssertionError();
        Files.write(Path.of(args[0]), wire.array());
        var custom = new FluidRuns(2);
        custom.select(1, 0, new FluidRuns.Profile("lab:honey",2,0xd47408,30,0x5327,0x901111),5);
        custom.select(1, 2, new FluidRuns.Profile("lab:steel",3,0xffaaaa,128,0x9c07,0xbb5555),0);
        custom.emit(1, 2, 0, 0);
        custom.emit(1, 0, 4, 0);
        custom.emit(1, 1, 4, 1);
        var noVox = ByteBuffer.allocate(5+geo+8+32);
        noVox.putInt(0,noVox.capacity()-4).put(4,(byte)2).putInt(17,4).putInt(33,8).putInt(37,8).putInt(5+geo,2);
        var rich = custom.finish(noVox,geo,0,1000);
        Files.write(Path.of(args[0]+".rich"), rich.array());
        var dense = new FluidRuns(1);
        for (int i=0; i<100; ++i) {
            dense.select(0,i,(i&1)==0 ? water : lava,5);
            dense.emit(0,i,5,i);
        }
        int geometry=36+101*104;
        var many=ByteBuffer.allocate(5+geometry+8+4);
        many.putInt(0,many.capacity()-4).put(4,(byte)2).putInt(17,12).putInt(37,404);
        many.putInt(many.capacity()-4,0x10203040);
        var compact=dense.finish(many,geometry,4,20000);
        if (compact.getInt(compact.limit()-12)!=(Integer.MIN_VALUE|104)) throw new AssertionError();
        Files.write(Path.of(args[0]+".dense"),compact.array());
    }
}
