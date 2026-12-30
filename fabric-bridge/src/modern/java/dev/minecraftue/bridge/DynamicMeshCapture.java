package dev.minecraftue.bridge;

import dev.minecraftue.bridge.DynamicSceneStream.CapturedObject;
import com.mojang.blaze3d.vertex.PoseStack;
import net.minecraft.client.Camera;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.client.renderer.entity.ItemEntityRenderer;
import net.minecraft.client.renderer.entity.state.AvatarRenderState;
import net.minecraft.client.renderer.entity.state.ItemEntityRenderState;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.rendertype.RenderTypes;
import net.minecraft.client.renderer.state.GameRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.state.level.ParticlesRenderState;
import net.minecraft.util.Mth;
import net.minecraft.util.RandomSource;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.item.ItemEntity;
import net.minecraft.world.level.block.entity.BlockEntity;
import java.util.function.Consumer;
import dev.minecraftue.bridge.diag.InspectProbe;
import dev.minecraftue.bridge.diag.MissedCaptureTracker;
import static dev.minecraftue.bridge.diag.MissedCaptureTracker.Reason.*;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.platform.BlendFactor;
import com.mojang.blaze3d.platform.BlendOp;
import com.mojang.blaze3d.platform.CompareOp;
import com.mojang.blaze3d.vertex.VertexConsumer;
import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.mixin.DynamicRenderSetupAccessor;
import dev.minecraftue.bridge.mixin.DynamicRenderTypeAccessor;
import dev.minecraftue.bridge.mixin.DynamicTextureBindingAccessor;
import net.minecraft.client.Minecraft;
import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.feature.BlockModelFeatureRenderer;
import net.minecraft.client.renderer.feature.CustomFeatureRenderer;
import net.minecraft.client.renderer.feature.FeatureFrameContext;
import net.minecraft.client.renderer.feature.FeatureRendererMap;
import net.minecraft.client.renderer.feature.FeatureRendererType;
import net.minecraft.client.renderer.feature.FlameFeatureRenderer;
import net.minecraft.client.renderer.feature.ItemFeatureRenderer;
import net.minecraft.client.renderer.feature.LeashFeatureRenderer;
import net.minecraft.client.renderer.feature.ModelFeatureRenderer;
import net.minecraft.client.renderer.feature.MovingBlockFeatureRenderer;
import net.minecraft.client.renderer.feature.QuadParticleFeatureRenderer;
import net.minecraft.client.renderer.feature.phase.FeatureRenderPhase;
import net.minecraft.client.renderer.feature.submit.SubmitNode;
import net.minecraft.client.renderer.rendertype.LayeringTransform;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.rendertype.TextureTransform;
import net.minecraft.resources.Identifier;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4f;
import org.slf4j.Logger;

import java.util.Collection;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

import static dev.minecraftue.bridge.BridgeWire.*;

/** Runs the vanilla feature builders with a CPU vertex consumer in place of the GPU staging buffer. */
public final class DynamicMeshCapture extends DynamicVertices implements FeatureRenderPhase.Output {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final ThreadLocal<DynamicMeshCapture> ACTIVE = new ThreadLocal<>();
    private final McMesh mesh = new McMesh();
    private final FeatureRendererMap features = new FeatureRendererMap();
    private final Map<RenderType, VertexSink> combined = new IdentityHashMap<>();
    private final Map<SingleQuadParticle.Layer, VertexSink> particleLayers = new LinkedHashMap<>();
    private final Set<Object> warnedParticlePipelines = new HashSet<>();
    private FeatureFrameContext context;
    private RenderType depthWritingSkin;

    private final ParticlesRenderState particleState = new ParticlesRenderState();
    private final RandomSource itemRandom = RandomSource.create(0);

    record Context(FeatureFrameContext frame, Frustum frustum) {}

    Context prepare(Minecraft client, Camera camera, GameRenderState renderState) {
        var entities = client.getEntityRenderDispatcher();
        entities.prepare(camera, client.crosshairPickEntity);
        var context = new FeatureFrameContext(renderState.optionsRenderState, client.font,
                client.getModelManager().getBlockStateModelSet(), client.getBlockColors(), client.getTextureManager(),
                client.getAtlasManager(), null, null);
        return new Context(context, camera.getCullFrustum());
    }

    void prepareBlocks(Minecraft client, Camera camera, Vec3 eye) {
        client.getBlockEntityRenderDispatcher().prepare(eye);
    }

