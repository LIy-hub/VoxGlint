package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.minecraftue.bridge.DynamicSceneStream.CapturedObject;
import dev.minecraftue.bridge.diag.MissedCaptureTracker;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.particle.ParticleRenderType;
import net.minecraft.client.renderer.MultiBufferSource;
import net.minecraft.client.renderer.RenderType;
import net.minecraft.client.renderer.blockentity.TheEndPortalRenderer;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.resources.ResourceLocation;
import net.minecraft.util.Mth;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.phys.Vec3;

import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Consumer;

import static dev.minecraftue.bridge.BridgeWire.*;
import static dev.minecraftue.bridge.diag.MissedCaptureTracker.Reason.*;

/** Collect vanilla immediate draws without starting a GL batch or borrowing Minecraft's active buffer. */
final class DynamicMeshCapture extends DynamicVertices implements MultiBufferSource {
    private final Map<RenderType, VertexSink> combined = new IdentityHashMap<>();
    private ResourceLocation skin;
    int glint;

    DynamicMeshCapture(DynamicTextureStream textures) { super(textures); }

    record Context(Frustum frustum) {}

    Context prepare(Minecraft client, Camera camera, LegacyFrame renderState) {
        client.getEntityRenderDispatcher().prepare(client.level, camera, client.crosshairPickEntity);
        return new Context(renderState.camera().frustum);
    }

    void prepareBlocks(Minecraft client, Camera camera, Vec3 eye) {
        client.getBlockEntityRenderDispatcher().prepare(client.level, camera, client.hitResult);
    }

    private List<DynamicGeometry> capture(Minecraft client, int budget, Vec3 eye, ResourceLocation skin,
                                          boolean particles, boolean submerged, int emission, Runnable draw) {
        minecraft = client;
        remaining = remainingFoil = budget;
        eyeInSpace = eye;
        this.skin = skin;
        particleCapture = particles;
        submergedItem = submerged;
        blockEmission = emission;
        try {
            glint = (int) Math.round(BridgeMath.clamp(client.options.glintStrength().get(), 0.0, 1.0) * 255.0);
            if (particles) ParticleLighting.begin();
            try {
                draw.run();
            } finally {
                if (particles) ParticleLighting.end();
            }
            return finishGeometry(glint);
        } finally {
            combined.clear();
            clearGeometry();
            this.skin = null;
            submergedItem = false;
            blockEmission = 0;
        }
    }

    List<DynamicGeometry> hands(Minecraft client, Camera camera, McFrameTime delta, Context context, int budget,
                                Consumer<PoseStack> handEffects, boolean handsVisible, boolean itemActivationActive) {
        // GameRenderer renders the item activation in the GUI pass in the immediate renderer.
        if (!handsVisible) return List.of();
        return capture(client, budget, Vec3.ZERO, McView.skin(client.player), false, false, 0, () -> {
            var pose = new PoseStack();
            handEffects.accept(pose);
            McImmediate.hands(client, delta.camera(), pose, this);
        });
    }

    CapturedObject entity(Minecraft client, LegacyCamera cameraState, Context context, Entity entity,
                          float partial, int budget, boolean local, boolean forceAuthoritative,
                          boolean submergedItem, CapturedObject reusableItem) {
        var dispatcher = client.getEntityRenderDispatcher();
        Vec3 position = local ? Vec3.ZERO : entity.getPosition(partial);
        Vec3 eye = local ? Vec3.ZERO : cameraState.pos.subtract(position);
        var skin = entity instanceof net.minecraft.client.player.AbstractClientPlayer player
                ? McView.skin(player) : null;
        var parts = capture(client, budget, eye, skin, false, submergedItem, 0, () ->
                dispatcher.render(entity, 0, 0, 0, Mth.lerp(partial, entity.yRotO, entity.getYRot()), partial,
                        new PoseStack(), this, dispatcher.getPackedLightCoords(entity, partial)));
        // Vanilla has already baked bob and spin into the positions. Recover motion from vertices.
        return new CapturedObject(parts, position, 0, false, true);
    }

