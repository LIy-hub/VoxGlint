package dev.minecraftue.bridge;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.Arrays;

/** No Minecraft/Fabric dependency: executable framing and exact cache digest proof. */
final class PbrContainerContract {
    static void check(boolean condition, String reason) {
        if (!condition) throw new AssertionError(reason);
    }

    private static byte[] fixture(int count) throws Exception {
        var bytes = new ByteArrayOutputStream();
        try (var out = new DataOutputStream(bytes)) {
            if (count <= 255) {
                out.writeInt(0x56475031);
                out.writeByte(count);
            } else {
                out.writeInt(0x56475032);
                out.writeShort(count);
            }
            for (int i = 0; i < count; i++) {
                byte[] name = ("material_" + i).getBytes(StandardCharsets.US_ASCII);
                byte[] fingerprint = MessageDigest.getInstance("SHA-256").digest(name);
                byte[] pixels = new byte[PbrContainer.TILE_BYTES];
                Arrays.fill(pixels, (byte) i);
                out.writeByte(name.length); out.write(name); out.write(fingerprint); out.write(pixels);
            }
        }
        return bytes.toByteArray();
    }

    private static PbrContainer.Parsed read(byte[] bytes) throws Exception {
        return PbrContainer.read(new ByteArrayInputStream(bytes), MessageDigest.getInstance("SHA-256"));
    }

    private static void reject(byte[] bytes) throws Exception {
        try {
            read(bytes);
        } catch (IOException expected) { return; }
        throw new AssertionError("Malformed PBR accepted");
    }

    public static void main(String[] args) throws Exception {
        for (int count : new int[]{1, 24, 226, 255, 256, 320}) {
            byte[] data = fixture(count);
            var decoded = read(data);
            check(decoded.entries().size() == count, "count " + count);
            check(Arrays.equals(decoded.revision(), MessageDigest.getInstance("SHA-256").digest(data)), "revision");
            var entry = decoded.entries().get("material_" + (count-1));
            check(entry.pixels().length == PbrContainer.TILE_BYTES, "tile size");
            check(entry.pixels()[PbrContainer.TILE_BYTES-1] == (byte)(count-1), "tile data");
        }
        byte[] valid = fixture(2);
        reject(Arrays.copyOf(valid, valid.length-1));
        reject(Arrays.copyOf(valid, valid.length+1));
        reject(new byte[]{'V','G','P','1',0});
        reject(new byte[]{'V','G','P','2',0,(byte)255});
        reject(new byte[]{'V','G','P','2',8,1});
        reject(new byte[]{'V','G','P','2',1});
        int firstLength = 1 + valid[5] + 32 + PbrContainer.TILE_BYTES;
        System.arraycopy(valid, 5, valid, 5 + firstLength, firstLength);
        reject(valid);
        valid = fixture(1);
        valid[6] = (byte) '@';
        reject(valid);
        for (String file : args) {
            byte[] data = Files.readAllBytes(Path.of(file));
            var decoded = read(data);
            check(Arrays.equals(decoded.revision(), MessageDigest.getInstance("SHA-256").digest(data)), "actual file revision");
            System.out.println(file + " : " + decoded.entries().size() + " entries");
        }
        System.out.println("PBR container contract passed");
    }
}
