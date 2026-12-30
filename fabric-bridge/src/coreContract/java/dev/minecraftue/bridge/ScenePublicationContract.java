package dev.minecraftue.bridge;

import java.nio.file.Path;
import java.util.Objects;
import java.util.Random;

/** Portable differential test against the fixed WorldBridge scalar assignments. */
public final class ScenePublicationContract {
    private static int assertions;
    private static void check(boolean ok, String message) {
        ++assertions;
        if (!ok) throw new AssertionError(message);
    }

    public static void main(String[] args) {
        var scope = new ScenePublication();
        int serial = 0, published = 0;
        boolean pending = false, failed = false, preload = false;
        Path save = null;

        // Explicit transition checks: a rejected scene advances allocation only.
        check(scope.nextInputScene() == 1 && scope.allocate() == 1, "first allocated scene");
        scope.rejectedWorld();
        check(scope.pending() && scope.published() == 0 && scope.allocated() == 1, "reject keeps allocation gap");
        check(!scope.mayCompareRendererReceipt(true), "reject cannot become ready");
        scope.connectionChanged();
        check(scope.pending() && scope.allocated() == 1 && scope.published() == 0, "reconnect keeps pending/allocation");
        check(scope.allocate() == 2, "retry uses new serial");
        scope.acceptedWorld(Path.of("world-a"), true);
        check(scope.mayCompareRendererReceipt(true) && scope.matchesRendererReceipt(2), "accepted matching receipt");
        check(!scope.matchesRendererReceipt(1) && !scope.mayCompareRendererReceipt(false), "old receipt/absent world");
        scope.revokeAdvertisedSave();
        scope.failTerrain();
        check(scope.allocate() == 3 && scope.published() == 2 && !scope.mayCompareRendererReceipt(true), "fallback empty allocation only");
        check(!scope.saveChanged(null), "fallback revoked advertised save");
        scope = new ScenePublication();

        var rng = new Random(20261228L);
        for (int i = 0; i < 20_000; ++i) {
            Path inputSave = rng.nextBoolean() ? Path.of("world-" + rng.nextInt(4)) : null;
            boolean flag = rng.nextBoolean();
            switch (rng.nextInt(8)) {
                case 0 -> {
                    check(scope.nextInputScene() == serial + 1, "next input scene");
                    check(scope.allocate() == ++serial, "allocator");
                }
                case 1 -> { scope.connectionChanged(); published = 0; }
                case 2 -> { scope.pausedWithWorld(flag); pending |= flag; }
                case 3 -> { scope.rejectedWorld(); pending = true; }
                case 4 -> {
                    scope.acceptedWorld(inputSave, flag);
                    pending = false; published = serial; save = inputSave; preload = flag;
                }
                case 5 -> { scope.clearTerrainFailure(); failed = false; }
                case 6 -> { scope.revokeAdvertisedSave(); save = null; }
                case 7 -> { scope.failTerrain(); failed = true; }
            }
            check(scope.allocated() == serial && scope.published() == published, "published and allocated IDs");
            check(scope.pending() == pending && scope.terrainFailed() == failed && scope.preload() == preload, "state facts");
            check(scope.saveChanged(inputSave) == !Objects.equals(save, inputSave), "save identity");
            boolean ready = !pending && !failed && flag && published != 0 && published == serial;
            int ack = rng.nextBoolean() ? serial : serial - 1;
            check(scope.mayCompareRendererReceipt(flag) == ready, "receipt prerequisites");
            check(scope.matchesRendererReceipt(ack) == (ack == published), "receipt equality");
        }
        for (int mask = 0; mask < 32; ++mask) {
            boolean streaming=(mask&1)!=0, managed=(mask&2)!=0, foreground=(mask&4)!=0,
                    sameScene=(mask&8)!=0, ready=(mask&16)!=0;
            check(ScenePublication.canWrite(streaming, managed, foreground, sameScene, ready)
                    == (streaming && (!managed || (foreground && sameScene && ready))), "all write policy combinations");
        }
        for (int height : new int[]{-1, 0, 1, BridgeWire.MAX_HEIGHT, BridgeWire.MAX_HEIGHT+1}) {
            for (int mask = 0; mask < 4; ++mask) {
                boolean same=(mask&1)!=0, terrainFailed=(mask&2)!=0;
                check(ScenePublication.canBridge(height, same, terrainFailed)
                        == (height > 0 && height <= BridgeWire.MAX_HEIGHT && !(same && terrainFailed)), "height/failure rules");
            }
        }
        System.out.println("ScenePublicationContract PASS: " + assertions + " assertions");
    }
}
