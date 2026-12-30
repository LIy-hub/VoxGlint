package dev.minecraftue.bridge;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

/** Pure-JDK framing for bounded authored auxiliary maps. */
final class PbrContainer {
    private static final int VGP1 = 0x56475031, VGP2 = 0x56475032;
    static final int MAX_ENTRIES = 2048, TILE_BYTES = 64 * 64 * 6;
    static final int MAX_LIBRARY_BYTES = 6 + MAX_ENTRIES * (1 + 255 + 32 + TILE_BYTES);
    record Entry(byte[] fingerprint, byte[] pixels) {}
    record Parsed(Map<String, Entry> entries, byte[] revision) {}

    private PbrContainer() {}

    static Parsed read(InputStream input, MessageDigest digest) throws IOException {
        // The bounded count and unsigned name length cap record allocations.
        // Stream records directly: no unbounded readAllBytes nor whole-file copy.
        var stream = new DataInputStream(new DigestInputStream(input, digest));
        int magic = stream.readInt();
        int count;
        if (magic == VGP1) {
            count = stream.readUnsignedByte();
        } else if (magic == VGP2) {
            count = stream.readUnsignedShort();
            if (count <= 255) throw new IOException("Noncanonical VGP2 count");
        } else throw new IOException("Invalid PBR magic");
        if (count < 1 || count > MAX_ENTRIES) throw new IOException("Invalid PBR count");
        var entries = new HashMap<String, Entry>();
        for (int i = 0; i < count; ++i) {
            int length = stream.readUnsignedByte();
            if (length == 0) throw new IOException("Empty PBR material name");
            byte[] encoded = new byte[length];
            stream.readFully(encoded);
            for (byte b : encoded) {
                if (!((b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || b == '_'))
                    throw new IOException("Invalid PBR material name");
            }
            String name = new String(encoded, StandardCharsets.US_ASCII);
            if (entries.containsKey(name)) throw new IOException("Duplicate PBR material " + name);
            byte[] fingerprint = new byte[32], pixels = new byte[TILE_BYTES];
            stream.readFully(fingerprint);
            stream.readFully(pixels);
            entries.put(name, new Entry(fingerprint, pixels));
        }
        if (stream.read() != -1) throw new IOException("Trailing PBR data");
        return new Parsed(Map.copyOf(entries), digest.digest());
    }
}
