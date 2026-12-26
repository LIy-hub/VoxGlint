package dev.minecraftue.bridge.diag;

import dev.minecraftue.bridge.McWorld;

import net.minecraft.client.Minecraft;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.phys.BlockHitResult;
import net.minecraft.world.phys.EntityHitResult;
import net.minecraft.world.phys.HitResult;

import java.time.Instant;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

public final class InspectProbe {
    private static final int MAX_EVENTS = 256;
    public static final InspectProbe INSTANCE = new InspectProbe();
    private boolean requested;
    private Map<String, Object> report;
    private Entity entity;
    private BlockPos position;
    private BlockEntity blockEntity;
    private final List<Map<String, Object>> events = new ArrayList<>();
    private long extraEvents;
    boolean collectingTarget;

    public boolean request() {
        if (requested || report != null) return false;
        requested = true;
        return true;
    }

    public boolean pending() { return requested; }
    public boolean inFrame() { return report != null; }
    public boolean collectingGeometry() { return collectingTarget; }
    public BlockPos blockPosition() { return position; }
    public boolean wantsDynamic() { return inFrame() && (entity != null || blockEntity != null); }

    public void begin(Minecraft client, boolean bridged, int scene, boolean ready, Integer scaleShift) {
        if (!requested) return;
        requested = false;
        report = JsonWriter.object("at", Instant.now(), "scene", scene, "bridged", bridged,
                "terrainReady", ready, "atlasScaleShift", scaleShift);
        if (client.level == null) {
            report.put("target", JsonWriter.object("kind", "none", "reason", "no-world"));
            return;
        }
        report.put("dimension", McWorld.id(client.level.dimension()).toString());
        if (client.hitResult instanceof EntityHitResult hit) {
            entity = hit.getEntity();
            report.put("target", JsonWriter.object("kind", "entity",
                    "type", BuiltInRegistries.ENTITY_TYPE.getKey(entity.getType()),
                    "entityId", entity.getId(), "uuid", entity.getUUID(),
                    "x", entity.getX(), "y", entity.getY(), "z", entity.getZ()));
        } else if (client.hitResult instanceof BlockHitResult hit && hit.getType() == HitResult.Type.BLOCK) {
            position = hit.getBlockPos().immutable();
            blockEntity = client.level.getBlockEntity(position);
            var state = client.level.getBlockState(position);
            report.put("target", JsonWriter.object("kind", blockEntity == null ? "block" : "block-entity",
                    "x", position.getX(), "y", position.getY(), "z", position.getZ(),
                    "section", SectionPos.of(position).asLong(), "face", hit.getDirection(),
                    "state", state.toString(), "renderShape", state.getRenderShape(),
                    "blockEntityType", blockEntity == null ? null
                            : BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(blockEntity.getType())));
        } else {
            report.put("target", JsonWriter.object("kind", "none", "reason", "crosshair-miss"));
        }
    }

    public boolean matches(Entity candidate, BlockEntity block) {
        return (entity != null && entity == candidate) || (blockEntity != null && block == blockEntity);
    }

    public void enterTarget() {
        collectingTarget = true;
        MissedCaptureTracker.refreshHooks();
    }

    public void leaveTarget() {
        collectingTarget = false;
        MissedCaptureTracker.refreshHooks();
    }

    public void event(String name, Object... pairs) {
        if (events.size() >= MAX_EVENTS) {
            extraEvents++;
            return;
        }
        var details = JsonWriter.object(pairs);
        details.put("event", name);
        events.add(details);
    }

    public Map<String, Object> finish(String stage) {
        if (report == null) return null;
        report.put("result", stage);
        report.put("events", List.copyOf(events));
        report.put("unlistedEvents", extraEvents);
        Map<String, Object> result = report;
        report = null;
        entity = null;
        position = null;
        blockEntity = null;
        events.clear();
        extraEvents = 0;
        leaveTarget();
        return result;
    }
}
