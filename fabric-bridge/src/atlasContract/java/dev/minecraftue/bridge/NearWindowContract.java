package dev.minecraftue.bridge;

import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.phys.Vec3;

import java.util.HashSet;

final class NearWindowContract {
    public static void main(String[] args) {
        for (boolean batch : new boolean[] {false, true}) {
            if (!NearColumnWindow.canRefill(true, false, false, batch)
                    || NearColumnWindow.canRefill(true, true, false, batch)
                    || NearColumnWindow.canRefill(true, false, true, batch)
                    || NearColumnWindow.canRefill(false, false, false, batch) == batch) {
                throw new AssertionError("between-tick refill crossed a pending edit or rescan");
            }
        }
        var window = new NearColumnWindow();
        var old = new ChunkPos(-1, -18);
        int cases = 0;
        for (int r = 2; r <= 32; r++) {
            for (int dx = -1; dx <= 1; dx++) for (int dz = -1; dz <= 1; dz++) {
                var next = new ChunkPos(McWorld.x(old) + dx, McWorld.z(old) + dz);
                var delta = new HashSet<ChunkPos>();
                var entering = new HashSet<ChunkPos>();
                window.difference(old, next, r, delta);
                window.addOutside(next, old, r, false, entering);
                for (int x = McWorld.x(old) - r - 2; x <= McWorld.x(old) + r + 2; x++) {
                    for (int z = McWorld.z(old) - r - 2; z <= McWorld.z(old) + r + 2; z++) {
                        boolean was = TestTerrain.inView(McWorld.x(old), McWorld.z(old), r, x, z);
                        boolean now = TestTerrain.inView(McWorld.x(next), McWorld.z(next), r, x, z);
                        ChunkPos pos = new ChunkPos(x, z);
                        boolean border = (pos.getChessboardDistance(old) <= r + 1) != (pos.getChessboardDistance(next) <= r + 1);
                        if (delta.remove(pos) != (was != now || border) || entering.remove(pos) != (now && !was))
                            throw new AssertionError("Incorrect delta at " + pos + " radius " + r);
                    }
                }
                if (!delta.isEmpty() || !entering.isEmpty()) throw new AssertionError("Out of bounds");
                cases++;
            }
        }
        Vec3 eye = new Vec3(-8, 80, -280);
        if (!NearColumnWindow.predict(old, null, eye, 8).equals(old)
                || !NearColumnWindow.predict(old, eye, eye, 8).equals(old)
                || !NearColumnWindow.predict(old, eye.add(20, 0, 0), eye, 8).equals(old)
                || McWorld.x(NearColumnWindow.predict(old, eye.add(-4, 0, 0), eye, 8)) != McWorld.x(old) + 3
                || McWorld.x(NearColumnWindow.predict(old, eye.add(4, 0, 0), eye, 8)) != McWorld.x(old) - 3)
            throw new AssertionError("Prediction direction / clamp");
        System.out.println("Near window matched vanilla for " + cases + " cases and passed prediction checks.");
    }
}
