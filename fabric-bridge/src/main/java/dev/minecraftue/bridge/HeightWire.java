package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Optional v30 terrain height extension, negotiated with capability bit 37.
 * Match cap/type IDs on both ends before sending. All metadata big-endian.
 * External frame length/type are BridgeWire's responsibility.
 */
final class HeightWire {
    static final long CAP_TERRAIN_HEIGHT_R8 = 1L << 37;
    static final int BEGIN = BridgeWire.TERRAIN_HEIGHT_BEGIN, ROWS = BridgeWire.TERRAIN_HEIGHT_ROWS,
            COMMIT = BridgeWire.TERRAIN_HEIGHT_COMMIT, ABORT = BridgeWire.TERRAIN_HEIGHT_ABORT;
    static final int MAX_SPRITES = 255, KEY_BYTES = 32, DIGEST_BYTES = 32;
    static final int BEGIN_HEADER = 4+4+6+2+2+KEY_BYTES+DIGEST_BYTES;
    static final int RECT_BYTES = 16;
    static final int ROW_HEADER = 4+4+2+2+2;
    static final int COMMIT_BYTES = 4+4+DIGEST_BYTES;
    static final int ABORT_BYTES = 8;
    private HeightWire() {}

    record Begin(int scene,int generation,int width,int height,int mips,
                 byte[] baseKey,byte[] heightRevision,List<TerrainHeightPlane.SampleRect> sprites) {
        Begin {
            baseKey=baseKey.clone();heightRevision=heightRevision.clone();
            sprites=List.copyOf(sprites);
        }
        public byte[] baseKey(){return baseKey.clone();}
        public byte[] heightRevision(){return heightRevision.clone();}
    }
    record Rows(int scene,int generation,int mip,int firstRow,int rowCount,byte[] depth) {
        Rows { depth=depth.clone(); }
        public byte[] depth(){return depth.clone();}
    }
    record Commit(int scene,int generation,byte[] digest) {
        Commit { digest=digest.clone(); }
        public byte[] digest(){return digest.clone();}
    }
    record Abort(int scene,int generation) {}

    static Begin offer(int scene,int generation,byte[] baseKey,TerrainHeightPlane plane) {
        return new Begin(scene,generation,plane.width(),plane.height(),plane.mips(),
                        baseKey,plane.revision(),plane.sampleRects());
    }
    private static ByteBuffer output(int n) { return ByteBuffer.allocate(n).order(ByteOrder.BIG_ENDIAN); }
    private static ByteBuffer input(byte[] data) { return ByteBuffer.wrap(data).order(ByteOrder.BIG_ENDIAN); }
    private static int u16(ByteBuffer b) { return Short.toUnsignedInt(b.getShort()); }
    private static void u16(ByteBuffer b,int n) { b.putShort((short)n); }
    private static byte[] take(ByteBuffer b,int n) { byte[] x=new byte[n];b.get(x);return x; }
    private static void require(boolean condition,String error) {
        if(!condition) throw new IllegalArgumentException(error);
    }
    private static void pair(int scene,int generation) {
        require(scene!=0 && generation!=0,"Invalid scene/generation");
    }
    private static boolean valid(TerrainHeightPlane.Rect r,int w,int h) {
        return r.minX()>=0 && r.minY()>=0 && r.maxX()>r.minX() && r.maxY()>r.minY()
               && r.maxX()<=w && r.maxY()<=h;
    }
    private static boolean overlaps(TerrainHeightPlane.Rect a,TerrainHeightPlane.Rect b) {
        return a.minX()<b.maxX() && a.maxX()>b.minX() && a.minY()<b.maxY() && a.maxY()>b.minY();
    }
    private static void rect(ByteBuffer b,TerrainHeightPlane.Rect r) {
        u16(b,r.minX());u16(b,r.minY());u16(b,r.maxX());u16(b,r.maxY());
    }
    private static TerrainHeightPlane.Rect rect(ByteBuffer b) {
        return new TerrainHeightPlane.Rect(u16(b),u16(b),u16(b),u16(b));
    }
    private static void check(Begin x) {
        pair(x.scene(),x.generation());
        int w=x.width(),h=x.height(),m=x.mips();
        require(w>0 && h>0 && w<=TerrainHeightPlane.MAX_ATLAS_EDGE && h<=TerrainHeightPlane.MAX_ATLAS_EDGE
                && m>0 && m<=TerrainHeightPlane.MAX_ATLAS_MIPS && (Math.min(w,h)>>(m-1))>0,"Invalid layout");
        require(x.baseKey().length==KEY_BYTES && x.heightRevision().length==DIGEST_BYTES,"Invalid keys");
        require(!x.sprites().isEmpty() && x.sprites().size()<=MAX_SPRITES,"Invalid height rectangle count");
        for(int i=0;i<x.sprites().size();i++) {
            var s=x.sprites().get(i);var p=s.padded();var c=s.content();
            require(valid(p,w,h)&&valid(c,w,h)&&c.minX()>=p.minX()&&c.minY()>=p.minY()&&c.maxX()<=p.maxX()
                    &&c.maxY()<=p.maxY()&&c.maxX()-c.minX()>=4&&c.maxY()-c.minY()>=4,"Invalid content rectangle");
            for(int j=0;j<i;j++) require(!overlaps(p,x.sprites().get(j).padded()),"Overlapping rectangles");
        }
    }
    static byte[] encode(Begin x) {
        check(x);
        var b=output(BEGIN_HEADER+x.sprites().size()*RECT_BYTES);
        b.putInt(x.scene()).putInt(x.generation());
        u16(b,x.width());u16(b,x.height());u16(b,x.mips());
        u16(b,0);u16(b,x.sprites().size());
        b.put(x.baseKey());b.put(x.heightRevision());
        for(var s:x.sprites()) {rect(b,s.padded());rect(b,s.content());}
        return b.array();
    }
    static Begin decodeBegin(byte[] data) {
        require(data.length>=BEGIN_HEADER && data.length<=BEGIN_HEADER+MAX_SPRITES*RECT_BYTES,"Bad begin length");
        var b=input(data);int scene=b.getInt(),gen=b.getInt(),w=u16(b),h=u16(b),m=u16(b);
        require(u16(b)==0,"Unsupported height encoding flags");
        int count=u16(b);
        require(count>=1&&count<=MAX_SPRITES&&data.length==BEGIN_HEADER+count*RECT_BYTES,"Bad begin count/length");
        byte[] key=take(b,KEY_BYTES),rev=take(b,DIGEST_BYTES);
        var sprites=new ArrayList<TerrainHeightPlane.SampleRect>(count);
        for(int i=0;i<count;i++) sprites.add(new TerrainHeightPlane.SampleRect(rect(b),rect(b)));
        var x=new Begin(scene,gen,w,h,m,key,rev,sprites);check(x);return x;
    }

