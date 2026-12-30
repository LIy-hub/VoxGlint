package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;

/** Source ranges follow unsorted vertices. Output ranges follow the actual wire order. */
final class FluidRuns {
    record Profile(String id, int family, int tint, int motion, int options, int fog) {
        Profile(String id, int family, int tint, int motion) {
            this(id, family, tint, motion, -1, tint);
        }
        boolean custom() { return options >= 0; }
    }
    record Source(int first, Profile profile, int nativeLayer) {}
    private static final int LAYERS = 6;
    private final ArrayList<ArrayList<Source>> sources = new ArrayList<>();
    private final ArrayList<ArrayList<Range>> ranges = new ArrayList<>();
    private final LinkedHashMap<Profile,Integer> directory = new LinkedHashMap<>();
    private int count;

    static boolean validId(String id) {
        return id.length() <= 255 && id.matches("[a-z0-9_.-]+:[a-z0-9_./-]+");
    }

    FluidRuns(int sourceLayers) {
        for (int i=0; i<sourceLayers; ++i) sources.add(new ArrayList<>());
        for (int i=0; i<LAYERS; ++i) ranges.add(new ArrayList<>());
    }

    void select(int layer, int first, Profile profile, int nativeLayer) {
        var list = sources.get(layer);
        int last = list.size()-1;
        if (last >= 0 && list.get(last).first == first) list.remove(last--);
        if (last < 0 ? profile == null : list.get(last).profile == profile && list.get(last).nativeLayer == nativeLayer) return;
        list.add(new Source(first, profile, nativeLayer));
    }

    private static final class Range {
        final int first, index, nativeLayer;
        int length = 1;
        Range(int first, int index, int nativeLayer) {
            this.first=first;
            this.index=index;
            this.nativeLayer=nativeLayer;
        }
    }

    void emit(int sourceLayer, int quad, int bucket, int target) {
        var list = sources.get(sourceLayer);
        int lo=0, hi=list.size();
        while (lo<hi) {
            int mid=(lo+hi)>>>1;
            if (list.get(mid).first <= quad) lo=mid+1; else hi=mid;
        }
        if (lo==0) return;
        var s=list.get(lo-1);
        if (s.profile==null) return;
        int index=directory.computeIfAbsent(s.profile, k -> directory.size());
        var out=ranges.get(bucket);
        if (!out.isEmpty()) {
            var prev=out.get(out.size()-1);
            if (prev.index==index && prev.nativeLayer==s.nativeLayer && prev.first+prev.length==target) {
                ++prev.length;
                return;
            }
        }
        out.add(new Range(target,index,s.nativeLayer));
        ++count;
    }

    // Opt-in diagnostics only. Counts refer to the sorted, trimmed wire geometry.
    String describe() {
        var profiles = directory.keySet().toArray(Profile[]::new);
        var result = new StringBuilder();
        int[] faces = new int[profiles.length];
        for (int bucket = 0; bucket < LAYERS; ++bucket) {
            for (var r : ranges.get(bucket)) faces[r.index] += r.length;
            for (int i = 0; i < faces.length; ++i) {
                if (faces[i] == 0) continue;
                result.append(' ').append(profiles[i].id).append('@').append(bucket).append('=').append(faces[i]);
                faces[i] = 0;
            }
        }
        return result.toString();
    }

    // Self-contained per section. A stale task cannot bind the directory of a later resource reload.
    ByteBuffer finish(ByteBuffer frame, int geometry, int voxelBytes, int limit) {
        if (count==0) return frame;
        // When identities alternate, one u16 per geometric quad is cheaper than runs.
        // Zero denotes an unprofiled face. The upper 13 bits hold a one-based index.
        int quads = (geometry - 36) / 101;
        boolean dense = directory.size() <= 8191 && count > 8 && 2 * quads < 12 * count;
        int bytes = 16 + (dense ? 2 * quads : 12 * count);
        int schema = 1;
        for (var p: directory.keySet()) {
            bytes += 6 + p.id.length();
            if (p.custom()) {
                schema = 2;
                bytes += 2;
            }
        }
        if (directory.size()>65535 || (long)frame.remaining()-5+bytes>=limit) return null;
        var dst=ByteBuffer.allocate(frame.remaining()+bytes);
        dst.put(frame.duplicate());
        dst.putInt(0,dst.getInt(0)+bytes);
        int flag=5+geometry+4;
        dst.putInt(flag,dst.getInt(flag) | Integer.MIN_VALUE);
        for (var p:directory.keySet()) {
            dst.put((byte)p.id.length()).put(p.id.getBytes(StandardCharsets.US_ASCII))
                .putInt((p.custom() ? Integer.MIN_VALUE : 0) | (p.family<<24) | p.tint).put((byte)p.motion);
            if (p.custom()) dst.putShort((short)p.options);
        }
        for (int i=0; i<LAYERS; ++i) {
            if (dense) {
                int start = dst.position();
                int faces = frame.getInt(17 + 4*i) / 4;
                for (var r : ranges.get(i)) {
                    short entry = (short)(((r.index + 1) << 3) | r.nativeLayer);
                    for (int k=0; k<r.length; ++k) dst.putShort(start + 2*(r.first+k), entry);
                }
                dst.position(start + 2*faces);
            } else {
                for (var r : ranges.get(i))
                    dst.put((byte)i).put((byte)r.nativeLayer).putShort((short)r.index).putInt(r.first).putInt(r.length);
            }
        }
        int records = dense ? Integer.MIN_VALUE | quads : count;
        return dst.putShort((short)schema).putShort((short)directory.size()).putInt(records).putInt(voxelBytes).putInt(bytes).flip();
    }
}