    List<DynamicGeometry> particles(Minecraft client, Camera camera, CameraRenderState cameraState,
                                    McFrameTime delta, Context context, int budget) {
        try {
            Frustum frustum = new Frustum(camera.getCullFrustum()).offset(-3.0f);
            ParticleLighting.begin();
            try {
                client.particleEngine.extract(particleState, frustum, camera, delta.world());
            } finally {
                ParticleLighting.end();
            }
            if (!particleState.particles.isEmpty()) {
                var submits = new SubmitNodeStorage();
                particleState.submit(submits, cameraState);
                // Minecraft's particle vertices are relative to the very camera used for extraction.
                return captureParticles(client, context.frame(), submits, budget);
            }
            return List.of();
        } finally {
            particleState.reset();
        }
    }

    List<DynamicGeometry> hands(Minecraft client, Camera camera, McFrameTime delta, Context context, int budget,
                               Consumer<PoseStack> handEffects, boolean handsVisible, boolean itemActivationActive) {
        var submits = new SubmitNodeStorage();
        RenderType skin = null;
        if (handsVisible) {
            float partial = delta.camera();
            var pose = new PoseStack();
            handEffects.accept(pose);
            McScene.submitHands(client, partial, pose, submits);
            skin = RenderTypes.entityTranslucent(client.player.getSkin().body().texturePath());
        }
        if (itemActivationActive) {
            float gamePartial = delta.world();
            McScene.submitActivation(client.gameRenderer, gamePartial, submits);
        }
        return capture(client, context.frame(), submits, budget, skin);
    }

    CapturedObject entity(Minecraft client, CameraRenderState cameraState, Context context, Entity entity,
                          float partial, int budget, boolean local, boolean forceAuthoritative,
                          boolean submergedItem, CapturedObject reusableItem) {
        var entities = client.getEntityRenderDispatcher();
        var state = entities.extractEntity(entity, partial);
        Vec3 position = local ? Vec3.ZERO : new Vec3(state.x, state.y, state.z);
        float yaw = 0;
        ItemEntityRenderState rigidItem = null;
        RenderType skin = null;
        if (state instanceof AvatarRenderState avatar) {
            skin = RenderTypes.entityTranslucent(avatar.skin.body().texturePath());
            if (local && !forceAuthoritative && !entity.isPassenger() && !client.player.isSleeping() && !avatar.isUpsideDown) {
                // The local camera sees the latest look input before the player's head/body tick runs.
                float viewYaw = client.player.getViewYRot(partial);
                float headYaw = Mth.wrapDegrees(viewYaw - avatar.bodyRot);
                avatar.yRot = Math.clamp(headYaw, -50.0f, 50.0f);
                avatar.bodyRot = viewYaw - avatar.yRot;
            }
        }
        if (state instanceof ItemEntityRenderState item && !item.item.isEmpty()
                && state.nameTag == null && state.passengerOffset == null && !state.displayFireAnimation
                && entities.getRenderer(entity).getClass() == ItemEntityRenderer.class) {
            // Factor vanilla bob/spin out of the vertices so equal drops can share a mesh.
            double minY = item.item.getModelBoundingBox().minY;
            float bob = Mth.sin(item.ageInTicks / 10.0f + item.bobOffset) * 0.1f + 0.1f;
            position = position.add(0, bob + 0.0625f - (float) minY, 0);
            yaw = ItemEntity.getSpin(item.ageInTicks, item.bobOffset);
            if (reusableItem != null) {
                return new CapturedObject(reusableItem.parts(), position, yaw, true, true);
            }
            rigidItem = item;
        }
        var pose = new PoseStack();
        var submits = new SubmitNodeStorage();
        if (rigidItem != null) {
            ItemEntityRenderer.submitMultipleFromCount(pose, submits, rigidItem.lightCoords, rigidItem, itemRandom);
        } else {
            entities.submit(state, cameraState, 0, 0, 0, pose, submits);
        }
        Vec3 eyeInSpace = local ? Vec3.ZERO : cameraState.pos.subtract(position);
        return new CapturedObject(captureEntity(client, context.frame(), submits, budget, skin, eyeInSpace, submergedItem),
                position, yaw, rigidItem != null, true);
    }

