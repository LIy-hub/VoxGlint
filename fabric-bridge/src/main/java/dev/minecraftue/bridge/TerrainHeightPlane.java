package dev.minecraftue.bridge;

import java.util.ArrayList;
import java.util.List;

/** Sparse CPU prepared optional R8 depth plane. Same integer-shift bounds and
 * gutters as TerrainAtlas.Sprite.writeRows. Does not affect base atlas readiness. */
final class TerrainHeightPlane {
    static final int MAX_ATLAS_EDGE = 16384;
    static final int MAX_ATLAS_MIPS = 15;
    static final int MAX_ROW_PACKET_BYTES = 256 * 1024;
    record Rect(int minX, int minY, int maxX, int maxY) {}
    record SampleRect(Rect padded, Rect content) {}
    record Sprite(int x, int y, int edge, int padding, HeightContainer.Entry entry) {}
    private final int width, height, mips, scaleShift;
    private final List<Sprite> sprites;
    private final List<Rect> eligible;
    private final List<SampleRect> sampleRects;
    private final byte[] revision;

    TerrainHeightPlane(int width, int height, int mips, int scaleShift,
                       List<Sprite> input, byte[] revision) {
        if (width < 1 || height < 1 || width > MAX_ATLAS_EDGE || height > MAX_ATLAS_EDGE
                || mips < 1 || mips > MAX_ATLAS_MIPS || (Math.min(width,height)>>(mips-1))==0
                || scaleShift < 0 || scaleShift >= 30 || revision.length != 32)
            throw new IllegalArgumentException("Invalid height layout");
        this.width=width; this.height=height; this.mips=mips; this.scaleShift=scaleShift;
        this.revision=revision.clone();
        var prepared = new ArrayList<Sprite>();
        var bounds = new ArrayList<Rect>();
        var samples = new ArrayList<SampleRect>();
        for (var sprite:input) {
            if (sprite.x()<0 || sprite.y()<0 || sprite.padding()<0
                    || sprite.padding()>MAX_ATLAS_EDGE || (sprite.edge()!=16 && sprite.edge()!=64)
                    || sprite.x()>MAX_ATLAS_EDGE*2 || sprite.y()>MAX_ATLAS_EDGE*2
                    || sprite.entry()==null || !sprite.entry().varied())
                continue;
            // Require useful content at base mip; do not introduce relief for
            // severely budget-downscaled textures even if their fingerprint matches.
            if ((sprite.edge()>>scaleShift)<4) continue;
            Rect rect = projected(sprite, width,height,scaleShift);
            int gutter=sprite.padding()>>scaleShift;
            int edge=sprite.edge()>>scaleShift;
            Rect content=new Rect(rect.minX()+gutter,rect.minY()+gutter,
                    rect.minX()+gutter+edge,rect.minY()+gutter+edge);
            // No albedo content cropping or zero/invalid rect can be admitted.
            if (rect.maxX()<=rect.minX() || rect.maxY()<=rect.minY()
                    || content.maxX()>rect.maxX() || content.maxY()>rect.maxY()) continue;
            // All admitted outer rectangles must be disjoint at base.
            for (Rect other:bounds)
                if (rect.minX()<other.maxX() && rect.maxX()>other.minX()
                        && rect.minY()<other.maxY() && rect.maxY()>other.minY())
                    throw new IllegalArgumentException("Overlapping height sprite bounds");
            prepared.add(sprite);
            bounds.add(rect);
            samples.add(new SampleRect(rect,content));
        }
        sprites=List.copyOf(prepared);
        eligible=List.copyOf(bounds);
        sampleRects=List.copyOf(samples);
    }
    int width() { return width; }
    int height() { return height; }
    int mips() { return mips; }
    byte[] revision() { return revision.clone(); }
    List<Rect> eligible() { return eligible; }
    List<SampleRect> sampleRects() { return sampleRects; }

    private static int clamp(int value,int lower,int upper) { return Math.min(upper,Math.max(lower,value)); }
    private static Rect projected(Sprite s, int width, int height, int shift) {
        int x=clamp(s.x()>>shift,0,width), y=clamp(s.y()>>shift,0,height);
        return new Rect(x,y,clamp((s.x()+s.edge()+2*s.padding())>>shift,x,width),
                clamp((s.y()+s.edge()+2*s.padding())>>shift,y,height));
    }
    private static int readArea(HeightContainer.Entry e,int x,int y,int edge) {
        int step=HeightContainer.EDGE/edge;
        int startX=x*step, startY=y*step, count=step*step, total=0;
        for(int v=startY;v<startY+step;v++) for(int u=startX;u<startX+step;u++)
            total+=e.depth(u,v);
        return (total+count/2)/count;
    }

    /** Width*rows bytes, row-major, zeros outside admitted sprite rectangles.
     * Height 0 is valid depth, so a separate eligibility rectangle map is required. */
    byte[] rows(int mip,int firstRow,int rows) {
        if(mip<0 || mip>=mips) throw new IllegalArgumentException("Invalid height mip");
        int w=width>>mip, h=height>>mip;
        if(firstRow<0 || rows<1 || firstRow>=h || rows>h-firstRow
                || (long)w*rows>MAX_ROW_PACKET_BYTES)
            throw new IllegalArgumentException("Invalid height rows");
        byte[] result=new byte[w*rows];
        int shift=Math.min(30,mip+scaleShift);
        for(var sprite:sprites) {
            // Skip collapsed content; renderer must reject these coarse mips for POM.
            if((sprite.edge()>>shift)<1) continue;
            Rect r=projected(sprite,w,h,shift);
            if(r.maxX()<=r.minX() || r.maxY()<=r.minY()) continue;
            int start=Math.max(firstRow,r.minY()),end=Math.min(firstRow+rows,r.maxY());
            if(start>=end) continue;
            int edge=sprite.edge()>>shift, gutter=sprite.padding()>>shift;
            // Average master directly at every mip to avoid rounding accumulation.
            byte[] tile=new byte[edge*edge];
            for(int y=0; y<edge; y++) for(int x=0; x<edge; x++)
                tile[y*edge+x]=(byte)readArea(sprite.entry(),x,y,edge);
            for(int row=start;row<end;row++) {
                int yy=clamp(row-r.minY()-gutter,0,edge-1);
                for(int x=r.minX();x<r.maxX();x++) {
                    int xx=clamp(x-r.minX()-gutter,0,edge-1);
                    result[(row-firstRow)*w+x]=tile[yy*edge+xx];
                }
            }
        }
        return result;
    }
}
