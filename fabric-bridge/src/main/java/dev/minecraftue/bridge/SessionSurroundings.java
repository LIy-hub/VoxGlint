package dev.minecraftue.bridge;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.phys.Vec3;
import org.joml.Vector3fc;

import java.util.HashMap;
import java.util.Map;

/** Loaded blocks within eight metres of the eye. Never generates or requests missing terrain. */
final class SessionSurroundings {
    private long next;
    private int lastScene;
    private Vec3 last = Vec3.ZERO;

    void sample(ClientLevel level, int scene, Vec3 eye, Vector3fc forward) {
        if (!SessionPerf.ACTIVE) return;
        long start = System.nanoTime();
        if (lastScene == scene && start < next && (next - start > 300_000_000L || eye.distanceToSqr(last) < 4)) return;
        next = start + 500_000_000L;
        last = eye;
        lastScene = scene;
        var materials = new HashMap<String,Integer>();
        var emitters = new HashMap<String,Integer>();
        var colors = new HashMap<String,Integer>();
        int x=(int)Math.floor(eye.x), y=(int)Math.floor(eye.y), z=(int)Math.floor(eye.z);
        var pos = new BlockPos.MutableBlockPos();
        int total=0, missing=0, glass=0, front=0, luminous=0;
        double nearest=Double.POSITIVE_INFINITY;
        for (int cx=(x-8)>>4; cx<=(x+8)>>4; ++cx) {
            for (int cz=(z-8)>>4; cz<=(z+8)>>4; ++cz) {
                var chunk = McChunks.loaded(level.getChunkSource(),cx,cz);
                for (int i=Math.max(cx*16,x-8); i<=Math.min(cx*16+15,x+8); ++i) {
                    for (int k=Math.max(cz*16,z-8); k<=Math.min(cz*16+15,z+8); ++k) {
                        double dx=i+.5-eye.x, dz=k+.5-eye.z;
                        double h=dx*dx+dz*dz;
                        if (h>64) continue;
                        for (int j=y-8; j<=y+8; ++j) {
                            double dy=j+.5-eye.y, d=h+dy*dy;
                            if (d>64) continue;
                            ++total;
                            if (chunk==null) { ++missing; continue; }
                            BlockState state=chunk.getBlockState(pos.set(i,j,k));
                            if (state.isAir()) continue;
                            String key=BuiltInRegistries.BLOCK.getKey(state.getBlock()).toString();
                            materials.merge(key,1,Integer::sum);
                            if (key.endsWith("_stained_glass") || key.endsWith("_stained_glass_pane")) {
                                ++glass;
                                nearest=Math.min(nearest,d);
                                if (dx*forward.x()+dy*forward.y()+dz*forward.z() >= Math.sqrt(d)*.70710678) ++front;
                                colors.merge(key,1,Integer::sum);
                            }
                            if (state.getLightEmission()>0) {
                                ++luminous;
                                emitters.merge(key,1,Integer::sum);
                            }
                        }
                    }
                }
            }
        }
        SessionPerf.surroundings(scene, eye, forward, total, missing, glass, front, luminous,
                glass==0 ? -1 : Math.sqrt(nearest), encode(materials,12),encode(emitters,16),encode(colors,16),start);
    }

    private static String encode(Map<String,Integer> counts, int cap) {
        var out = new StringBuilder();
        counts.entrySet().stream().sorted(Map.Entry.<String,Integer>comparingByValue().reversed()
                .thenComparing(Map.Entry.comparingByKey())).limit(cap)
                .forEach(e -> out.append(e.getKey()).append('=').append(e.getValue()).append(';'));
        return out.toString();
    }
}
