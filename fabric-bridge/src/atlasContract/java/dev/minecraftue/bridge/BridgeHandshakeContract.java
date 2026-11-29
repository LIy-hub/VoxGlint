package dev.minecraftue.bridge;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.regex.Pattern;

public final class BridgeHandshakeContract {
    public static void main(String[] args) throws Exception {
        RendererInstaller.Release release = RendererInstaller.RELEASE;
        require(release != null && release.protocol() == BridgeWire.VERSION, "Packaged protocol version differs from Java");
        String nativeHeader = Files.readString(Path.of(args[0]));
        require(nativeField(nativeHeader, "Version") == BridgeWire.VERSION, "UE/Java protocol version differs");
        require(nativeField(nativeHeader, "ResetPayloadBytes") == BridgeWire.RESET_PAYLOAD_BYTES, "UE/Java Reset size differs");
        require(nativeField(nativeHeader, "ControlShmBytes") == BridgeWire.CONTROL_SHM_BYTES, "UE/Java mapping frame size differs");
        require(nativeField(nativeHeader, "Magic") == BridgeWire.MAGIC, "UE/Java bridge magic differs");
        require(nativeField(nativeHeader, "Port") == BridgeWire.PORT, "UE/Java development port differs");

        long nonce = 0x1020304050607080L;
        ByteBuffer reset = BridgeWire.reset(nonce);
        int frameBytes = reset.getInt();
        require(frameBytes == 17 && Byte.toUnsignedInt(reset.get()) == BridgeWire.RESET, "Reset framing changed");
        require(BridgeWire.acceptsReset(reset, frameBytes, nonce), "Matching Reset was rejected");
        require(!BridgeWire.acceptsReset(oldReset(29, nonce + 1), frameBytes, nonce),
                "Unrelated Reset produced a protocol rejection");
        require(!BridgeWire.acceptsReset(ByteBuffer.allocate(0), 1, nonce), "Truncated Reset was accepted");
        expectMismatch(() -> BridgeWire.acceptsReset(oldReset(29, nonce), frameBytes, nonce), "29");
        expectMismatch(() -> BridgeWire.acceptsReset(oldReset(31, nonce), frameBytes, nonce), "31");

        String current = "1234 " + BridgeWire.VERSION + " 49152\n";
        require(BridgeWire.readRendererPort(current, 1234) == 49152, "Managed renderer port was not accepted");
        expectMismatch(() -> BridgeWire.readRendererPort("1234 29 49152", 1234), "29");
        expectMismatch(() -> BridgeWire.readRendererPort("1234 31 49152", 1234), "31");
        expectMalformed(() -> BridgeWire.readRendererPort(current, 4321));
        expectMalformed(() -> BridgeWire.readRendererPort("1234 " + BridgeWire.VERSION + " 65536", 1234));

        System.out.println("BridgeHandshakeContract OK (wire parity, Reset, nonce, managed ready, incompatible versions)");
    }

    private static int nativeField(String source, String name) {
        var match = Pattern.compile("\\b" + name + "\\s*=\\s*(0x[0-9A-Fa-f]+|[0-9]+);").matcher(source);
        require(match.find(), "Native field missing: " + name);
        return Integer.decode(match.group(1));
    }

    private static ByteBuffer oldReset(int version, long nonce) {
        return ByteBuffer.allocate(BridgeWire.RESET_PAYLOAD_BYTES)
                .putInt(BridgeWire.MAGIC).putInt(version).putLong(nonce).flip();
    }

    private static void expectMismatch(Handshake action, String expected) throws IOException {
        try {
            action.run();
        } catch (BridgeWire.ProtocolMismatch mismatch) {
            require(mismatch.rendererProtocol.equals(expected)
                    && mismatch.getMessage().contains("Mod protocol " + BridgeWire.VERSION),
                    "Incompatible protocol did not identify both versions");
            return;
        }
        throw new AssertionError("Incompatible protocol was accepted");
    }

    private static void expectMalformed(Handshake action) throws IOException {
        try {
            action.run();
        } catch (BridgeWire.ProtocolMismatch mismatch) {
            throw new AssertionError("Malformed response was classified as incompatible", mismatch);
        } catch (IOException expected) {
            return;
        }
        throw new AssertionError("Malformed response was accepted");
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    @FunctionalInterface
    private interface Handshake {
        void run() throws IOException;
    }
}
