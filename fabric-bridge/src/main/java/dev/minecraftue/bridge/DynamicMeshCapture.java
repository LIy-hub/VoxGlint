package dev.minecraftue.bridge;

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
import net.minecraft.client.renderer.feature.NameTagFeatureRenderer;
import net.minecraft.client.renderer.feature.QuadParticleFeatureRenderer;
import net.minecraft.client.renderer.feature.TextFeatureRenderer;
import net.minecraft.client.renderer.feature.phase.FeatureRenderPhase;
import net.minecraft.client.renderer.feature.submit.SubmitNode;
import net.minecraft.client.renderer.rendertype.LayeringTransform;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.rendertype.TextureTransform;
import net.minecraft.client.renderer.texture.OverlayTexture;
import net.minecraft.resources.Identifier;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4f;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

import static dev.minecraftue.bridge.BridgeWire.*;

/** Runs the vanilla feature builders with a CPU vertex consumer in place of the GPU staging buffer. */
public final class DynamicMeshCapture implements FeatureRenderPhase.Output {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final ThreadLocal<DynamicMeshCapture> ACTIVE = new ThreadLocal<>();
    private static final float MAX_LOCAL_POSITION = 128.0f;
    private static final float MAX_UV = 1024.0f;
    private static final int QUADS = 4;
    private static final int LINES = 7;
    private static final int LINE_STRIP = 8;
    private static final int NORMAL_OFFSET = 24;
    private static final int EFFECTS_OFFSET = 28;
    // Physical normal offsets in Minecraft blocks (1 block = 100 cm) replicating vanilla depth bias and layering.
    private static final float TEXT_BASE_OFFSET = 0.0005f;
    private static final float TEXT_POLYGON_OFFSET = 0.0020f;
    private static final float TEXT_SEE_THROUGH_OFFSET = 0.0015f;
    private static final float DECAL_EQUAL_OFFSET = 0.0016f;
    private static final float LAYERING_Z_OFFSET = 0.0008f;
    private static final float LAYERING_FORWARD_OFFSET = 0.0015f;
    private static final float BANNER_PATTERN_OFFSET = 0.0008f;
    private static final float EYES_OVERLAY_OFFSET = 0.0008f;
    private static final float COPLANAR_STEP = 0.0006f;
    private static final int MAX_COPLANAR_STACK = 8;
    private final FeatureRendererMap features = new FeatureRendererMap();
    private final Map<RenderType, VertexSink> combined = new IdentityHashMap<>();
    private final Map<SingleQuadParticle.Layer, VertexSink> particleLayers = new LinkedHashMap<>();
    private final Map<Long, Integer> coplanarStacks = new HashMap<>();
    private final Set<Object> warnedParticlePipelines = new HashSet<>();
    private final List<VertexSink> draws = new ArrayList<>();
    private final List<VertexSink> foilDraws = new ArrayList<>();
    private final List<LineSink> lineDraws = new ArrayList<>();
    private final VertexSink discard = new VertexSink(-1, BLEND_MASKED, 0);
    private final DynamicTextureStream textures;
    private Minecraft minecraft;
    private FeatureFrameContext context;
    private RenderType depthWritingSkin;
    private boolean particleCapture;
    private boolean dynamicRenderStates;
    private boolean dynamicSpecialMaterials;
    private int blockEmission;
    private int remaining;
    private int remainingFoil;
    private Vec3 eyeInSpace = Vec3.ZERO;

    void setDynamicRenderStates(boolean enabled) {
        dynamicRenderStates = enabled;
    }

    void setDynamicSpecialMaterials(boolean enabled) {
        dynamicSpecialMaterials = enabled;
    }

    DynamicMeshCapture(DynamicTextureStream textures) {
        this.textures = textures;
        features.put(ModelFeatureRenderer.TYPE, new ModelFeatureRenderer());
        features.put(ItemFeatureRenderer.TYPE, new ItemFeatureRenderer());
        features.put(BlockModelFeatureRenderer.TYPE, new BlockModelFeatureRenderer());
        features.put(MovingBlockFeatureRenderer.TYPE, new MovingBlockFeatureRenderer());
        features.put(CustomFeatureRenderer.TYPE, new CustomFeatureRenderer());
        features.put(FlameFeatureRenderer.TYPE, new FlameFeatureRenderer());
        features.put(LeashFeatureRenderer.TYPE, new LeashFeatureRenderer());
        features.put(TextFeatureRenderer.TYPE, new TextFeatureRenderer());
        features.put(NameTagFeatureRenderer.TYPE, new NameTagFeatureRenderer());
    }

