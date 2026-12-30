package dev.minecraftue.bridge;

import java.nio.ByteBuffer;

import static dev.minecraftue.bridge.BridgeWire.*;

record DynamicGeometry(int texture, int secondaryTexture, int shaderKind, int blend, int topology,
                       ByteBuffer vertices, int hash) {
    DynamicGeometry(int texture, int blend, int topology, ByteBuffer vertices) {
        this(texture, DYNAMIC_WHITE, DYNAMIC_SHADER_STANDARD, blend, topology, vertices, vertices.hashCode());
    }

    DynamicGeometry(int texture, int secondaryTexture, int shaderKind, int blend, int topology, ByteBuffer vertices) {
        this(texture, secondaryTexture, shaderKind, blend, topology, vertices, vertices.hashCode());
    }

    int vertexCount() {
        return vertices.remaining() / DYNAMIC_VERTEX_BYTES;
    }

    // Only negotiated particle quads use this topology code on the wire.
    // Internally they are ordinary quads, including during sorting and batching.
    static final int PARTICLE_KIND_QUADS = 0x84;

    ByteBuffer encode(int scene, int space, int meshId) {
        return encode(scene, space, meshId, false);
    }

    ByteBuffer encode(int scene, int space, int meshId, boolean waterParticleKinds) {
        int wireTopology = waterParticleKinds && space == DYNAMIC_PARTICLES && topology == 4
                ? PARTICLE_KIND_QUADS : topology;
        boolean hasSpecial = shaderKind != DYNAMIC_SHADER_STANDARD || secondaryTexture != DYNAMIC_WHITE;
        int headerBytes = DYNAMIC_MESH_HEADER_BYTES + (hasSpecial ? DYNAMIC_MESH_SPECIAL_EXT_BYTES : 0);
        ByteBuffer packet = frame(DYNAMIC_MESH, headerBytes + vertices.remaining())
                .putInt(scene).put((byte) space).putInt(meshId).putInt(texture)
                .put((byte) blend).put((byte) wireTopology).putInt(vertexCount());
        if (hasSpecial) {
            packet.put((byte) shaderKind).putInt(secondaryTexture);
        }
        return packet.put(vertices.duplicate()).flip();
    }

    @Override
    public int hashCode() {
        int result = 31 * texture + secondaryTexture;
        result = 31 * result + shaderKind;
        result = 31 * result + topology;
        result = 31 * result + blend;
        return 31 * result + hash;
    }
}
