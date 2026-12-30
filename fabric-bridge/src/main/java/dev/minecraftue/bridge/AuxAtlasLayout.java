package dev.minecraftue.bridge;

import java.util.*;

/**
 * Offline A1 layout reference. Does not alter source rectangles, mesh UVs, or
 * negotiate/enable a runtime feature. All rects are half-open pixel coordinates.
 */
final class AuxAtlasLayout {
    static final int MAX_SPRITES = 4096, MAX_EDGE = 16384, MAX_MIPS = 5;
    record Rect(int x, int y, int width, int height) {
        Rect {
            if (x < 0 || y < 0 || width < 1 || height < 1
                    || (long)x + width > MAX_EDGE || (long)y + height > MAX_EDGE)
                throw new IllegalArgumentException("Invalid rect");
        }
        boolean inside(int w, int h) { return x+width <= w && y+height <= h; }
        boolean overlaps(Rect r) {
            return x < r.x+r.width && r.x < x+width && y < r.y+r.height && r.y < y+height;
        }
    }
    // Exact packed RGBA8 Normal/PBR constants; caller establishes semantic
    // eligibility. Different constants must never alias (e.g. grass emission,
    // porosity differences). RGBA channel order is conceptual, not wire order.
    record Constant(int normalRgba, int pbrRgba) {}
    record Sprite(String id, Rect source, int side, Constant constant) {
        Sprite {
            if (id == null || id.isEmpty() || id.length() > 256 || source == null
                    || (side != 16 && side != 64)
                    || constant != null && side != 16)
                throw new IllegalArgumentException("Invalid sprite");
        }
    }
    record Mapping(Rect source, Rect aux) {}
    record Plan(int sourceWidth, int sourceHeight, int width, int height, int mipCount,
                Map<String, Mapping> mappings, Map<Constant, Rect> constants) {
        long twoPlaneBytes() {
            long pixels = 0;
            for (int i=0; i<mipCount; i++) pixels += (long)(width>>i)*(height>>i);
            return pixels*8;
        }
    }
    record UV(double u, double v) {}
    record Gradients(UV dx, UV dy) {}
    private AuxAtlasLayout() {}

