package dev.minecraftue.bridge;

import java.nio.ByteBuffer;

/** Negotiated replacement for a near water tile. No changes to the embedded grid payload. */
final class WaterHabitatCodec {
    private WaterHabitatCodec() {}

    static final int WORLD_FLAG = 32;
    static final int SKY = 1 << 14, SNOW = 1 << 15, RAIN = 1 << 16, COLD = 1 << 17;
    static final int FREE = 1 << 18, COVER = 1 << 19, SAND_BANK = 1 << 20, VALID = 1 << 21;
    static final int SAND = 1, MUD = 2, ROCK = 3, GRAVEL = 4, CORAL = 5;
    static final int LEAF = 1, PETAL = 2, ROOT = 3, WOOD = 4, PAD = 5;

    static ByteBuffer frame(int id, ByteBuffer grid, int[] sites) {
        int bytes = grid.remaining() - 5;
        if (sites.length != 512 || bytes < BridgeWire.CHUNK_WATER_GRID_BYTES || bytes > 4632
                || grid.getInt(0) != bytes + 1 || grid.get(4) != BridgeWire.CHUNK_WATER_GRID)
            throw new IllegalArgumentException("Invalid habitat grid");
        int runs = 0;
        for (int i = 0; i < sites.length; i++)
            if (sites[i] != 0 && (i == 0 || sites[i] != sites[i - 1])) ++runs;
        if (runs == 0) return grid; // Also invalidates the last classification, if any.
        var data = BridgeWire.frame(id, 6 + bytes + 8 * runs)
                .putShort((short) bytes).putShort((short) 1).putShort((short) runs)
                .put(grid.slice(5, bytes));
        for (int i = 0, end; i < sites.length; i = end) {
            end = i + 1;
            while (end < sites.length && sites[end] == sites[i]) ++end;
            if (sites[i] != 0) data.putShort((short) i).putShort((short) (end - i)).putInt(sites[i]);
        }
        return data.flip();
    }
}