    List<DynamicGeometry> block(Minecraft client, CameraRenderState cameraState, McFrameTime delta, Context context,
                                BlockEntity block, int budget, int emission) {
        var blocks = client.getBlockEntityRenderDispatcher();
        var renderer = blocks.getRenderer(block);
        if (renderer == null) {
            return null;
        }
        var state = blocks.tryExtractRenderState(block, delta.world(), null,
                renderer.shouldRenderOffScreen());
        if (state != null) {
            var submits = new SubmitNodeStorage();
            blocks.submit(state, new PoseStack(), submits, cameraState);
            return captureBlock(client, context.frame(), submits, budget, emission);
        }
        return null;
    }

    DynamicMeshCapture(DynamicTextureStream textures) {
        super(textures);
        features.put(ModelFeatureRenderer.TYPE, new ModelFeatureRenderer());
        features.put(ItemFeatureRenderer.TYPE, new ItemFeatureRenderer());
        features.put(BlockModelFeatureRenderer.TYPE, new BlockModelFeatureRenderer());
        features.put(MovingBlockFeatureRenderer.TYPE, new MovingBlockFeatureRenderer());
        features.put(CustomFeatureRenderer.TYPE, new CustomFeatureRenderer());
        features.put(FlameFeatureRenderer.TYPE, new FlameFeatureRenderer());
        features.put(LeashFeatureRenderer.TYPE, new LeashFeatureRenderer());
        McMesh.registerText(features);
    }

    List<DynamicGeometry> capture(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits, int budget,
                                  RenderType depthWritingSkin) {
        return capture(client, frame, submits, budget, depthWritingSkin, Vec3.ZERO);
    }

    List<DynamicGeometry> capture(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits, int budget,
                                  RenderType depthWritingSkin, Vec3 eye) {
        return capture(client, frame, submits, budget, depthWritingSkin, false, eye);
    }

    List<DynamicGeometry> captureEntity(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits, int budget,
                                        RenderType depthWritingSkin, Vec3 eye, boolean submergedItem) {
        this.submergedItem = submergedItem;
        try {
            return capture(client, frame, submits, budget, depthWritingSkin, eye);
        } finally {
            this.submergedItem = false;
        }
    }

    List<DynamicGeometry> captureParticles(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits,
                                            int budget) {
        return capture(client, frame, submits, budget, null, true, Vec3.ZERO);
    }

    List<DynamicGeometry> captureBlock(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits,
                                       int budget, int emission) {
        blockEmission = emission;
        try {
            return capture(client, frame, submits, budget, null);
        } finally {
            blockEmission = 0;
        }
    }

    private List<DynamicGeometry> capture(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits,
                                           int budget, RenderType depthWritingSkin, boolean particleCapture, Vec3 eye) {
        minecraft = client;
        context = frame;
        remaining = budget;
        remainingFoil = budget;
        eyeInSpace = eye;
        this.depthWritingSkin = depthWritingSkin;
        this.particleCapture = particleCapture;
        ACTIVE.set(this);
        try {
            McMesh.sort(submits, this, particleCapture);
            return finishGeometry((int) Math.round(Math.clamp(context.options().glintStrength, 0.0, 1.0) * 255.0));
        } finally {
            ACTIVE.remove();
            combined.clear();
            particleLayers.clear();
            clearGeometry();
            context = null;
            this.depthWritingSkin = null;
        }
    }

    @Override
    public void accept(SubmitNode submit, boolean translucent) {
        build(submit.featureType(), List.of(submit));
    }

    @Override
    public <S extends SubmitNode> void acceptFeatureGroup(FeatureRendererType<S> type, Collection<S> submits,
                                                           boolean translucent) {
        build(type, submits);
    }

    private void build(FeatureRendererType<?> type, Collection<? extends SubmitNode> submits) {
        if (remaining == 0 && (particleCapture || remainingFoil == 0)) {
            if (MissedCaptureTracker.hooksEnabled) MissedCaptureTracker.note(VERTEX_LIMIT, type, submits.size());
            return;
        }
        if (MissedCaptureTracker.hooksEnabled && InspectProbe.INSTANCE.collectingGeometry()) {
            InspectProbe.INSTANCE.event("feature", "type", String.valueOf(type), "submits", submits.size());
        }
        if (particleCapture && type == QuadParticleFeatureRenderer.TYPE) {
            for (SubmitNode submit : submits) {
                captureParticleLayers((QuadParticleFeatureRenderer.Submit) submit);
            }
        } else if (features.get(type) instanceof FeatureBuilder builder) {
            mesh.build(builder, context, type, submits);
        } else {
            if (MissedCaptureTracker.hooksEnabled) MissedCaptureTracker.note(UNREGISTERED_FEATURE, type, submits.size());
            if (particleCapture) warnParticle(type, "No vertex capture for Minecraft particle feature {}");
        }
    }

