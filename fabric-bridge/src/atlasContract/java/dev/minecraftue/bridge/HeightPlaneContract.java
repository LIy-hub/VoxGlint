package dev.minecraftue.bridge;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import java.util.zip.ZipFile;
import javax.imageio.ImageIO;

public final class HeightPlaneContract {
    private static void require(boolean ok) {
        if(!ok) throw new AssertionError("Height plane contract failed");
    }
    private static byte[] frame(byte[] rgba,byte[] tile,int flags) throws IOException {
        var output=new ByteArrayOutputStream();
        var writer=new DataOutputStream(output);
        writer.writeBytes("VGH1");writer.writeByte(1);
        writer.writeByte(11);writer.writeBytes("stone_brick");
        writer.write(HeightContainer.sha256().digest(rgba));writer.writeByte(flags);writer.write(tile);
        writer.flush();return output.toByteArray();
    }
    private static HeightContainer.Library parse(byte[] data) throws IOException {
        return HeightContainer.read(new ByteArrayInputStream(data));
    }
    private static void reject(byte[] data) {
        try { parse(data);throw new AssertionError("Malformed library accepted"); }
        catch(IOException expected) {}
    }
    private static void wireReject(Runnable task) {
        try { task.run();throw new AssertionError("Malformed wire accepted"); }
        catch(IllegalArgumentException expected) {}
    }
    private static void wire(TerrainHeightPlane plane) {
        var begin=HeightWire.offer(3,4,new byte[32],plane);
        byte[] encoded=HeightWire.encode(begin);
        require(encoded.length==82+16*2);
        var decoded=HeightWire.decodeBegin(encoded);
        require(Arrays.equals(encoded,HeightWire.encode(decoded)));
        wireReject(()->HeightWire.decodeBegin(Arrays.copyOf(encoded,encoded.length-1)));
        var bad=encoded.clone();bad[14]=1; // reserved flags
        wireReject(()->HeightWire.decodeBegin(bad));
        var tooMany=encoded.clone();tooMany[16]=2; // count exceeds 255
        wireReject(()->HeightWire.decodeBegin(tooMany));
        var rx=new HeightWire.Verifier(decoded);
        var tx=new HeightWire.Verifier(begin);
        for(int mip=0;mip<plane.mips();mip++) {
            int height=plane.height()>>mip;
            tx.accept(new HeightWire.Rows(3,4,mip,0,height,plane.rows(mip,0,height)));
            for(int y=0;y<height;y++) {
                var row=new HeightWire.Rows(3,4,mip,y,1,plane.rows(mip,y,1));
                byte[] payload=HeightWire.encode(row,begin);
                if(y==0 && mip==0) {
                    wireReject(()->HeightWire.decodeRows(Arrays.copyOf(payload,payload.length-1),decoded));
                    var stale=new HeightWire.Rows(3,5,0,0,1,row.depth());
                    wireReject(()->HeightWire.encode(stale,begin));
                    wireReject(()->rx.accept(new HeightWire.Rows(3,4,0,1,1,row.depth())));
                }
                rx.accept(HeightWire.decodeRows(payload,decoded));
                if(y==0&&mip==0) wireReject(()->rx.accept(row));
            }
        }
        var commit=new HeightWire.Commit(3,4,tx.finishDigest());
        require(rx.commit(HeightWire.decodeCommit(HeightWire.encode(commit))));
        wireReject(()->rx.commit(commit));
        var incomplete=new HeightWire.Verifier(begin);
        wireReject(()->incomplete.commit(commit));
        incomplete.abort(HeightWire.decodeAbort(HeightWire.encode(new HeightWire.Abort(3,4))));
        wireReject(()->incomplete.accept(new HeightWire.Rows(3,4,0,0,1,plane.rows(0,0,1))));
        var altered=new HeightWire.Verifier(begin);
        for(int mip=0;mip<plane.mips();mip++) {
            int height=plane.height()>>mip;byte[] raw=plane.rows(mip,0,height);
            if(mip==0) raw[0]=9;
            altered.accept(new HeightWire.Rows(3,4,mip,0,height,raw));
        }
        require(!altered.commit(commit));
    }
    private static void transfer(TerrainHeightPlane plane) throws Exception {
        String previous=System.getProperty(HeightTransfer.PROPERTY);
        try {
            System.clearProperty(HeightTransfer.PROPERTY);
            require(!HeightTransfer.allowed(HeightWire.CAP_TERRAIN_HEIGHT_R8 | HeightTransfer.CAP_BOUNDS));
            System.setProperty(HeightTransfer.PROPERTY,"true");
            long caps=HeightWire.CAP_TERRAIN_HEIGHT_R8 | HeightTransfer.CAP_BOUNDS;
            require(!HeightTransfer.allowed(0) && !HeightTransfer.allowed(HeightWire.CAP_TERRAIN_HEIGHT_R8)
                    && HeightTransfer.allowed(caps) && !HeightTransfer.allowed(caps|HeightTransfer.CAP_LAVA)
                    && HeightTransfer.allowed(caps|HeightTransfer.CAP_LAVA|HeightTransfer.CAP_LAVA_FLOW));
        } finally {
            if(previous==null) System.clearProperty(HeightTransfer.PROPERTY);
            else System.setProperty(HeightTransfer.PROPERTY,previous);
        }
        byte[] key=new byte[32];key[0]=17;
        try(var tx=HeightTransfer.create(19,key,plane)) {
            require(tx!=null);
            for(int i=0;i<10;i++) {
                require(!tx.flush(19,true,()->false,b->{throw new AssertionError("Send under pressure");}));
                require(!tx.flush(19,true,()->true,b->false));
            }
            var packets=new ArrayList<byte[]>();
            long deadline=System.nanoTime()+2_000_000_000L;
            boolean complete=false;
            while(!complete && System.nanoTime()<deadline) {
                complete=tx.flush(19,true,()->true,b->{
                    byte[] raw=new byte[b.remaining()];b.get(raw);packets.add(raw);return true;
                });
                if(!complete) Thread.sleep(1);
            }
            require(complete && packets.size()==plane.mips()+2);
            HeightWire.Verifier verifier=null;HeightWire.Begin begin=null;
            for(byte[] raw:packets) {
                var frame=ByteBuffer.wrap(raw);
                require(frame.getInt()==raw.length-4);
                int type=Byte.toUnsignedInt(frame.get());byte[] payload=new byte[frame.remaining()];frame.get(payload);
                if(type==HeightWire.BEGIN) {
                    require(begin==null);begin=HeightWire.decodeBegin(payload);
                    require(begin.scene()==19 && begin.generation()==1 && Arrays.equals(key,begin.baseKey()));
                    verifier=new HeightWire.Verifier(begin);
                } else if(type==HeightWire.ROWS) {
                    require(verifier!=null);verifier.accept(HeightWire.decodeRows(payload,begin));
                } else if(type==HeightWire.COMMIT) {
                    require(verifier!=null && verifier.commit(HeightWire.decodeCommit(payload)));
                } else throw new AssertionError("Unexpected height frame");
            }
        }
        try(var stale=HeightTransfer.create(19,key,plane)) {
            require(stale.flush(20,true,()->true,b->{throw new AssertionError("Sent stale height");}));
        }
        try(var denied=HeightTransfer.create(19,key,plane)) {
            require(denied.flush(19,false,()->true,b->{throw new AssertionError("Sent without cap");}));
        }
        require(HeightTransfer.create(0,key,plane)==null && HeightTransfer.create(19,new byte[31],plane)==null);
        System.out.println("Optional sender framing, retry/backpressure, scene reset, capability: PASS");
    }