    static Plan pack(int sourceWidth, int sourceHeight, List<Sprite> sprites, int maxEdge, int mipCount) {
        if (sourceWidth < 1 || sourceHeight < 1 || sourceWidth > MAX_EDGE || sourceHeight > MAX_EDGE
                || maxEdge < 16 || maxEdge > MAX_EDGE || mipCount < 1 || mipCount > MAX_MIPS
                || sprites == null || sprites.isEmpty() || sprites.size() > MAX_SPRITES)
            throw new IllegalArgumentException("Invalid layout bounds");

        var ordered = new ArrayList<>(sprites);
        ordered.sort(Comparator.comparing(Sprite::id));
        var ids = new HashSet<String>();
        var constants = new TreeSet<Constant>(Comparator.comparingInt(Constant::normalRgba)
                .thenComparingInt(Constant::pbrRgba));
        int large = 0, small = 0;
        for (int i=0; i<ordered.size(); i++) {
            Sprite s = ordered.get(i);
            if (!ids.add(s.id) || !s.source.inside(sourceWidth, sourceHeight))
                throw new IllegalArgumentException("Duplicate ID or out-of-bounds source: "+s.id);
            // Input source rects must be unambiguous. A native aliasing layout
            // needs an explicit normal/PBR identity check upstream.
            for (int j=0; j<i; j++) if (s.source.overlaps(ordered.get(j).source))
                throw new IllegalArgumentException("Ambiguous source rectangles");
            if (s.constant != null) constants.add(s.constant);
            else if (s.side == 64) large++;
            else small++;
        }
        small += constants.size();
        // Each 64-cell contains exactly 16 16-cells. Fill large tiles first,
        // then populate unoccupied 16-cells in row-major order. Enumerating
        // power-of-two envelopes gives deterministic minimum-area fit for this
        // aligned 16/64-only policy; no native GPU packing dependency.
        int w=0,h=0;
        long best=Long.MAX_VALUE;
        for (int x=16; x<=maxEdge; x*=2) for (int y=16; y<=maxEdge; y*=2) {
            long area = (long)x*y;
            if ((long)(x/64)*(y/64) < large || area/256 < (long)large*16+small) continue;
            if (area < best || area == best && Math.abs(x-y)<Math.abs(w-h)) {
                w=x; h=y; best=area;
            }
        }
        if (w==0) throw new IllegalArgumentException("Aux layout exceeds edge");
        // No dense allocation proportional to device limit. At most 4096
        // material rects and bounded occupied 64-cell indices.
        var result = new TreeMap<String, Mapping>();
        Set<Long> used = new HashSet<>();
        int li=0;
        for (Sprite s : ordered) if (s.constant == null && s.side == 64) {
            Rect r = new Rect(li%(w/64)*64, li/(w/64)*64,64,64); li++;
            result.put(s.id,new Mapping(s.source,r));
            used.add((long)r.y/64*(w/64)+r.x/64);
        }
        var shared = new LinkedHashMap<Constant,Rect>();
        int slot=0;
        for (Constant c : constants) {
            slot = nextSmall(slot,w,h,used);
            shared.put(c,smallRect(slot++,w));
        }
        for (Sprite s : ordered) if (s.constant != null) {
            result.put(s.id,new Mapping(s.source,shared.get(s.constant)));
        } else if (s.side == 16) {
            slot=nextSmall(slot,w,h,used);
            result.put(s.id,new Mapping(s.source,smallRect(slot++,w)));
        }
        return new Plan(sourceWidth, sourceHeight, w, h, mipCount,
                Collections.unmodifiableMap(result),Collections.unmodifiableMap(shared));
    }
    private static int nextSmall(int slot,int w,int h,Set<Long> used) {
        int count=w/16*(h/16);
        while (slot<count) {
            Rect r=smallRect(slot,w);
            long big=(long)(r.y/64)*(w/64)+r.x/64;
            if (used.isEmpty() || !used.contains(big)) return slot;
            slot++;
        }
        throw new IllegalStateException("Packing invariant violated");
    }
    private static Rect smallRect(int slot,int w) {
        return new Rect(slot%(w/16)*16,slot/(w/16)*16,16,16);
    }
    // Transform normalized source UV to aux normalized UV, without changing
    // source geometry or guessing which sprite owns the UV. Derivatives use
    // this UNCLAMPED affine transform; compute before any POM displacement.
    static UV convert(Plan p, Mapping m, UV sourceUv) {
        finite(sourceUv);
        double localU=(sourceUv.u*p.sourceWidth-m.source.x)/m.source.width;
        double localV=(sourceUv.v*p.sourceHeight-m.source.y)/m.source.height;
        return new UV((m.aux.x+localU*m.aux.width)/p.width,(m.aux.y+localV*m.aux.height)/p.height);
    }
    static Gradients gradients(Plan p,Mapping m, Gradients source) {
        finite(source.dx); finite(source.dy);
        double scaleU=(double)p.sourceWidth*m.aux.width/(m.source.width*p.width);
        double scaleV=(double)p.sourceHeight*m.aux.height/(m.source.height*p.height);
        return new Gradients(new UV(source.dx.u*scaleU,source.dx.v*scaleV),
                new UV(source.dy.u*scaleU,source.dy.v*scaleV));
    }
    // Call per actual integer mip sampled, before each tap. Explicit clamped
    // taps only; hardware AF/trilinear that ignores this guard is not certified.
    // Each tile's mip must be generated independently, never across neighbors.
    static UV clampAtMip(Plan p, Mapping m, UV uv, int mip) {
        finite(uv);
        if (mip<0 || mip>=p.mipCount) throw new IllegalArgumentException("Unsupported mip");
        int aw=p.width>>mip, ah=p.height>>mip;
        Rect r=m.aux;
        return new UV(clamp(uv.u,((r.x>>mip)+.5)/aw,(((r.x+r.width)>>mip)-.5)/aw),
                clamp(uv.v,((r.y>>mip)+.5)/ah,(((r.y+r.height)>>mip)-.5)/ah));
    }
    static double lod(Plan p,Gradients aux) {
        finite(aux.dx); finite(aux.dy);
        double rho=Math.max(Math.hypot(aux.dx.u*p.width,aux.dx.v*p.height),
                Math.hypot(aux.dy.u*p.width,aux.dy.v*p.height));
        return clamp(Math.log(Math.max(1,rho))/Math.log(2),0,p.mipCount-1);
    }
    private static void finite(UV uv) {
        if (uv == null || !Double.isFinite(uv.u) || !Double.isFinite(uv.v))
            throw new IllegalArgumentException("Non-finite UV");
    }
    private static double clamp(double v,double min,double max) { return Math.max(min,Math.min(max,v)); }
}
