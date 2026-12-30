package dev.minecraftue.bridge;

import java.util.*;

/**
 * Offline tile-local mip row assembler. Filtering is deliberately delegated
 * to the existing material-aware mip generator, not an RGBA box filter.
 * No whole-atlas allocation. Every row is filled from exact tile mip content.
 */
final class AuxAtlasMipRows {
    interface TileMip {
        // Return one immutable RGBA8 row from a tile-specific mip. The caller
        // must validate semantics and fingerprint before constructing a plan.
        byte[] row(AuxAtlasLayout.Rect rect, int plane, int level, int localY);
    }
    static byte[] row(AuxAtlasLayout.Plan plan, int plane,int level,int y,
                      TileMip tiles, int unusedRgba) {
        if (plan==null || tiles==null || plane<0 || plane>1 || level<0 || level>=plan.mipCount()
                || y<0 || y>=plan.height()>>level)
            throw new IllegalArgumentException("Invalid atlas row");
        int w=plan.width()>>level;
        byte[] result=new byte[w*4];
        for (int x=0;x<w;x++) for(int c=0;c<4;c++)
            result[x*4+c]=(byte)(unusedRgba>>>(24-8*c));
        var copied=new HashSet<AuxAtlasLayout.Rect>();
        var constants=new HashMap<AuxAtlasLayout.Rect,AuxAtlasLayout.Constant>();
        for(var e:plan.constants().entrySet()) constants.put(e.getValue(),e.getKey());
        for(var m:plan.mappings().values()) {
            var r=m.aux();
            int localY=y-(r.y()>>level);
            if(localY<0 || localY>=r.height()>>level || !copied.add(r)) continue;
            int width=r.width()>>level;
            byte[] tile;
            var constant=constants.get(r);
            if(constant!=null) {
                tile=new byte[width*4];
                int rgba=plane==0?constant.normalRgba():constant.pbrRgba();
                for(int x=0;x<width;x++) for(int c=0;c<4;c++) tile[x*4+c]=(byte)(rgba>>>(24-8*c));
            } else tile=tiles.row(r,plane,level,localY);
            if(tile==null || tile.length!=width*4) throw new IllegalArgumentException("Invalid tile mip row");
            System.arraycopy(tile,0,result,(r.x()>>level)*4,tile.length);
        }
        return result;
    }
}