    private void captureParticleLayers(QuadParticleFeatureRenderer.Submit submit) {
        for (var layer : submit.particles().layers()) {
            if (remaining == 0 || layer.translucent() != submit.translucent()) {
                continue;
            }
            VertexSink sink = particleLayers.computeIfAbsent(layer, key -> {
                var pipeline = McPipelines.particle(key);
                if (!McMesh.sameShaders(pipeline, RenderPipelines.OPAQUE_PARTICLE)) {
                    warnParticle(pipeline.getLocation(), "Using UE particle shading for Minecraft shader pipeline {}");
                }
                return createSink(key.textureAtlasLocation(), particleBlend(pipeline), 4);
            });
            if (sink != discard) {
                submit.particles().buildLayer(layer, sink);
            }
        }
    }

    private int particleBlend(RenderPipeline pipeline) {
        var depth = pipeline.getDepthStencilState();
        int flags = depth == null || depth.depthTest() == CompareOp.ALWAYS_PASS ? PARTICLE_NO_DEPTH_TEST : 0;
        var target = McMesh.colorTarget(pipeline);
        if (target == null || target.blendFunction().isEmpty()) {
            return flags | BLEND_MASKED;
        }
        var blend = target.blendFunction().get().color();
        if (blend.op() == BlendOp.ADD) {
            if (blend.destFactor() == BlendFactor.ONE) {
                if (blend.sourceFactor() == BlendFactor.ONE) {
                    return flags | BLEND_ADD;
                }
                if (blend.sourceFactor() == BlendFactor.SRC_ALPHA) {
                    return flags | BLEND_ADD_ALPHA;
                }
            } else if (blend.destFactor() == BlendFactor.ONE_MINUS_SRC_ALPHA) {
                if (blend.sourceFactor() == BlendFactor.ONE) {
                    return flags | BLEND_PREMULTIPLIED;
                }
                if (blend.sourceFactor() == BlendFactor.SRC_ALPHA) {
                    return flags | BLEND_ALPHA;
                }
            }
        }
        warnParticle(pipeline.getLocation(), "Using alpha blending for Minecraft particle pipeline {}");
        return flags | BLEND_ALPHA;
    }

    private void warnParticle(Object key, String message) {
        if (warnedParticlePipelines.size() < 64 && warnedParticlePipelines.add(key)) {
            LOGGER.debug(message, key);
        }
    }

    public static VertexConsumer activeVertices(RenderType type) {
        DynamicMeshCapture capture = ACTIVE.get();
        return capture == null ? null : capture.getVertices(type);
    }

    private VertexConsumer getVertices(RenderType type) {
        int topology = switch (type.primitiveTopology()) {
            case TRIANGLES -> 3;
            case QUADS -> QUADS;
            case TRIANGLE_STRIP -> 5;
            case TRIANGLE_FAN -> 6;
            case LINES, DEBUG_LINES -> LINES;
            case DEBUG_LINE_STRIP -> LINE_STRIP;
            default -> 0;
        };
        if (topology == 0 || type.isOutline() || (remaining == 0 && remainingFoil == 0)) {
            if (MissedCaptureTracker.hooksEnabled && topology != 0 && !type.isOutline()) {
                MissedCaptureTracker.note(VERTEX_LIMIT, type, 1);
            }
            return discard;
        }
        if (topology == LINES || topology == LINE_STRIP) {
            if (particleCapture || remaining < QUADS || draws.size() >= MAX_DYNAMIC_INSTANCES) {
                if (MissedCaptureTracker.hooksEnabled && !particleCapture) {
                    MissedCaptureTracker.note(remaining < QUADS ? VERTEX_LIMIT : INSTANCE_LIMIT, type, 1);
                }
                return discard;
            }
            var out = new VertexSink(DYNAMIC_WHITE, BLEND_MASKED, QUADS);
            var line = new LineSink(out, topology == LINE_STRIP);
            draws.add(out);
            lineDraws.add(line);
            return line;
        }
        return topology <= 4 && !mesh.textBackground(McPipelines.pipeline(type))
                ? combined.computeIfAbsent(type, key -> createSink(key, topology))
                : createSink(type, topology);
    }

