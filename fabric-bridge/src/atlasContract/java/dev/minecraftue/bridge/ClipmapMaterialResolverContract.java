package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.stream.IntStream;

public final class ClipmapMaterialResolverContract {
    public static void main(String[] args) throws Exception {
        int[] samples = {0xffff0000, 0x800000ff, 0x0000ff00};
        require(ClipmapMaterialResolver.averageLinearRgba(3, i -> samples[i], 0xffffff) == 0xaa005580, "alpha weights");
        require(ClipmapMaterialResolver.averageLinearRgba(1, i -> 0xff808080, 0xff80ff) == 0x370c37ff, "linear fixed tint");
        require(ClipmapMaterialResolver.averageLinearRgba(1, i -> 0x00ffffff, 0xffffff) == 0, "transparent");
        require(ClipmapMaterialResolver.averageLinearRgba(1, i -> 0xffffffff, 0xffffff) == -1, "linear white");

        var query = ByteBuffer.allocate(64).putInt(7).putInt(8).put((byte) 1).put((byte) 1);
        putKey(query, "mod:block[lit=true]");
        putKey(query, "mod:biome");
        var decoded = BridgeWire.decodeClipmapMaterialQuery(query.flip());
        require(decoded.worldSerial() == 7 && decoded.requestId() == 8
                && decoded.blocks().equals(List.of("mod:block[lit=true]"))
                && decoded.biomes().equals(List.of("mod:biome")), "query fields");

        var block = new BridgeWire.ClipmapBlockReply(decoded.blocks().get(0), 1, 0x12345678, 230, 25, 2, 18);
        var missing = ClipmapMaterialResolver.missingBlock("mod:missing");
        var biome = ClipmapMaterialResolver.missingBiome(decoded.biomes().get(0));
        var reply = BridgeWire.clipmapMaterialReply(decoded.worldSerial(), decoded.requestId(), List.of(block, missing), List.of(biome));
        var payload = payload(reply);
        require(payload.getInt() == 7 && payload.getInt() == 8 && payload.getShort() == 2 && payload.getShort() == 1,
                "reply header");
        require(getKey(payload).equals(block.key()) && payload.get() == 1 && payload.getInt() == 0x12345678
                && Byte.toUnsignedInt(payload.get()) == 230 && payload.get() == 25 && payload.get() == 2
                && payload.get() == 18 && payload.get() == 0, "resolved block");
        require(getKey(payload).equals(missing.key()) && payload.getLong() == 0 && payload.getShort() == 0, "missing block");
        require(getKey(payload).equals(biome.key()) && payload.getLong() == 0 && payload.getShort() == 0
                && !payload.hasRemaining(), "missing biome");

        verifyBiomeFrames("mod:" + "a".repeat(248), 1100, 3, 978);
        verifyBiomeFrames("mod:", 1100, 3, 1024);
        System.out.println("Clipmap material contract passed");
    }

    private static void verifyBiomeFrames(String prefix, int count, int scene, int firstCount) {
        var entries = IntStream.range(0, count).mapToObj(i -> new BridgeWire.ClipmapBiomeReply(
                prefix + String.format(java.util.Locale.ROOT, "%04d", i), 1, 0x123456, 0x6789ab, 0xcdef00)).toList();
        var frames = ClipmapMaterialResolver.biomeFrames(scene, entries);
        require(frames.size() == 2, "split into two frames");
        int seen = 0;
        for (var frame : frames) {
            var data = payload(frame);
            require(data.remaining() <= BridgeWire.MAX_CLIPMAP_MATERIAL_REPLY_BYTES, "byte limit");
            require(data.getInt() == scene && data.getInt() == 0 && data.getShort() == 0, "push header");
            int num = Short.toUnsignedInt(data.getShort());
            require(num == (seen == 0 ? firstCount : count - firstCount), "entry limit");
            for (int i = 0; i < num; i++) {
                require(getKey(data).equals(entries.get(seen++).key()) && data.get() == 1, "biome key/status");
                require(data.getInt() == 0x12345667 && data.getInt() == 0x89abcdef && data.get() == 0, "biome RGB");
            }
            require(!data.hasRemaining(), "consumed biome frame");
        }
        require(seen == count, "full biome batch");
    }

    private static ByteBuffer payload(ByteBuffer frame) {
        require(frame.getInt() == frame.remaining() && frame.get() == BridgeWire.CLIPMAP_MATERIAL_REPLY, "frame");
        return frame;
    }

    private static void putKey(ByteBuffer data, String key) {
        byte[] ascii = key.getBytes(StandardCharsets.US_ASCII);
        data.putShort((short) ascii.length).put(ascii);
    }

    private static String getKey(ByteBuffer data) {
        byte[] bytes = new byte[Short.toUnsignedInt(data.getShort())];
        data.get(bytes);
        return new String(bytes, StandardCharsets.US_ASCII);
    }

    private static void require(boolean condition, String label) {
        if (!condition) throw new AssertionError(label);
    }
}
