package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.function.IntToLongFunction;

/** CPU-only cross-language fixture. The integrated run supplies a v2 water grid. */
public final class WaterHabitatContract {
    private static void check(boolean condition) {
        if (!condition) throw new AssertionError("Habitat wire contract");
    }

    public static void main(String[] args) throws Exception {
        WaterGridColumn[] tiles = new WaterGridColumn[256];
        int wet = WaterGridColumn.KNOWN | WaterGridColumn.PRESENT | 4 | (56 << 11) | (1 << 17);
        Arrays.fill(tiles, new WaterGridColumn(wet, 1, 15, wet - 2, 1, 0, false));
        ByteBuffer grid;
        if (args.length == 2 && args[1].equals("linked")) {
            // Explicitly request the integrated v2 encoder. A missing overload must fail this run.
            var encoder = WaterGridColumn.class.getDeclaredMethod("frame", int.class, int.class, int.class,
                    WaterGridColumn[].class, boolean.class, IntToLongFunction.class);
            grid = (ByteBuffer) encoder.invoke(null, 7, -1, -2, tiles, true, (IntToLongFunction) index -> index + 37L);
            check(grid.getShort(5 + BridgeWire.CHUNK_WATER_GRID_BYTES) == 2);
            check(grid.getLong(grid.limit() - 8) == 37L);
        } else {
            grid = WaterGridColumn.frame(7, -1, -2, tiles, true);
        }
        int[] sites = new int[512];
        check(WaterHabitatCodec.frame(BridgeWire.CHUNK_WATER_HABITAT, grid, sites) == grid);
        Arrays.fill(sites, 1, 240, WaterHabitatCodec.FREE | WaterHabitatCodec.VALID | WaterHabitatCodec.SAND);
        sites[320] = WaterHabitatCodec.COVER | WaterHabitatCodec.VALID;
        ByteBuffer message = WaterHabitatCodec.frame(BridgeWire.CHUNK_WATER_HABITAT, grid, sites);
        check(message.getInt(0) == message.remaining() - 4 && message.get(4) == 63);
        check(message.getShort(5) == grid.remaining() - 5 && message.getShort(7) == 1 && message.getShort(9) == 2);
        check(message.slice(11, grid.remaining() - 5).equals(grid.slice(5, grid.remaining() - 5)));
        if (args.length != 0) Files.write(Path.of(args[0]), message.array());
        for (int i = 0; i < 512; ++i) sites[i] = WaterHabitatCodec.VALID | WaterHabitatCodec.FREE | (1 + i % 5);
        var worst = WaterHabitatCodec.frame(BridgeWire.CHUNK_WATER_HABITAT, grid, sites);
        check(worst.remaining() == 6 + grid.remaining() + 512 * 8 && worst.getShort(9) == 512);
        System.out.printf("java-pass grid=%d runs=2 added=%d worst_added=%d%n", grid.remaining(),
                message.remaining() - grid.remaining(), worst.remaining() - grid.remaining());
    }
}