    private VertexSink createSink(RenderType type, int topology) {
        RenderPipeline pipeline = McPipelines.pipeline(type);
        if (isDepthOnlyMask(pipeline)) {
            return discard;
        }
        var setup = ((DynamicRenderTypeAccessor) type).minecraftUe$getRenderSetup();
        var setupAccess = (DynamicRenderSetupAccessor) (Object) setup;
        var textureBindings = setupAccess.minecraftUe$getTextures();
        Identifier location = bindingLocation(textureBindings.get("Sampler0"));
        if (ItemFeatureRenderer.ENCHANTED_GLINT_ITEM.equals(location) || ItemFeatureRenderer.ENCHANTED_GLINT_ARMOR.equals(location)) {
            if (particleCapture || topology != QUADS || context.options().glintStrength <= 0.0) {
                return discard;
            }
            // Foil draws have separate geometry and depth-equality state in vanilla. Match their quads to the
            // base mesh so the UE material applies the effect with the original alpha and viewmodel depth.
            var foil = new VertexSink(DYNAMIC_WHITE, BLEND_MASKED, QUADS, true, 0.0f, false);
            foilDraws.add(foil);
            return foil;
        }
        if (particleCapture) {
            return createSink(location, particleBlend(pipeline), topology, 0.0f, false);
        }
        int shaderKind = classifyDynamicShader(pipeline);
        Identifier secondaryLocation = (shaderKind == DYNAMIC_SHADER_END_PORTAL || shaderKind == DYNAMIC_SHADER_END_GATEWAY)
                ? bindingLocation(textureBindings.get("Sampler1")) : null;
        // Player skins need depth writes so that a later back face cannot cover the front of the skin.
        int blend = classifyDynamicBlend(pipeline, shaderKind, type.hasBlending(), type == depthWritingSkin);
        if (submergedItem && shaderKind == DYNAMIC_SHADER_STANDARD && (blend & BLEND_ALPHA) != 0
                && (pipeline == RenderPipelines.ITEM_TRANSLUCENT || pipeline == RenderPipelines.ENTITY_TRANSLUCENT_CULL)) {
            shaderKind = DYNAMIC_SHADER_SUBMERGED_ITEM;
            blend = (blend & ~BLEND_ALPHA) | DYNAMIC_NO_SHADOW;
        }
        float offset = surfaceOffset(pipeline, setupAccess.minecraftUe$getLayeringTransform());
        boolean trackCoplanar = pipeline != RenderPipelines.BANNER_PATTERN
                && shaderKind != DYNAMIC_SHADER_END_PORTAL
                && shaderKind != DYNAMIC_SHADER_END_GATEWAY;
        TextureTransform texTransform = setupAccess.minecraftUe$getTextureTransform();
        Matrix4f uvMatrix = texTransform != null && texTransform != TextureTransform.DEFAULT_TEXTURING
                ? texTransform.createMatrix() : null;
        return createSink(location, secondaryLocation, shaderKind, blend, topology, offset, trackCoplanar, uvMatrix);
    }

    private static Identifier bindingLocation(Object binding) {
        return binding == null ? null : ((DynamicTextureBindingAccessor) binding).minecraftUe$getTextureLocation();
    }

    static boolean isDepthOnlyMask(RenderPipeline pipeline) {
        if (pipeline == RenderPipelines.WATER_MASK) {
            return true;
        }
        var target = McMesh.colorTarget(pipeline);
        return target != null && target.writeMask() == 0;
    }

    int classifyDynamicShader(RenderPipeline pipeline) {
        if (!dynamicSpecialMaterials) {
            return DYNAMIC_SHADER_STANDARD;
        }
        if (pipeline == RenderPipelines.END_PORTAL) {
            return DYNAMIC_SHADER_END_PORTAL;
        }
        if (pipeline == RenderPipelines.END_GATEWAY) {
            return DYNAMIC_SHADER_END_GATEWAY;
        }
        if (pipeline == RenderPipelines.ENERGY_SWIRL
                || pipeline == RenderPipelines.DRAGON_RAYS
                || pipeline == RenderPipelines.LIGHTNING) {
            return DYNAMIC_SHADER_ADDITIVE;
        }
        if (pipeline == RenderPipelines.BEACON_BEAM_OPAQUE
                || pipeline == RenderPipelines.BEACON_BEAM_TRANSLUCENT) {
            return DYNAMIC_SHADER_UNLIT;
        }
        return DYNAMIC_SHADER_STANDARD;
    }