    List<DynamicGeometry> capture(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits, int budget,
                                  RenderType depthWritingSkin) {
        return capture(client, frame, submits, budget, depthWritingSkin, Vec3.ZERO);
    }

    List<DynamicGeometry> capture(Minecraft client, FeatureFrameContext frame, SubmitNodeStorage submits, int budget,
                                  RenderType depthWritingSkin, Vec3 eye) {
        return capture(client, frame, submits, budget, depthWritingSkin, false, eye);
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
            for (var ordered : submits.getSubmitsPerOrder().values()) {
                ordered.solid.sortInto(this);
                ordered.afterTerrain.sortInto(this);
                ordered.translucentBlocksAndItems.sortInto(this);
                ordered.translucentModels.sortInto(this);
                ordered.translucentCustomGeometry.sortInto(this);
                ordered.texts.sortInto(this);
                ordered.nameTags.sortInto(this);
                if (particleCapture) {
                    ordered.seeThroughNameTags.sortInto(this);
                    ordered.alwaysOnTop.sortInto(this);
                }
            }
            for (LineSink line : lineDraws) {
                line.flush();
            }
            Set<Long> foilQuads = foilDraws.isEmpty() ? Set.of() : new HashSet<>();
            for (VertexSink foil : foilDraws) {
                foil.collectFoil(foilQuads);
            }
            List<DynamicGeometry> result = new ArrayList<>(draws.size());
            int glint = (int) Math.round(Math.clamp(context.options().glintStrength, 0.0, 1.0) * 255.0);
            for (VertexSink draw : draws) {
                draw.finish(result, foilQuads, glint);
            }
            return result;
        } finally {
            ACTIVE.remove();
            combined.clear();
            particleLayers.clear();
            coplanarStacks.clear();
            draws.clear();
            foilDraws.clear();
            lineDraws.clear();
            eyeInSpace = Vec3.ZERO;
            minecraft = null;
            context = null;
            this.depthWritingSkin = null;
            this.particleCapture = false;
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
            return;
        }
        if (particleCapture && type == QuadParticleFeatureRenderer.TYPE) {
            for (SubmitNode submit : submits) {
                captureParticleLayers((QuadParticleFeatureRenderer.Submit) submit);
            }
        } else if (features.get(type) instanceof FeatureBuilder builder) {
            builder.minecraftUe$buildDynamicGeometry(context, List.copyOf(submits));
        } else if (particleCapture) {
            warnParticle(type, "No vertex capture for Minecraft particle feature {}");
        }
    }

    private void captureParticleLayers(QuadParticleFeatureRenderer.Submit submit) {
        for (var layer : submit.particles().layers()) {
            if (remaining == 0 || layer.translucent() != submit.translucent()) {
                continue;
            }
            VertexSink sink = particleLayers.computeIfAbsent(layer, key -> {
                var pipeline = key.pipeline();
                if (!pipeline.getVertexShader().equals(RenderPipelines.OPAQUE_PARTICLE.getVertexShader())
                        || !pipeline.getFragmentShader().equals(RenderPipelines.OPAQUE_PARTICLE.getFragmentShader())) {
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
        var target = pipeline.getColorTargetState();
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
            return discard;
        }
        if (topology == LINES || topology == LINE_STRIP) {
            if (particleCapture || remaining < QUADS || draws.size() >= MAX_DYNAMIC_INSTANCES) {
                return discard;
            }
            var out = new VertexSink(DYNAMIC_WHITE, BLEND_MASKED, QUADS);
            var line = new LineSink(out, topology == LINE_STRIP);
            draws.add(out);
            lineDraws.add(line);
            return line;
        }
        return topology <= 4
                ? combined.computeIfAbsent(type, key -> createSink(key, topology))
                : createSink(type, topology);
    }

    private VertexSink createSink(RenderType type, int topology) {
        RenderPipeline pipeline = type.pipeline();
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
        var target = pipeline.getColorTargetState();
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
            if (isWorldText(pipeline)) {
                blend = BLEND_MASKED;
                flags |= DYNAMIC_NO_SHADOW | DYNAMIC_TEXT_SURFACE;
            } else if (isSeeThroughText(pipeline)) {
                blend = BLEND_ALPHA;
                flags |= DYNAMIC_NO_SHADOW | (1 << DYNAMIC_SORT_LAYER_SHIFT);
            } else if (isTextBackground(pipeline)) {
                blend = BLEND_ALPHA;
                flags |= DYNAMIC_NO_SHADOW;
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
            Set<Long> foilQuads = foilDraws.isEmpty() ? Set.of() : new HashSet<>();
            for (VertexSink foil : foilDraws) {
                foil.collectFoil(foilQuads);
            }
            List<DynamicGeometry> result = new ArrayList<>(draws.size());
            for (VertexSink draw : draws) {
                draw.finish(result, foilQuads, glint);
            }
            return result;
        } finally {
            coplanarStacks.clear();
            draws.clear();
            foilDraws.clear();
            lineDraws.clear();
            blockEmission = 0;
        }
    }

    private VertexSink createSink(Identifier location, int blend, int topology) {
        return createSink(location, null, DYNAMIC_SHADER_STANDARD, blend, topology, 0.0f, false, null);
    }

    private VertexSink createSink(Identifier location, int blend, int topology, float surfaceOffset, boolean trackCoplanar) {
        return createSink(location, null, DYNAMIC_SHADER_STANDARD, blend, topology, surfaceOffset, trackCoplanar, null);
    }

    private VertexSink createSink(Identifier location, Identifier secondaryLocation, int shaderKind, int blend,
                                  int topology, float surfaceOffset, boolean trackCoplanar, Matrix4f uvMatrix) {
        if (remaining == 0 || draws.size() >= MAX_DYNAMIC_INSTANCES) {
            return discard;
        }
        int texture = textures.use(minecraft, location);
        int secondaryTexture = secondaryLocation == null ? DYNAMIC_WHITE : textures.use(minecraft, secondaryLocation);
        if (texture < 0 || secondaryTexture < 0) {
            return discard;
        }
        var sink = new VertexSink(texture, secondaryTexture, shaderKind, blend, topology, false,
                surfaceOffset, trackCoplanar, uvMatrix);
        draws.add(sink);
        return sink;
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

    static boolean isTextBackground(RenderPipeline pipeline) {
        return pipeline == RenderPipelines.TEXT_BACKGROUND
                || pipeline == RenderPipelines.TEXT_BACKGROUND_SEE_THROUGH;
    }

    static float surfaceOffset(RenderPipeline pipeline, LayeringTransform layering) {
        if (isPolygonOffsetText(pipeline)) {
            return TEXT_POLYGON_OFFSET;
        }
        if (isSeeThroughText(pipeline)) {
            return TEXT_SEE_THROUGH_OFFSET;
        }
        if (isWorldText(pipeline)) {
            return TEXT_BASE_OFFSET;
        }
        if (isTextBackground(pipeline)) {
            return 0.0f;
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

    private record LineVertex(Vec3 position, int color, float width) {}

    private final class LineSink implements VertexConsumer {
        private final VertexSink out;
        private final boolean strip;
        private LineVertex previous;
        private Vec3 position;
        private int color;
        private float width;

        LineSink(VertexSink out, boolean strip) {
            this.out = out;
            this.strip = strip;
        }

        @Override
        public VertexConsumer addVertex(float x, float y, float z) {
            flush();
            position = new Vec3(x, y, z);
            color = -1;
            width = 1.0f;
            return this;
        }

        @Override
        public VertexConsumer setColor(int r, int g, int b, int a) {
            return setColor((a << 24) | (r << 16) | (g << 8) | b);
        }

        @Override public VertexConsumer setColor(int argb) { color = argb; return this; }
        @Override public VertexConsumer setUv(float u, float v) { return this; }
        @Override public VertexConsumer setUv1(int u, int v) { return this; }
        @Override public VertexConsumer setUv2(int u, int v) { return this; }
        @Override public VertexConsumer setNormal(float x, float y, float z) { return this; }
        @Override public VertexConsumer setLineWidth(float pixels) { width = pixels; return this; }

        void flush() {
            if (position == null) {
                return;
            }
            var next = new LineVertex(position, color, width);
            position = null;
            if (previous != null) {
                emit(previous, next);
                previous = strip ? next : null;
            } else {
                previous = next;
            }
        }

        private void emit(LineVertex a, LineVertex b) {
            Vec3 direction = b.position.subtract(a.position);
            if (remaining < QUADS || out.count + (out.open ? 1 : 0) + QUADS > out.limit ||
                    !(direction.lengthSqr() >= 1.0e-8) || !validLinePoint(a.position) || !validLinePoint(b.position)) {
                return;
            }
            Vec3 facing = eyeInSpace.subtract(a.position.lerp(b.position, 0.5));
            Vec3 side = direction.cross(facing).normalize();
            if (side.lengthSqr() < 0.5) {
                Vec3 up = Math.abs(direction.normalize().y) < 0.95 ? new Vec3(0, 1, 0) : new Vec3(1, 0, 0);
                side = direction.cross(up).normalize();
            }
            Vec3 normal = side.cross(direction).normalize();
            Vec3 da = side.scale(halfWidth(a.width));
            Vec3 db = side.scale(halfWidth(b.width));
            lineVertex(a, da, normal);
            lineVertex(a, da.reverse(), normal);
            lineVertex(b, db.reverse(), normal);
            lineVertex(b, db, normal);
        }

        private void lineVertex(LineVertex v, Vec3 offset, Vec3 normal) {
            Vec3 p = v.position.add(offset);
            out.addVertex((float) p.x, (float) p.y, (float) p.z).setColor(v.color)
                    .setNormal((float) normal.x, (float) normal.y, (float) normal.z);
        }

        private static boolean validLinePoint(Vec3 p) {
            double limit = MAX_LOCAL_POSITION - 0.05;
            return Math.abs(p.x) <= limit && Math.abs(p.y) <= limit && Math.abs(p.z) <= limit;
        }

        private static double halfWidth(float width) {
            return 0.005 * (Float.isFinite(width) ? Math.clamp(width, 0.75f, 4.0f) : 1.0f);
        }
    }

    private final class VertexSink implements VertexConsumer {
        private final int texture;
        private final int secondaryTexture;
        private final int shaderKind;
        private final int blend;
        private final int topology;
        private final int limit;
        private final boolean foil;
        private final float surfaceOffset;
        private final boolean trackCoplanar;
        private final Matrix4f uvMatrix;
        private ByteBuffer bytes;
        private byte[] coplanarLayer;
        private boolean open;
        private boolean invalid;
        private boolean invalidPrimitive;
        private boolean primitiveHasNormal;
        private int count;
        private float x, y, z, u, v;
        private int color, light, overlay;
        private byte nx, ny, nz;

        VertexSink(int texture, int blend, int topology) {
            this(texture, DYNAMIC_WHITE, DYNAMIC_SHADER_STANDARD, blend, topology, false, 0.0f, false, null);
        }

        VertexSink(int texture, int blend, int topology, boolean foil, float surfaceOffset, boolean trackCoplanar) {
            this(texture, DYNAMIC_WHITE, DYNAMIC_SHADER_STANDARD, blend, topology, foil, surfaceOffset, trackCoplanar, null);
        }

        VertexSink(int texture, int secondaryTexture, int shaderKind, int blend, int topology, boolean foil,
                   float surfaceOffset, boolean trackCoplanar, Matrix4f uvMatrix) {
            this.texture = texture;
            this.secondaryTexture = secondaryTexture;
            this.shaderKind = shaderKind;
            this.blend = blend;
            this.topology = topology;
            this.foil = foil;
            this.surfaceOffset = surfaceOffset;
            this.trackCoplanar = trackCoplanar && !particleCapture && !foil && topology == QUADS;
            this.uvMatrix = uvMatrix;
            limit = particleCapture && topology <= 4 ? MAX_PARTICLE_VERTICES : MAX_DYNAMIC_PART_VERTICES;
            bytes = texture < 0 ? null : ByteBuffer.allocate(16 * DYNAMIC_VERTEX_BYTES);
            coplanarLayer = this.trackCoplanar ? new byte[16] : null;
        }

        @Override
        public VertexConsumer addVertex(float x, float y, float z) {
            flushVertex();
            if (bytes != null && (foil ? remainingFoil : remaining) > 0 && count < limit) {
                if (foil) {
                    remainingFoil--;
                } else {
                    remaining--;
                }
                if ((topology == QUADS || topology == 3) && count % topology == 0) {
                    primitiveHasNormal = false;
                }
                open = true;
                this.x = x;
                this.y = y;
                this.z = z;
                u = v = 0;
                color = -1;
                light = 0xff;
                overlay = OverlayTexture.WHITE_OVERLAY_V << 4;
                nx = nz = 0;
                ny = 127;
            }
            return this;
        }

        @Override
        public VertexConsumer setColor(int r, int g, int b, int a) {
            return setColor((a << 24) | (r << 16) | (g << 8) | b);
        }

        @Override
        public VertexConsumer setColor(int argb) {
            color = argb;
            return this;
        }

        @Override
        public VertexConsumer setUv(float u, float v) {
            this.u = u;
            this.v = v;
            return this;
        }

        @Override
        public VertexConsumer setUv2(int block, int sky) {
            light = (Math.clamp(sky >> 4, 0, 15) << 4) | Math.clamp(block >> 4, 0, 15);
            return this;
        }

        @Override
        public VertexConsumer setNormal(float x, float y, float z) {
            primitiveHasNormal = true;
            nx = packNormal(x);
            ny = packNormal(y);
            nz = packNormal(z);
            return this;
        }

        @Override
        public VertexConsumer setUv1(int u, int v) {
            overlay = Math.clamp(u, 0, 15) | (Math.clamp(v, 0, 15) << 4);
            return this;
        }

        @Override
        public VertexConsumer setLineWidth(float width) {
            return this;
        }

        private void flushVertex() {
            if (!open) {
                return;
            }
            open = false;
            float outU = u;
            float outV = v;
            if (uvMatrix != null) {
                outU = uvMatrix.m00() * u + uvMatrix.m10() * v + uvMatrix.m30();
                outV = uvMatrix.m01() * u + uvMatrix.m11() * v + uvMatrix.m31();
            }
            float maxPosition = particleCapture ? MAX_PARTICLE_LOCAL_POSITION : MAX_LOCAL_POSITION;
            if (!(Math.abs(x) <= maxPosition && Math.abs(y) <= maxPosition && Math.abs(z) <= maxPosition
                    && (foil || (Math.abs(outU) <= MAX_UV && Math.abs(outV) <= MAX_UV)))) {
                if ((particleCapture || foil) && topology <= 4) {
                    invalidPrimitive = true;
                } else {
                    invalid = true;
                }
            }
            if (!invalid) {
                if (!bytes.hasRemaining()) {
                    ByteBuffer grown = ByteBuffer.allocate(bytes.capacity() * 2);
                    grown.put(bytes.flip());
                    bytes = grown;
                }
                bytes.putFloat(x).putFloat(y).putFloat(z).putFloat(outU).putFloat(outV)
                        .put((byte) (color >>> 16)).put((byte) (color >>> 8)).put((byte) color).put((byte) (color >>> 24))
                        .put(nx).put(ny).put(nz).put((byte) light).put((byte) overlay).put((byte) 0);
                count++;
                if (invalidPrimitive && count % topology == 0) {
                    count -= topology;
                    bytes.position(count * DYNAMIC_VERTEX_BYTES);
                    invalidPrimitive = false;
                    primitiveHasNormal = false;
                } else if (!particleCapture && !foil && (topology == QUADS || topology == 3) && count % topology == 0) {
                    finalizePrimitive(count - topology);
                }
            }
        }

        private void finalizePrimitive(int first) {
            int o0 = first * DYNAMIC_VERTEX_BYTES;
            int o1 = (first + 1) * DYNAMIC_VERTEX_BYTES;
            int o2 = (first + 2) * DYNAMIC_VERTEX_BYTES;
            float x0 = bytes.getFloat(o0), y0 = bytes.getFloat(o0 + 4), z0 = bytes.getFloat(o0 + 8);
            float ax = bytes.getFloat(o1) - x0, ay = bytes.getFloat(o1 + 4) - y0, az = bytes.getFloat(o1 + 8) - z0;
            float bx = bytes.getFloat(o2) - x0, by = bytes.getFloat(o2 + 4) - y0, bz = bytes.getFloat(o2 + 8) - z0;
            float gnx = ay * bz - az * by;
            float gny = az * bx - ax * bz;
            float gnz = ax * by - ay * bx;
            float lenSq = gnx * gnx + gny * gny + gnz * gnz;
            if (lenSq < 1.0e-12f && topology == QUADS) {
                int o3 = (first + 3) * DYNAMIC_VERTEX_BYTES;
                float cx = bytes.getFloat(o3) - x0, cy = bytes.getFloat(o3 + 4) - y0, cz = bytes.getFloat(o3 + 8) - z0;
                gnx = by * cz - bz * cy;
                gny = bz * cx - bx * cz;
                gnz = bx * cy - by * cx;
                lenSq = gnx * gnx + gny * gny + gnz * gnz;
            }
            if (lenSq >= 1.0e-12f) {
                float inv = (float) (1.0 / Math.sqrt(lenSq));
                gnx *= inv;
                gny *= inv;
                gnz *= inv;
                if (!primitiveHasNormal) {
                    byte pnx = packNormal(gnx);
                    byte pny = packNormal(gny);
                    byte pnz = packNormal(gnz);
                    for (int i = first; i < first + topology; i++) {
                        int nOffset = i * DYNAMIC_VERTEX_BYTES + NORMAL_OFFSET;
                        bytes.put(nOffset, pnx).put(nOffset + 1, pny).put(nOffset + 2, pnz);
                    }
                }
            }
            if (trackCoplanar) {
                int quadIndex = first / QUADS;
                if (quadIndex >= coplanarLayer.length) {
                    coplanarLayer = Arrays.copyOf(coplanarLayer, coplanarLayer.length * 2);
                }
                int nOffset = o0 + NORMAL_OFFSET;
                float fnx = bytes.get(nOffset) / 127.0f;
                float fny = bytes.get(nOffset + 1) / 127.0f;
                float fnz = bytes.get(nOffset + 2) / 127.0f;
                long key = coplanarQuadKey(first, fnx, fny, fnz);
                int stack = coplanarStacks.merge(key, 1, Integer::sum) - 1;
                coplanarLayer[quadIndex] = (byte) Math.min(stack, MAX_COPLANAR_STACK);
            }
            primitiveHasNormal = false;
        }

        private long coplanarQuadKey(int first, float fnx, float fny, float fnz) {
            int[] qx = new int[QUADS];
            int[] qy = new int[QUADS];
            int[] qz = new int[QUADS];
            int start = 0;
            for (int i = 0; i < QUADS; i++) {
                int offset = (first + i) * DYNAMIC_VERTEX_BYTES;
                qx[i] = Math.round(bytes.getFloat(offset) * 10000.0f);
                qy[i] = Math.round(bytes.getFloat(offset + 4) * 10000.0f);
                qz[i] = Math.round(bytes.getFloat(offset + 8) * 10000.0f);
                if (i > 0 && (qx[i] < qx[start]
                        || (qx[i] == qx[start] && (qy[i] < qy[start]
                        || (qy[i] == qy[start] && qz[i] < qz[start]))))) {
                    start = i;
                }
            }
            long hash = 0xcbf29ce484222325L;
            for (int i = 0; i < QUADS; i++) {
                int idx = (start + i) & 3;
                hash = (hash ^ qx[idx]) * 0x100000001b3L;
                hash = (hash ^ qy[idx]) * 0x100000001b3L;
                hash = (hash ^ qz[idx]) * 0x100000001b3L;
            }
            // Distinguish opposite-facing thin sheets at the same coordinates by coarse face normal.
            hash = (hash ^ Math.round(fnx * 2.0f)) * 0x100000001b3L;
            hash = (hash ^ Math.round(fny * 2.0f)) * 0x100000001b3L;
            hash = (hash ^ Math.round(fnz * 2.0f)) * 0x100000001b3L;
            return hash;
        }

        private void applySurfaceOffsets(int usable) {
            if (particleCapture || foil || (topology != QUADS && topology != 3)) {
                return;
            }
            if (surfaceOffset == 0.0f && coplanarLayer == null) {
                return;
            }
            for (int first = 0; first + topology <= usable; first += topology) {
                int stack = coplanarLayer != null ? (coplanarLayer[first / QUADS] & 0xff) : 0;
                float shift = surfaceOffset + stack * COPLANAR_STEP;
                if (shift == 0.0f) {
                    continue;
                }
                for (int i = first; i < first + topology; i++) {
                    int offset = i * DYNAMIC_VERTEX_BYTES;
                    float vx = bytes.get(offset + NORMAL_OFFSET) / 127.0f;
                    float vy = bytes.get(offset + NORMAL_OFFSET + 1) / 127.0f;
                    float vz = bytes.get(offset + NORMAL_OFFSET + 2) / 127.0f;
                    float lenSq = vx * vx + vy * vy + vz * vz;
                    if (lenSq < 1.0e-6f) {
                        continue;
                    }
                    float scale = shift / (float) Math.sqrt(lenSq);
                    bytes.putFloat(offset, Math.clamp(bytes.getFloat(offset) + vx * scale, -MAX_LOCAL_POSITION, MAX_LOCAL_POSITION));
                    bytes.putFloat(offset + 4, Math.clamp(bytes.getFloat(offset + 4) + vy * scale, -MAX_LOCAL_POSITION, MAX_LOCAL_POSITION));
                    bytes.putFloat(offset + 8, Math.clamp(bytes.getFloat(offset + 8) + vz * scale, -MAX_LOCAL_POSITION, MAX_LOCAL_POSITION));
                }
            }
        }

        private void collectFoil(Set<Long> quads) {
            flushVertex();
            for (int first = 0; first + QUADS <= count; first += QUADS) {
                quads.add(quadPositionHash(first));
            }
        }

        private long quadPositionHash(int first) {
            long hash = 0xcbf29ce484222325L;
            for (int i = 0; i < QUADS; ++i) {
                int offset = (first + i) * DYNAMIC_VERTEX_BYTES;
                for (int axis = 0; axis < 3; ++axis) {
                    float coordinate = bytes.getFloat(offset + axis * Float.BYTES);
                    hash = (hash ^ (coordinate == 0.0f ? 0 : Float.floatToIntBits(coordinate))) * 0x100000001b3L;
                }
            }
            return hash;
        }

        private void finish(List<DynamicGeometry> result, Set<Long> foilQuads, int glint) {
            flushVertex();
            int usable = topology <= 4 ? count - count % topology : count;
            if (invalid || usable < 3) {
                return;
            }
            int partSize = topology <= 4 ? MAX_DYNAMIC_PART_VERTICES / topology * topology : MAX_DYNAMIC_PART_VERTICES;
            bytes.flip();
            if (topology == QUADS && !foilQuads.isEmpty()) {
                for (int first = 0; first < usable; first += QUADS) {
                    if (foilQuads.contains(quadPositionHash(first))) {
                        for (int i = first; i < first + QUADS; ++i) {
                            bytes.put(i * DYNAMIC_VERTEX_BYTES + EFFECTS_OFFSET + 1, (byte) glint);
                        }
                    }
                }
            }
            // Apply normal offsets after foil matching so enchanted armor/items still match raw foil coordinates.
            applySurfaceOffsets(usable);
            if (particleCapture && (blend & ~PARTICLE_NO_DEPTH_TEST) != BLEND_MASKED && topology <= 4
                    && usable > topology) {
                sortParticlePrimitives(usable);
            }
            for (int first = 0; first < usable; first += partSize) {
                int size = Math.min(partSize, usable - first);
                var part = bytes.slice(first * DYNAMIC_VERTEX_BYTES, size * DYNAMIC_VERTEX_BYTES).asReadOnlyBuffer();
                result.add(new DynamicGeometry(texture, secondaryTexture, shaderKind, blend, topology, part));
            }
        }

        private void sortParticlePrimitives(int usable) {
            int stride = topology * DYNAMIC_VERTEX_BYTES;
            long[] order = new long[usable / topology];
            for (int primitive = 0; primitive < order.length; primitive++) {
                float x = 0, y = 0, z = 0;
                for (int vertex = 0; vertex < topology; vertex++) {
                    int offset = primitive * stride + vertex * DYNAMIC_VERTEX_BYTES;
                    x += bytes.getFloat(offset);
                    y += bytes.getFloat(offset + Float.BYTES);
                    z += bytes.getFloat(offset + 2 * Float.BYTES);
                }
                // Positions are camera-relative. Sort far to near and break ties in submission order.
                int distance = Float.floatToRawIntBits(x * x + y * y + z * z);
                order[primitive] = ((long) ~distance << Integer.SIZE) | primitive;
            }
            Arrays.sort(order);
            ByteBuffer sorted = ByteBuffer.allocate(usable * DYNAMIC_VERTEX_BYTES);
            for (long primitive : order) {
                sorted.put(bytes.array(), (int) primitive * stride, stride);
            }
            bytes = sorted.flip();
        }

        private static byte packNormal(float value) {
            return (byte) Math.round(Math.clamp(value, -1.0f, 1.0f) * 127);
        }
    }
}