    public static void main(String[] args) throws Exception {
        byte[] rgba=new byte[1024];
        Arrays.fill(rgba,(byte)255);
        byte[] depth=new byte[4096];
        for(int y=0;y<64;y++) for(int x=0;x<64;x++) depth[y*64+x]=(byte)(x<32?0:160);
        byte[] bytes=frame(rgba,depth,1);
        var lib=parse(bytes);var entry=lib.entry("stone_brick");
        require(entry!=null && entry.varied() && entry.matches(rgba));
        require(Arrays.equals(lib.revision(),HeightContainer.sha256().digest(bytes)));
        require(entry.depth(2,3)==0 && entry.depth(55,3)==160);
        byte[] modified=rgba.clone();modified[0]=0;require(!entry.matches(modified));
        modified=rgba.clone();modified[3]=0;require(!entry.matches(modified));
        reject(frame(rgba,depth,0));reject(Arrays.copyOf(bytes,bytes.length-1));
        reject(Arrays.copyOf(bytes,bytes.length+1));
        byte[] duplicate=new byte[5+(bytes.length-5)*2];
        System.arraycopy(bytes,0,duplicate,0,bytes.length);
        System.arraycopy(bytes,5,duplicate,bytes.length,bytes.length-5);
        duplicate[4]=2;reject(duplicate);
        var sprites=List.of(new TerrainHeightPlane.Sprite(4,4,16,2,entry),
                            new TerrainHeightPlane.Sprite(32,8,16,2,entry));
        var plane=new TerrainHeightPlane(64,64,4,0,sprites,lib.revision());
        require(plane.eligible().equals(List.of(new TerrainHeightPlane.Rect(4,4,24,24),
                new TerrainHeightPlane.Rect(32,8,52,28))));
        require(plane.sampleRects().get(0).equals(new TerrainHeightPlane.SampleRect(
                new TerrainHeightPlane.Rect(4,4,24,24),new TerrainHeightPlane.Rect(6,6,22,22))));
        byte[] a=plane.rows(0,4,2);
        require(a[3]==0 && a[4]==0 && a[13]==0 && Byte.toUnsignedInt(a[14])==160
                && Byte.toUnsignedInt(a[23])==160 && a[24]==0);
        byte[] b=plane.rows(1,2,1);
        require(b[6]==0 && Byte.toUnsignedInt(b[7])==160 && b[12]==0);
        var down=new TerrainHeightPlane(32,32,3,1,sprites,lib.revision());
        require(down.eligible().get(0).equals(new TerrainHeightPlane.Rect(2,2,12,12)));
        require(down.sampleRects().get(0).content().equals(new TerrainHeightPlane.Rect(3,3,11,11)));
        require(Arrays.equals(down.rows(0,2,1), b));
        var clipped=new TerrainHeightPlane(12,12,2,0,sprites,lib.revision());
        require(clipped.sampleRects().isEmpty());
        var collapsed=new TerrainHeightPlane(8,8,2,3,sprites,lib.revision());
        require(collapsed.eligible().isEmpty());
        try { plane.rows(0,64,1);throw new AssertionError("Out of bounds rows accepted"); }
        catch(IllegalArgumentException expected) {}
        wire(plane);
        transfer(plane);
        // Real packaged candidate read and size verified separately.
        if(args.length>0) {
            byte[] packed=Files.readAllBytes(Path.of(args[0]));
            var actual=parse(packed);
            require(actual.size()==41 && actual.entry("stone_bricks")!=null && actual.entry("oak_planks")!=null);
            require(Arrays.equals(actual.revision(),HeightContainer.sha256().digest(packed)));
            if(args.length>1) {
                try(var jar=new ZipFile(args[1])) {
                    for(String name:actual.names()) {
                        String path="assets/minecraft/textures/block/"+name+".png";
                        require(jar.getEntry(path+".mcmeta")==null);
                        byte[] pixels=new byte[16*16*4];
                        try(var input=jar.getInputStream(jar.getEntry(path))) {
                            var image=ImageIO.read(input);
                            require(image.getWidth()==16 && image.getHeight()==16);
                            for(int y=0,k=0;y<16;y++) for(int x=0;x<16;x++,k+=4) {
                                int c=image.getRGB(x,y);
                                pixels[k]=(byte)(c>>>16);
                                pixels[k+1]=(byte)(c>>>8);
                                pixels[k+2]=(byte)c;
                                pixels[k+3]=(byte)(c>>>24);
                            }
                        }
                        require(actual.entry(name).matches(pixels));
                        require(actual.entry(name).varied());
                    }
                }
                System.out.println("Actual client 41 static opaque source fingerprints: PASS");
            }
        }
        System.out.println("VGH1 container, exact native fingerprint, R8 rows, gutters, mip, legacy scale: PASS");
    }
}