    int classifyDynamicBlend(RenderPipeline pipeline, boolean hasBlending, boolean isDepthWritingSkin) {
        return classifyDynamicBlend(pipeline, classifyDynamicShader(pipeline), hasBlending, isDepthWritingSkin);
    }

    int classifyDynamicBlend(RenderPipeline pipeline, int shaderKind, boolean hasBlending, boolean isDepthWritingSkin) {
        int blend = !isDepthWritingSkin && hasBlending ? BLEND_ALPHA : BLEND_MASKED;
        int emission = blockEmission;
        int flags = 0;
        if (shaderKind == DYNAMIC_SHADER_END_PORTAL || shaderKind == DYNAMIC_SHADER_END_GATEWAY) {
            blend = BLEND_MASKED;
            emission = 0;
            flags |= DYNAMIC_NO_SHADOW;
            return blend | flags;
        }
        if (shaderKind == DYNAMIC_SHADER_ADDITIVE) {
            blend = BLEND_ALPHA;
            emission = 0;
            flags |= DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
            return blend | flags;
        }
        if (shaderKind == DYNAMIC_SHADER_UNLIT) {
            blend = hasBlending ? BLEND_ALPHA : BLEND_MASKED;
            emission = 0;
            flags |= DYNAMIC_NO_SHADOW;
            if (hasBlending) {
                flags |= 1 << DYNAMIC_SORT_LAYER_SHIFT;
            }
            return blend | flags;
        }
        if (dynamicRenderStates) {
            if (mesh.textBackground(pipeline)) {
                blend = BLEND_ALPHA;
                flags |= DYNAMIC_NO_SHADOW;
            } else if (isWorldText(pipeline)) {
                blend = BLEND_MASKED;
                flags |= DYNAMIC_NO_SHADOW | DYNAMIC_TEXT_SURFACE;
            } else if (isSeeThroughText(pipeline)) {
                blend = BLEND_ALPHA;
                flags |= DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
            } else if (pipeline == RenderPipelines.BANNER_PATTERN) {
                blend = BLEND_ALPHA;
                flags |= DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
            } else if (pipeline == RenderPipelines.EYES || pipeline == RenderPipelines.ENTITY_TRANSLUCENT_EMISSIVE) {
                blend = BLEND_ALPHA;
                emission = DYNAMIC_EMISSION_FULLBRIGHT;
                flags |= DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
            } else if (pipeline == RenderPipelines.END_PORTAL
                    || pipeline == RenderPipelines.END_GATEWAY
                    || pipeline == RenderPipelines.ENERGY_SWIRL
                    || pipeline == RenderPipelines.DRAGON_RAYS
                    || pipeline == RenderPipelines.LIGHTNING
                    || pipeline == RenderPipelines.BEACON_BEAM_OPAQUE
                    || pipeline == RenderPipelines.BEACON_BEAM_TRANSLUCENT) {
                flags |= DYNAMIC_NO_SHADOW;
            } else {
                var depth = pipeline.getDepthStencilState();
                if (depth != null && depth.depthTest() == CompareOp.EQUAL) {
                    flags |= DYNAMIC_NO_SHADOW;
                }
            }
        }
        return blend | (emission << DYNAMIC_EMISSION_SHIFT) | flags;
    }

    void beginSyntheticCapture(int budget, int emission, boolean renderStates) {
        beginSyntheticCapture(budget, emission, renderStates, false);
    }

    void beginSyntheticCapture(int budget, int emission, boolean renderStates, boolean specialMaterials) {
        remaining = budget;
        remainingFoil = budget;
        blockEmission = emission;
        dynamicRenderStates = renderStates;
        dynamicSpecialMaterials = specialMaterials;
        particleCapture = false;
        coplanarStacks.clear();
        draws.clear();
        foilDraws.clear();
        lineDraws.clear();
    }

    VertexConsumer openSyntheticBackground() {
        return mesh.syntheticBackground(this);
    }

    VertexConsumer openSyntheticSink(RenderPipeline pipeline, LayeringTransform layering, boolean hasBlending, boolean foil) {
        return openSyntheticSink(pipeline, layering, TextureTransform.DEFAULT_TEXTURING, hasBlending, foil,
                DYNAMIC_WHITE, DYNAMIC_WHITE);
    }

