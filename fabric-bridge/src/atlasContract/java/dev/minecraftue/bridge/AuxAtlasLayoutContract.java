package dev.minecraftue.bridge;
import java.nio.file.*;
import java.util.*;

public final class AuxAtlasLayoutContract {
    static void check(boolean ok,String what) { if (!ok) throw new AssertionError(what); }
    static void near(double x,double y) { check(Math.abs(x-y)<1e-12,x+" != "+y); }
    static void rejects(Runnable r) {
        try { r.run(); } catch (IllegalArgumentException expected) { return; }
        throw new AssertionError("unexpected acceptance");
    }
    static AuxAtlasLayout.Sprite s(String id,int x,int y,int side,AuxAtlasLayout.Constant c) {
        return new AuxAtlasLayout.Sprite(id,new AuxAtlasLayout.Rect(x,y,16,16),side,c);
    }
    static void verify(AuxAtlasLayout.Plan p) {
        var unique=new HashSet<AuxAtlasLayout.Rect>();
        for (var m:p.mappings().values()) {
            check(m.aux().inside(p.width(),p.height()),"aux bounds");
            check(m.source().inside(p.sourceWidth(),p.sourceHeight()),"source bounds");
            check(m.aux().x()%16==0 && m.aux().y()%16==0,"mip alignment");
            unique.add(m.aux());
        }
        var ordered=new ArrayList<>(unique);
        for (int i=0;i<ordered.size();i++) for (int j=0;j<i;j++)
            check(!ordered.get(i).overlaps(ordered.get(j)),"tile overlaps");
    }
    public static void main(String[] args) throws Exception {
        var a=new AuxAtlasLayout.Constant(0x8080ff00,0xb00000ff);
        var b=new AuxAtlasLayout.Constant(0x8080ff00,0x800000ff);
        var sprites=new ArrayList<>(List.of(s("large",0,0,64,null),s("small",16,0,16,null),
                s("default1",32,0,16,a),s("default2",48,0,16,a),s("other",0,16,16,b)));
        var p=AuxAtlasLayout.pack(64,32,sprites,256,5);
        verify(p);
        check(p.constants().size()==2,"distinct constants");
        check(p.mappings().get("default1").aux().equals(p.mappings().get("default2").aux()),"shared constant");
        check(!p.mappings().get("other").aux().equals(p.mappings().get("default1").aux()),"distinct constants");
        Collections.reverse(sprites);
        check(p.equals(AuxAtlasLayout.pack(64,32,sprites,256,5)),"stable packing");
        var m=p.mappings().get("large");
        var uv=AuxAtlasLayout.convert(p,m,new AuxAtlasLayout.UV(8.0/64,8.0/32));
        near(uv.u(),(m.aux().x()+32.0)/p.width()); near(uv.v(),(m.aux().y()+32.0)/p.height());
        var g=AuxAtlasLayout.gradients(p,m,new AuxAtlasLayout.Gradients(new AuxAtlasLayout.UV(1.0/64,0),new AuxAtlasLayout.UV(0,-1.0/32)));
        near(g.dx().u()*p.width(),4); near(g.dy().v()*p.height(),-4);
        near(AuxAtlasLayout.lod(p,g),2);
        for(int level=0;level<5;level++) {
            var clamped=AuxAtlasLayout.clampAtMip(p,m,new AuxAtlasLayout.UV(-100,100),level);
            near(clamped.u()*(p.width()>>level),(m.aux().x()>>level)+.5);
            near(clamped.v()*(p.height()>>level),((m.aux().y()+64)>>level)-.5);
        }
        var small=p.mappings().get("small");
        var c=AuxAtlasLayout.clampAtMip(p,small,new AuxAtlasLayout.UV(-99,99),4);
        near(c.u()*(p.width()>>4),(small.aux().x()>>4)+.5);
        near(c.v()*(p.height()>>4),(small.aux().y()>>4)+.5);
        // Distinct neighboring mip tiles never bleed; constant tiles do not
        // call a source decoder and remain identical at all levels.
        for(int level=0;level<5;level++) {
            var constantRect=p.mappings().get("default1").aux();
            final int lv=level;
            var row=AuxAtlasMipRows.row(p,0,level,constantRect.y()>>level,(rect,plane,mip,y)->{
                check(mip==lv,"exact tile-local mip requested");
                byte[] bytes=new byte[(rect.width()>>mip)*4];
                Arrays.fill(bytes,(byte) (rect.width()==64?73:23));
                return bytes;
            },0);
            int offset=(constantRect.x()>>level)*4;
            check((row[offset]&255)==128 && (row[offset+2]&255)==255,"constant preserved");
            var bigRow=AuxAtlasMipRows.row(p,1,level,m.aux().y()>>level,(rect,plane,mip,y)->{
                byte[] bytes=new byte[(rect.width()>>mip)*4];
                Arrays.fill(bytes,(byte)(rect.width()==64?73:23));
                return bytes;
            },0);
            for(int q=(m.aux().x()>>level)*4;q<((m.aux().x()+64)>>level)*4;q++)
                check(bigRow[q]==73,"authored tile mip preserved");
        }
        rejects(()->AuxAtlasMipRows.row(p,0,0,m.aux().y(),(r,plane,l,y)->new byte[1],0));
        rejects(()->AuxAtlasLayout.pack(64,32,sprites,16,5));
        rejects(()->AuxAtlasLayout.pack(64,32,List.of(s("a",0,0,16,a),s("b",0,0,16,a)),128,5));
        rejects(()->AuxAtlasLayout.pack(16,16,List.of(s("a",16,0,16,a)),128,5));
        rejects(()->AuxAtlasLayout.pack(64,32,List.of(s("a",0,0,16,a),s("a",16,0,16,a)),128,5));
        rejects(()->AuxAtlasLayout.clampAtMip(p,m,uv,5));
        rejects(()->AuxAtlasLayout.convert(p,m,new AuxAtlasLayout.UV(Double.NaN,0)));
        // Inventory rows generated from real 26.3 jar and PBR candidate libraries.
        // Source positions are deterministic synthetic rects, NOT native stitch.
        for(String path:args) {
            var rows=Files.readAllLines(Path.of(path));
            var inputs=new ArrayList<AuxAtlasLayout.Sprite>();
            for (String row:rows) {
                String[] v=row.split("\\t");
                inputs.add(new AuxAtlasLayout.Sprite(v[0],new AuxAtlasLayout.Rect(Integer.parseInt(v[1]),Integer.parseInt(v[2]),Integer.parseInt(v[3]),Integer.parseInt(v[4])),Integer.parseInt(v[5]),v[6].equals("fallback")?a:null));
            }
            var plan=AuxAtlasLayout.pack(4096,4096,inputs,4096,5);
            verify(plan);
            Collections.shuffle(inputs,new Random(42));
            check(plan.equals(AuxAtlasLayout.pack(4096,4096,inputs,4096,5)),"inventory repeatability");
            System.out.printf(Locale.ROOT,"%s: %d source records, aux %dx%d, 2 RGBA8 planes %.3f MiB, %d shared constants%n",Path.of(path).getFileName(),inputs.size(),plan.width(),plan.height(),plan.twoPlaneBytes()/1048576.0,plan.constants().size());
        }
        System.out.println("AuxAtlasLayout contract PASS");
    }
}
