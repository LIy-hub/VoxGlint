package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.QuadInstance;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.state.BlockState;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

final class CrackMesh {
    private static final Direction[] DIRECTIONS = Direction.values();

    private CrackMesh() {}

    static ByteBuffer build(int scene, BlockPos pos, int sourceId, int stage,
                            BlockState state, BlockStateModelSet models, net.minecraft.world.level.BlockGetter level) {
        var random = RandomSource.create();
        List<BlockStateModelPart> parts = new ArrayList<>();
        McQuads.collect(models, state, random, state.getSeed(pos), parts);

        List<BakedQuad> quads = new ArrayList<>();
        for (BlockStateModelPart part : parts) {
            for (Direction direction : DIRECTIONS) {
                if (!addQuads(quads, part.getQuads(direction))) {
                    return null;
                }
            }
            if (!addQuads(quads, part.getQuads(null))) {
                return null;
            }
        }
        if (quads.isEmpty()) {
            return null;
        }

        int count = quads.size() * McQuads.CORNERS;
        ByteBuffer frame = header(scene, pos, sourceId, stage,
                Integer.BYTES + count * BridgeWire.CRACK_VERTEX_BYTES).putInt(count);
        // Vanilla uses the seeded model parts and the same pose for the mesh and decal projection.
        var pose = new PoseStack();
        var offset = McTerrain.offset(state, level, pos);
        pose.translate(offset.x, offset.y, offset.z);
        var decal = McTerrain.decalGenerator(new Writer(frame), pose.last());
        var quadInstance = new QuadInstance();
        for (BakedQuad quad : quads) {
            McTerrain.decal(decal, pose.last(), quad, quadInstance);
        }
        return frame.flip();
    }

    private static boolean addQuads(List<BakedQuad> quads, List<BakedQuad> face) {
        if (face.size() > BridgeWire.MAX_CRACK_VERTICES / McQuads.CORNERS - quads.size()) {
            return false;
        }
        quads.addAll(face);
        return true;
    }

    static ByteBuffer clear(int scene, BlockPos pos, int sourceId) {
        return header(scene, pos, sourceId, BridgeWire.CLEAR_CRACK, 0).flip();
    }

    private static ByteBuffer header(int scene, BlockPos pos, int sourceId, int stage, int meshBytes) {
        return BridgeWire.frame(BridgeWire.CRACK_UPDATE, BridgeWire.CRACK_HEADER_BYTES + meshBytes)
                .putInt(scene).putInt(sourceId).putInt(pos.getX()).putInt(pos.getY()).putInt(pos.getZ())
                .put((byte) stage);
    }

    private static final class Writer extends BridgeVertexConsumer {
        private final ByteBuffer frame;

        Writer(ByteBuffer frame) {
            this.frame = frame;
        }

        // The older VertexConsumer closes each decal explicitly after emitting position and UV.
        @Override
        void flushVertex() {
            if (frame.remaining() % BridgeWire.CRACK_VERTEX_BYTES != 0) {
                throw new IllegalStateException("Incomplete crack vertex");
            }
        }

        @Override
        public VertexConsumer addVertex(float x, float y, float z) {
            frame.putFloat(x).putFloat(y).putFloat(z);
            return this;
        }

        @Override
        public VertexConsumer setUv(float u, float v) {
            frame.putFloat(u).putFloat(v);
            return this;
        }

        @Override
        public VertexConsumer setColor(int red, int green, int blue, int alpha) { return this; }

        @Override
        public VertexConsumer setColor(int color) { return this; }

        @Override
        public VertexConsumer setUv1(int u, int v) { return this; }

        @Override
        public VertexConsumer setUv2(int u, int v) { return this; }

        @Override
        public VertexConsumer setNormal(float x, float y, float z) { return this; }

        @Override
        public VertexConsumer setLineWidth(float width) { return this; }
    }
}