    VertexConsumer openSyntheticSink(RenderPipeline pipeline, LayeringTransform layering, TextureTransform texTransform,
                                     boolean hasBlending, boolean foil, int textureId, int secondaryTextureId) {
        if (isDepthOnlyMask(pipeline)) {
            return discard;
        }
        if (foil) {
            var sink = new VertexSink(DYNAMIC_WHITE, BLEND_MASKED, QUADS, true, 0.0f, false);
            foilDraws.add(sink);
            return sink;
        }
        int shaderKind = classifyDynamicShader(pipeline);
        int secondary = (shaderKind == DYNAMIC_SHADER_END_PORTAL || shaderKind == DYNAMIC_SHADER_END_GATEWAY)
                ? secondaryTextureId : DYNAMIC_WHITE;
        int blend = classifyDynamicBlend(pipeline, shaderKind, hasBlending, false);
        float offset = surfaceOffset(pipeline, layering);
        boolean trackCoplanar = pipeline != RenderPipelines.BANNER_PATTERN
                && shaderKind != DYNAMIC_SHADER_END_PORTAL
                && shaderKind != DYNAMIC_SHADER_END_GATEWAY;
        Matrix4f uvMatrix = texTransform != null && texTransform != TextureTransform.DEFAULT_TEXTURING
                ? texTransform.createMatrix() : null;
        var sink = new VertexSink(textureId, secondary, shaderKind, blend, QUADS, false, offset, trackCoplanar, uvMatrix);
        draws.add(sink);
        return sink;
    }

    List<DynamicGeometry> finishSyntheticCapture(int glint) {
        try {
            return finishGeometry(glint);
        } finally {
            clearGeometry();
            blockEmission = 0;
        }
    }

    static boolean isWorldText(RenderPipeline pipeline) {
        return pipeline == RenderPipelines.TEXT
                || pipeline == RenderPipelines.TEXT_POLYGON_OFFSET
                || pipeline == RenderPipelines.TEXT_GRAYSCALE
                || pipeline == RenderPipelines.TEXT_GRAYSCALE_POLYGON_OFFSET;
    }

    static boolean isPolygonOffsetText(RenderPipeline pipeline) {
        return pipeline == RenderPipelines.TEXT_POLYGON_OFFSET
                || pipeline == RenderPipelines.TEXT_GRAYSCALE_POLYGON_OFFSET;
    }

    static boolean isSeeThroughText(RenderPipeline pipeline) {
        return pipeline == RenderPipelines.TEXT_SEE_THROUGH
                || pipeline == RenderPipelines.TEXT_GRAYSCALE_SEE_THROUGH;
    }

    private float surfaceOffset(RenderPipeline pipeline, LayeringTransform layering) {
        if (mesh.textBackground(pipeline)) return 0.0f;
        if (isPolygonOffsetText(pipeline)) {
            return TEXT_POLYGON_OFFSET;
        }
        if (isSeeThroughText(pipeline)) {
            return TEXT_SEE_THROUGH_OFFSET;
        }
        if (isWorldText(pipeline)) {
            return TEXT_BASE_OFFSET;
        }
        if (pipeline == RenderPipelines.BANNER_PATTERN) {
            return BANNER_PATTERN_OFFSET;
        }
        if (pipeline == RenderPipelines.EYES || pipeline == RenderPipelines.ENTITY_TRANSLUCENT_EMISSIVE) {
            return EYES_OVERLAY_OFFSET;
        }
        var depth = pipeline.getDepthStencilState();
        if (depth != null && depth.depthTest() == CompareOp.EQUAL) {
            return DECAL_EQUAL_OFFSET;
        }
        if (layering == LayeringTransform.VIEW_OFFSET_Z_LAYERING_FORWARD) {
            return LAYERING_FORWARD_OFFSET;
        }
        if (layering == LayeringTransform.VIEW_OFFSET_Z_LAYERING) {
            return LAYERING_Z_OFFSET;
        }
        if (depth != null && (depth.depthBiasConstant() > 0.0f || depth.depthBiasScaleFactor() > 0.0f)) {
            return LAYERING_Z_OFFSET;
        }
        return 0.0f;
    }

    /** Mixin interface for the vanilla feature renderer's protected buildGroup method. */
    public interface FeatureBuilder {
        void minecraftUe$buildDynamicGeometry(FeatureFrameContext context, List<? extends SubmitNode> submits);
    }
}
