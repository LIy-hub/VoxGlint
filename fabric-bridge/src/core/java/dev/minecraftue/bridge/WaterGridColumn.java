package dev.minecraftue.bridge;

import java.nio.ByteBuffer;

/** A complete column snapshot. Any change, including a lower edge alone, dirties the tile. */
record WaterGridColumn(int cell, int group, int open, int lower, int lowerGroup, int lowerOpen, boolean overflow) {
    static final int KNOWN = 1 << 26, PRESENT = 1 << 27;
    static final int WORLD_TOPOLOGY = 8;
    static final WaterGridColumn DRY = new WaterGridColumn(KNOWN, 0, 0, 0, 0, 0, false);

    WaterGridColumn {
        if (((open | lowerOpen) & ~15) != 0 || ((group | lowerGroup) & ~65535) != 0
                || (cell & KNOWN) == 0 || ((cell & PRESENT) == 0 && (cell != KNOWN || group != 0))
                || (group == 0 && (open != 0 || lower != 0))
                || (lower == 0 ? lowerGroup != 0 || lowerOpen != 0 || overflow
                        : lowerGroup == 0 || (lower & (KNOWN | PRESENT)) != (KNOWN | PRESENT)
                          || height(lower) >= height(cell))
                || (overflow && (open | lowerOpen) != 0)) {
            throw new IllegalArgumentException("Invalid water grid column");
        }
    }

    private static int height(int cell) {
        return (cell & 2047) * 64 + ((cell >>> 11) & 63);
    }

    WaterGridColumn withLower(int data, int id, int edges) {
        // A third surface is ambiguous. Preserve both height samples for diagnostics only.
        return lower == 0 ? new WaterGridColumn(cell, group, open, data, id, edges, false)
                : new WaterGridColumn(cell, group, 0, lower, lowerGroup, 0, true);
    }

    static ByteBuffer frame(int scene, int x, int z, WaterGridColumn[] columns, boolean topology) {
        return frame(scene,x,z,columns,topology,null);
    }

    static ByteBuffer frame(int scene, int x, int z, WaterGridColumn[] columns, boolean topology,
                            java.util.function.IntToLongFunction revision) {
        long sections = 0;
        if (columns.length != 256) throw new IllegalArgumentException("Expected a 16x16 tile");
        int count = 0, layers = 0;
        for (WaterGridColumn c : columns) {
            if ((c.cell & PRESENT) == 0) continue;
            if (topology != (c.group != 0)) throw new IllegalArgumentException("Mixed water grid schemas");
            if (topology) ++count;
            if (revision != null) {
                sections |= 1L << ((height(c.cell)-1) >>> 10);
                if (c.lower != 0) sections |= 1L << ((height(c.lower)-1) >>> 10);
            }
            if (c.lower != 0) ++layers;
        }
        int extra = count == 0 ? 0 : 4 + 4 * count + 8 * layers;
        if (count != 0 && revision != null) extra += 8 + 8*Long.bitCount(sections);
        ByteBuffer out = BridgeWire.frame(BridgeWire.CHUNK_WATER_GRID, BridgeWire.CHUNK_WATER_GRID_BYTES + extra)
                .putInt(scene).putInt(x).putInt(z);
        for (WaterGridColumn c : columns) out.putInt(c.cell);
        if (count != 0) {
            out.putShort((short) (revision == null ? 1 : 2)).putShort((short) count);
            for (int i = 0; i < columns.length; ++i) {
                WaterGridColumn c = columns[i];
                if (c.group == 0) continue;
                int flags = c.open | (c.lower != 0 ? 16 : 0) | (c.overflow ? 32 : 0);
                out.put((byte) i).put((byte) flags).putShort((short) c.group);
                if (c.lower != 0)
                    out.putInt(c.lower).putShort((short) c.lowerGroup).put((byte) c.lowerOpen).put((byte) 0);
            }
            if (revision != null) {
                out.putLong(sections);
                while (sections != 0) {
                    out.putLong(revision.applyAsLong(Long.numberOfTrailingZeros(sections)));
                    sections &= sections - 1;
                }
            }
        }
        return out.flip();
    }
}