    List<DynamicGeometry> block(Minecraft client, LegacyCamera cameraState, McFrameTime delta, Context context,
                                BlockEntity block, int budget, int emission) {
        var dispatcher = client.getBlockEntityRenderDispatcher();
        if (dispatcher.getRenderer(block) == null) return null;
        return capture(client, budget, cameraState.pos.subtract(Vec3.atLowerCornerOf(block.getBlockPos())),
                null, false, false, emission, () -> dispatcher.render(block,
                        delta.world(), new PoseStack(), this));
    }

    List<DynamicGeometry> particles(Minecraft client, Camera camera, LegacyCamera cameraState, McFrameTime delta,
                                    Context context, int budget) {
        if (client.particleEngine.particles.isEmpty()) return List.of();
        return capture(client, budget, Vec3.ZERO, null, true, false, 0, () -> {
            float tick = delta.world();
            for (var entry : client.particleEngine.particles.entrySet()) {
                var type = entry.getKey();
                if (type == ParticleRenderType.NO_RENDER || entry.getValue().isEmpty()) continue;
                boolean terrain = type == ParticleRenderType.TERRAIN_SHEET;
                if (!terrain && type != ParticleRenderType.PARTICLE_SHEET_LIT
                        && type != ParticleRenderType.PARTICLE_SHEET_OPAQUE
                        && type != ParticleRenderType.PARTICLE_SHEET_TRANSLUCENT) {
                    // Custom emitters can issue their own GL calls, outside VertexConsumer.
                    if (MissedCaptureTracker.hooksEnabled) {
                        MissedCaptureTracker.note(UNREGISTERED_FEATURE, type, entry.getValue().size());
                    }
                    continue;
                }
                int blend = type == ParticleRenderType.PARTICLE_SHEET_TRANSLUCENT || terrain ? BLEND_ALPHA : BLEND_MASKED;
                VertexSink sink = createSink(terrain ? TextureAtlas.LOCATION_BLOCKS : TextureAtlas.LOCATION_PARTICLES,
                        blend, QUADS);
                if (sink == discard) continue;
                for (var particle : entry.getValue()) {
                    if (remaining < QUADS) break;
                    if (context.frustum().isVisible(particle.getBoundingBox().inflate(1.0))) {
                        particle.render(sink, camera, tick);
                    }
                }
            }
        });
    }

    @Override
    public VertexConsumer getBuffer(RenderType type) {
        if (type.isOutline() || (remaining == 0 && remainingFoil == 0)) return discard;
        int topology = switch (type.mode()) {
            case TRIANGLES -> 3;
            case QUADS -> QUADS;
            case TRIANGLE_STRIP -> 5;
            case TRIANGLE_FAN -> 6;
            case LINES, DEBUG_LINES -> LINES;
            case LINE_STRIP, DEBUG_LINE_STRIP -> LINE_STRIP;
        };
        if (topology == LINES || topology == LINE_STRIP) {
            if (remaining < QUADS || draws.size() >= MAX_DYNAMIC_INSTANCES) return discard;
            var out = new VertexSink(DYNAMIC_WHITE, BLEND_MASKED, QUADS);
            var line = new LineSink(out, topology == LINE_STRIP);
            draws.add(out);
            lineDraws.add(line);
            return line;
        }
        return topology <= QUADS && !type.name.startsWith("text_background")
                ? combined.computeIfAbsent(type, key -> layer(key, topology)) : layer(type, topology);
    }

