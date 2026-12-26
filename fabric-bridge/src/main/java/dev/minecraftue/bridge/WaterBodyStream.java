package dev.minecraftue.bridge;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.item.ItemEntity;
import net.minecraft.world.entity.vehicle.boat.AbstractBoat;
import net.minecraft.world.phys.Vec3;

final class WaterBodyStream {
    private static final int LIMIT = 128;
    private static final int HEADER_BYTES = 6;
    private static final int BODY_BYTES = 37;
    private final Vec3 eye;
    private final List<Body> bodies = new ArrayList<>();

    WaterBodyStream(Vec3 eye) {
        this.eye = eye;
    }

    void capture(Entity entity, float partial) {
        if (entity.isSpectator() || entity.distanceToSqr(eye) > 48 * 48) return;
        var box = entity.getBoundingBox();
        Vec3 offset = entity.getPosition(partial).subtract(entity.position());
        Vec3 contact = new Vec3((box.minX + box.maxX) * 0.5, box.minY, (box.minZ + box.maxZ) * 0.5).add(offset);
        if (!(Math.abs(contact.x) <= 32_000_000 && Math.abs(contact.y) <= 32_000_000
                && Math.abs(contact.z) <= 32_000_000 && Math.abs(contact.y - eye.y) <= 18)) return;
        float width = (float) Math.max(box.getXsize(), box.getZsize());
        float height = (float) box.getYsize();
        if (!(width > 0 && height > 0 && Float.isFinite(width) && Float.isFinite(height))) return;
        int kind = entity instanceof ItemEntity ? 1 : entity instanceof AbstractBoat ? 2 : 0;
        bodies.add(new Body(entity.getId(), contact, BridgeMath.clamp(width * 0.5f, 0.08f, 2.0f),
                Math.min(height, 32.0f), kind));
    }

    List<Body> snapshot() {
        if (bodies.size() > LIMIT) {
            bodies.sort(Comparator.comparingDouble((Body body) -> body.contact().distanceToSqr(eye))
                    .thenComparingInt(Body::id));
            bodies.subList(LIMIT, bodies.size()).clear();
        }
        bodies.sort(Comparator.comparingInt(Body::id));
        return bodies;
    }

    static ByteBuffer encode(int scene, List<Body> bodies) {
        ByteBuffer packet = BridgeWire.frame(BridgeWire.WATER_BODIES, HEADER_BYTES + BODY_BYTES * bodies.size())
                .putInt(scene).putShort((short) bodies.size());
        for (Body body : bodies) {
            Vec3 p = body.contact();
            packet.putInt(body.id()).putDouble(p.x).putDouble(p.y).putDouble(p.z)
                    .putFloat(body.radius()).putFloat(body.height()).put((byte) body.kind());
        }
        return packet.flip();
    }

    record Body(int id, Vec3 contact, float radius, float height, int kind) {}
}