    private static void check(Rows rows,Begin begin) {
        require(rows.scene()==begin.scene()&&rows.generation()==begin.generation(),"Stale or foreign rows");
        require(rows.mip()>=0&&rows.mip()<begin.mips(),"Invalid mip");
        int h=begin.height()>>rows.mip(),w=begin.width()>>rows.mip();
        require(rows.firstRow()>=0&&rows.rowCount()>0&&rows.firstRow()<h&&rows.rowCount()<=h-rows.firstRow()
                &&(long)rows.rowCount()*w<=TerrainHeightPlane.MAX_ROW_PACKET_BYTES
                &&rows.depth.length==rows.rowCount()*w,"Invalid row extent/length");
    }
    static byte[] encode(Rows x,Begin begin) {
        check(x,begin);var b=output(ROW_HEADER+x.depth.length);
        b.putInt(x.scene()).putInt(x.generation());u16(b,x.mip());u16(b,x.firstRow());u16(b,x.rowCount());
        b.put(x.depth);return b.array();
    }
    static Rows decodeRows(byte[] data,Begin begin) {
        require(data.length>ROW_HEADER&&data.length<=ROW_HEADER+TerrainHeightPlane.MAX_ROW_PACKET_BYTES,"Bad rows length");
        var b=input(data);
        var x=new Rows(b.getInt(),b.getInt(),u16(b),u16(b),u16(b),take(b,b.remaining()));
        check(x,begin);return x;
    }

    static byte[] encode(Commit x) {
        pair(x.scene(),x.generation());require(x.digest.length==DIGEST_BYTES,"Bad digest");
        return output(COMMIT_BYTES).putInt(x.scene()).putInt(x.generation()).put(x.digest).array();
    }
    static Commit decodeCommit(byte[] data) {
        require(data.length==COMMIT_BYTES,"Bad commit length");var b=input(data);
        var x=new Commit(b.getInt(),b.getInt(),take(b,DIGEST_BYTES));pair(x.scene(),x.generation());return x;
    }
    static byte[] encode(Abort x) {
        pair(x.scene(),x.generation());return output(ABORT_BYTES).putInt(x.scene()).putInt(x.generation()).array();
    }
    static Abort decodeAbort(byte[] data) {
        require(data.length==ABORT_BYTES,"Bad abort length");var b=input(data);
        var x=new Abort(b.getInt(),b.getInt());pair(x.scene(),x.generation());return x;
    }

    /** Small verifier, no full R8 allocation. Commit authenticates begin and pixel stream in
      * canonical mip/row sequence independent of packet batching. This is integrity, not signing. */
    static final class Verifier {
        private final Begin begin;
        private final MessageDigest digest=HeightContainer.sha256();
        private int nextMip,nextRow;
        private boolean closed;
        Verifier(Begin begin) {
            this.begin=begin;digest.update(encode(begin));
        }
        void accept(Rows rows) {
            require(!closed,"Closed height generation");check(rows,begin);
            require(rows.mip()==nextMip&&rows.firstRow()==nextRow,"Out of order/duplicate/missing rows");
            digest.update(rows.depth);
            nextRow+=rows.rowCount();
            if(nextRow==(begin.height()>>nextMip)) { nextRow=0;nextMip++; }
        }
        byte[] finishDigest() {
            require(!closed&&nextMip==begin.mips()&&nextRow==0,"Incomplete height generation");
            closed=true;return digest.digest();
        }
        boolean commit(Commit c) {
            require(c.scene()==begin.scene()&&c.generation()==begin.generation(),"Stale commit");
            return Arrays.equals(finishDigest(),c.digest);
        }
        void abort(Abort a) {
            require(a.scene()==begin.scene()&&a.generation()==begin.generation(),"Stale abort");
            closed=true;
        }
    }
}