    private VertexSink layer(RenderType type, int topology) {
        if (!(type instanceof RenderType.CompositeRenderType composite)) {
            if (MissedCaptureTracker.hooksEnabled) MissedCaptureTracker.note(MATERIAL_UNSUPPORTED, type, 1);
            return discard;
        }
        String name = type.name;
        if (name.equals("water_mask") || name.equals("dragon_rays_depth") || name.equals("entity_shadow")) {
            return discard;
        }
        String transparency = composite.state.transparencyState.name;
        if (transparency.equals("glint_transparency")) {
            if (topology != QUADS || glint == 0) return discard;
            var foil = new VertexSink(DYNAMIC_WHITE, BLEND_MASKED, QUADS, true, 0, false);
            foilDraws.add(foil);
            return foil;
        }
        var location = composite.state.textureState.cutoutTexture().orElse(null);
        int shader = dynamicSpecialMaterials ? switch (name) {
            case "end_portal" -> DYNAMIC_SHADER_END_PORTAL;
            case "end_gateway" -> DYNAMIC_SHADER_END_GATEWAY;
            case "lightning", "energy_swirl", "dragon_rays" -> DYNAMIC_SHADER_ADDITIVE;
            case "beacon_beam" -> DYNAMIC_SHADER_UNLIT;
            default -> DYNAMIC_SHADER_STANDARD;
        } : DYNAMIC_SHADER_STANDARD;
        boolean portal = shader == DYNAMIC_SHADER_END_PORTAL || shader == DYNAMIC_SHADER_END_GATEWAY;
        boolean alpha = !transparency.equals("no_transparency") && (skin == null || !skin.equals(location));
        int blend = (alpha ? BLEND_ALPHA : BLEND_MASKED) | (blockEmission << DYNAMIC_EMISSION_SHIFT);
        float offset = 0;
        if (portal) {
            location = TheEndPortalRenderer.END_SKY_LOCATION;
            blend = BLEND_MASKED | DYNAMIC_NO_SHADOW;
        } else if (shader == DYNAMIC_SHADER_ADDITIVE) {
            blend = BLEND_ALPHA | DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
        } else if (shader == DYNAMIC_SHADER_UNLIT) {
            blend = DYNAMIC_NO_SHADOW | (alpha ? BLEND_ALPHA | (1 << DYNAMIC_SORT_LAYER_SHIFT) : BLEND_MASKED);
        } else if (submergedItem && alpha && (name.equals("item_entity_translucent_cull")
                || name.equals("entity_translucent_cull"))) {
            shader = DYNAMIC_SHADER_SUBMERGED_ITEM;
            blend = (blend & ~BLEND_ALPHA) | DYNAMIC_NO_SHADOW;
        } else if (dynamicRenderStates) {
            if (name.startsWith("text_background")) {
                blend |= BLEND_ALPHA | DYNAMIC_NO_SHADOW;
            } else if (name.startsWith("text") && name.endsWith("see_through")) {
                blend |= BLEND_ALPHA | DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
                offset = TEXT_SEE_THROUGH_OFFSET;
            } else if (name.startsWith("text")) {
                blend = (blend & ~BLEND_ALPHA) | DYNAMIC_NO_SHADOW | DYNAMIC_TEXT_SURFACE;
                offset = name.endsWith("polygon_offset") ? TEXT_POLYGON_OFFSET : TEXT_BASE_OFFSET;
            } else if (name.equals("eyes") || name.equals("entity_translucent_emissive")) {
                blend = BLEND_ALPHA | DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT)
                        | (DYNAMIC_EMISSION_FULLBRIGHT << DYNAMIC_EMISSION_SHIFT);
                offset = EYES_OVERLAY_OFFSET;
            } else if (name.equals("entity_decal")) {
                offset = DECAL_EQUAL_OFFSET;
                blend |= DYNAMIC_NO_SHADOW;
            } else if (name.endsWith("_z_offset")) {
                offset = LAYERING_Z_OFFSET;
            }
        }
        return createSink(location, portal ? TheEndPortalRenderer.END_PORTAL_LOCATION : null,
                shader, blend, topology, offset, !portal, null);
    }
}
