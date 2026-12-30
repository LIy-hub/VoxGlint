package dev.minecraftue.bridge;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;

/** Strict optional VGH1 format. VGP and legacy wire framing remain independent. */
final class HeightContainer {
    static final int EDGE = 64, TILE_BYTES = EDGE * EDGE, OPAQUE_STATIC = 1;
    static final int MAX_ENTRIES = 255, MAX_NAME = 96;
    private static final int MAGIC = 0x56474831;
    private HeightContainer() {}

    static MessageDigest sha256() {
        try { return MessageDigest.getInstance("SHA-256"); }
        catch (NoSuchAlgorithmException e) { throw new IllegalStateException(e); }
    }

    static final class Entry {
        private final byte[] fingerprint, depth;
        Entry(byte[] fingerprint, byte[] depth) {
            if (fingerprint.length != 32 || depth.length != TILE_BYTES)
                throw new IllegalArgumentException("Invalid height tile");
            this.fingerprint = fingerprint.clone();
            this.depth = depth.clone();
        }
        boolean matches(byte[] nativeRgba) {
            if (nativeRgba.length != 16 * 16 * 4) return false;
            for (int i=3; i<nativeRgba.length; i+=4)
                if (nativeRgba[i] != (byte)255) return false;
            return Arrays.equals(sha256().digest(nativeRgba), fingerprint);
        }
        int depth(int x, int y) { return Byte.toUnsignedInt(depth[y*EDGE+x]); }
        boolean varied() {
            byte first = depth[0];
            for (byte value : depth) if (value != first) return true;
            return false;
        }
    }

    static final class Library {
        private final Map<String, Entry> entries;
        private final byte[] revision;
        Library(Map<String, Entry> entries, byte[] revision) {
            this.entries = Map.copyOf(entries);
            this.revision = revision.clone();
        }
        static Library empty() { return new Library(Map.of(), sha256().digest()); }
        Entry entry(String name) { return entries.get(name); }
        int size() { return entries.size(); }
        byte[] revision() { return revision.clone(); }
        java.util.Set<String> names() { return entries.keySet(); }
    }

    static Library read(InputStream input) throws IOException {
        var digest = sha256();
        var stream = new DataInputStream(new DigestInputStream(input, digest));
        if (stream.readInt()!=MAGIC) throw new IOException("Invalid VGH1 signature");
        int count = stream.readUnsignedByte();
        if (count < 1 || count > MAX_ENTRIES) throw new IOException("Invalid height count");
        var entries = new HashMap<String,Entry>();
        for (int i=0;i<count;i++) {
            int n = stream.readUnsignedByte();
            if (n == 0 || n > MAX_NAME) throw new IOException("Invalid height name length");
            byte[] raw = new byte[n];
            stream.readFully(raw);
            for (byte b : raw) {
                if (!((b>='a' && b<='z') || (b>='0' && b<='9') || b=='_'))
                    throw new IOException("Invalid height name");
            }
            String name = new String(raw, StandardCharsets.US_ASCII);
            if (entries.containsKey(name)) throw new IOException("Duplicate height name");
            byte[] hash = new byte[32], depths = new byte[TILE_BYTES];
            stream.readFully(hash);
            if (stream.readUnsignedByte()!=OPAQUE_STATIC) throw new IOException("Unsupported height flags");
            stream.readFully(depths);
            entries.put(name,new Entry(hash,depths));
        }
        if (stream.read()!=-1) throw new IOException("Trailing height data");
        return new Library(entries,digest.digest());
    }
}
