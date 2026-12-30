package dev.minecraftue.bridge;

import dev.minecraftue.bridge.diag.InspectProbe;
import dev.minecraftue.bridge.diag.JsonWriter;
import dev.minecraftue.bridge.diag.MissedCaptureTracker;
import dev.minecraftue.bridge.diag.StatusSnapshot;
import static dev.minecraftue.bridge.diag.MissedCaptureTracker.Reason.*;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.logging.LogUtils;
import dev.minecraftue.api.Material;
import dev.minecraftue.api.Model;
import dev.minecraftue.api.Translator.Kind;
import dev.minecraftue.api.Visibility;
import dev.minecraftue.api.VoxGlintApi;
import dev.minecraftue.bridge.RigidPoseRecovery.Anchors;
import dev.minecraftue.bridge.translator.ApiLightStream;
import dev.minecraftue.bridge.translator.TranslatorDiagnosticsSnapshot;
import dev.minecraftue.bridge.translator.TranslatorHost;
import dev.minecraftue.bridge.RigidPoseRecovery.Pose;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.client.renderer.state.GameRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.network.chat.Component;
import net.minecraft.util.Mth;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LightningBolt;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.entity.item.ItemEntity;
import net.minecraft.world.entity.player.Player;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.entity.BeaconBlockEntity;
import net.minecraft.world.level.block.entity.SignBlockEntity;
import net.minecraft.world.level.block.entity.SignText;
import net.minecraft.world.level.block.entity.TheEndPortalBlockEntity;
import net.minecraft.world.phys.AABB;
import net.minecraft.world.phys.BlockHitResult;
import net.minecraft.world.phys.EntityHitResult;
import net.minecraft.world.phys.HitResult;
import net.minecraft.world.level.material.FogType;
import net.minecraft.world.phys.Vec3;
import org.slf4j.Logger;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.EnumMap;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.UUID;
import java.util.WeakHashMap;
import java.util.function.Consumer;

import static dev.minecraftue.bridge.BridgeWire.*;

final class DynamicSceneStream {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final double TELEPORT_RECAPTURE_DIST_SQ = 16.0;
    private static final double TRACKED_OBJECT_RANGE_SQ = 36.0 * 36.0;
    private static final int MAX_POSED_PARTS = 96;
    private static final boolean TRACE_COMPATIBILITY = Boolean.getBoolean("minecraftue.compat.trace");
    private static final int MISSED_TARGET_WARNING_FRAMES = 15;
    private final TranslatorHost translators = new TranslatorHost();
    private final ApiLightStream apiLights = new ApiLightStream();
    private final Map<Model, ByteBuffer> apiVertices = new WeakHashMap<>();
    private final DynamicAdmission admission = new DynamicAdmission();
    private final DynamicTextureStream textures = new DynamicTextureStream();
    private final HeldItemEmission heldItemEmission = new HeldItemEmission();
    private final EmissionClusters emissionClusters = new EmissionClusters(textures);
    private final DynamicMeshCapture geometry = new DynamicMeshCapture(textures);
    private boolean textureEmission;
    private boolean dynamicRenderStates;
    private boolean dynamicSpecialMaterials;
    private boolean waterBodiesSupported;
    private final Stream world = new Stream(DYNAMIC_WORLD, MAX_DYNAMIC_WORLD_VERTICES, 30);
    private final Stream hand = new Stream(DYNAMIC_HAND, MAX_DYNAMIC_HAND_VERTICES, 60);
    private final Stream localPlayer = new Stream(DYNAMIC_LOCAL_PLAYER, MAX_DYNAMIC_LOCAL_PLAYER_VERTICES, 60);
    private final Stream particles = new Stream(DYNAMIC_PARTICLES, MAX_PARTICLE_VERTICES, 60);
    private final Set<Object> loggedFailures = new HashSet<>();
    private final Map<ObjectKey, CachedCapture> worldCaptureCache = new HashMap<>();
    private long captureGeneration;
    private long worldCaptureTick;
    private long tierReuseHits;
    private long tierFullCaptures;
    private int claimAttempts;
    private int claimedObjects;
    private enum TranslatorOutcome { REPLACED, INTENTIONAL_HIDE, ATTACHED, TEXTURE_PENDING, RESOURCE_MISSING, INSTANCE_LIMIT,
        VERTEX_LIMIT, LIGHT_LIMIT, CAPABILITY_MISSING, OMITTED_ADDITIVE, OMITTED_LIGHTS, CALLBACK_EXCEPTION,
        CALLBACK_BACKOFF, OUTPUT_BUDGET, VANILLA_CAPTURED, NO_VANILLA_GEOMETRY }
    private final EnumMap<TranslatorOutcome, Long> translatorOutcomes = new EnumMap<>(TranslatorOutcome.class);
    private final Map<String, EnumMap<TranslatorOutcome, Long>> translatorOutcomesByOwner = new TreeMap<>();
    private final Set<String> warnedOptional = new HashSet<>();
    private final Set<String> warnedTargets = new HashSet<>();
    private record MissingTarget(Object source, String type, String translatorId, String cause) {}
    private MissingTarget previousMissingTarget;
    private int missedTargetFrames;

    void reset() {
        translators.resetWorld();
        apiLights.reset();
        emissionClusters.setEnabled(false);
        admission.reset();
        textures.reset();
        heldItemEmission.reset();
        world.reset();
        hand.reset();
        localPlayer.reset();
        particles.reset();
        loggedFailures.clear();
        invalidateWorldCaptureCache();
        worldCaptureTick = 0;
        tierReuseHits = 0;
        tierFullCaptures = 0;
        claimAttempts = claimedObjects = 0;
        translatorOutcomes.clear();
        translatorOutcomesByOwner.clear();
        warnedOptional.clear();
        warnedTargets.clear();
        previousMissingTarget = null;
        missedTargetFrames = 0;
    }

    private void invalidateWorldCaptureCache() {
        captureGeneration++;
        worldCaptureCache.clear();
    }

    long rigidRecoveryHits() { return world.rigidRecoveryHits; }

    long rigidRecoveryMisses() { return world.rigidRecoveryMisses; }

    long tierReuseHits() { return tierReuseHits; }

    long tierFullCaptures() { return tierFullCaptures; }

    Map<String, Object> claimStats() {
        return JsonWriter.object("objectsObserved", claimAttempts, "objectsClaimed", claimedObjects);
    }

    Map<String, Object> translatorClaims() {
        return StatusSnapshot.claims(translators);
    }

    Map<String, Object> translatorOutcomes() {
        var byOwner = new java.util.LinkedHashMap<String, Object>();
        translatorOutcomesByOwner.forEach((id, outcomes) -> byOwner.put(id, outcomesMap(outcomes)));
        return JsonWriter.object("totals", outcomesMap(translatorOutcomes), "byTranslator", byOwner);
    }

    private static Map<String, Object> outcomesMap(Map<TranslatorOutcome, Long> outcomes) {
        var snapshot = new java.util.LinkedHashMap<String, Object>();
        outcomes.forEach((outcome, count) -> snapshot.put(outcome.name(), count));
        return snapshot;
    }

    Map<String, Object> diagnostics() {
        long attempts = rigidRecoveryHits() + rigidRecoveryMisses();
        return JsonWriter.object("world", world.diagnostics(), "hands", hand.diagnostics(),
                "localPlayer", localPlayer.diagnostics(), "particles", particles.diagnostics(),
                "textureUnavailableUses", textures.unavailableUses(), "cachedWorldObjects", worldCaptureCache.size(),
                "deferredTranslatorGroups", admission.deferred(),
                "translatorOutcomes", translatorOutcomes(),
                "rigidRecoveryHits", rigidRecoveryHits(), "rigidRecoveryMisses", rigidRecoveryMisses(),
                "rigidRecoveryHitRate", attempts == 0 ? null : (double) rigidRecoveryHits() / attempts,
                "tierReuseHits", tierReuseHits(), "tierFullCaptures", tierFullCaptures());
    }

    void configure(ControlSharedMemory peer, boolean extendedAtlas) {
        textures.configure(extendedAtlas);
        boolean extended = peer.supports(ControlSharedMemory.CAP_EXTENDED_DYNAMIC_LIMITS);
        world.vertexBudget = extended ? EXTENDED_MAX_DYNAMIC_WORLD_VERTICES : MAX_DYNAMIC_WORLD_VERTICES;
        world.instanceBudget = extended ? EXTENDED_MAX_DYNAMIC_INSTANCES : MAX_DYNAMIC_INSTANCES;
        world.scaleBudget = extended ? EXTENDED_MAX_DYNAMIC_SCALE : 16;
        boolean renderStates = peer.supports(ControlSharedMemory.CAP_DYNAMIC_RENDER_STATES);
        translators.configure(new VoxGlintApi.Capabilities(peer.supports(ControlSharedMemory.CAP_API_LIGHTS),
                extended, renderStates, extendedAtlas), renderStates && peer.supports(ControlSharedMemory.CAP_DYNAMIC_SPECIAL_MATERIALS));
    }

    List<TranslatorDiagnosticsSnapshot> translatorDiagnostics() { return translators.diagnostics(); }
    boolean retryTranslator(String id) { return translators.retry(id); }

    void trackBlockAtlas(TextureAtlas blocks, int exportMipCount, int scaleShift) {
        textures.trackBlockAtlas(blocks, exportMipCount, scaleShift);
    }

    void atlasAnimated(TextureAtlas atlas) {
        textures.atlasAnimated(atlas);
    }

    static int playerView(Camera camera, LocalPlayer player) {
        if (player == null || McView.entity(camera) != player || player.isRemoved()) {
            return PLAYER_VIEW_NONE;
        }
        if (camera.isDetached() || player.isSleeping()) {
            return PLAYER_VIEW_WORLD;
        }
        return player.isSpectator() ? PLAYER_VIEW_NONE : PLAYER_VIEW_FIRST_PERSON;
    }

    void capture(LocalTransport.Connection connection, int scene, Minecraft client, ClientLevel level, Camera camera,
                 GameRenderState renderState, McFrameTime delta, Consumer<PoseStack> handEffects,
                 boolean forceAuthoritative) {
        CameraRenderState cameraState = McView.camera(renderState);
        InspectProbe inspect = InspectProbe.INSTANCE;
        if (!cameraState.initialized || cameraState.isPanoramicMode) {
            if (inspect.inFrame()) inspect.event("no-dynamic-pass", "cameraInitialized", cameraState.initialized,
                    "panoramic", cameraState.isPanoramicMode);
            return;
        }
        long now = System.nanoTime();
        BitSet protectedTextures = textures.beginCapture(connection, now);
        int playerView = playerView(camera, client.player);
        boolean playerPresent = playerView != PLAYER_VIEW_NONE;
        boolean handsVisible = playerView == PLAYER_VIEW_FIRST_PERSON && !McView.hidden(renderState)
                && client.gameMode != null;
        boolean itemActivationActive = !McView.hidden(renderState) && McScene.activating(client.gameRenderer);
        boolean handContentVisible = handsVisible || itemActivationActive;
        boolean captureHand = hand.due(connection, now, handContentVisible != hand.wasVisible || itemActivationActive);
        boolean inspectPlayer = inspect.inFrame() && inspect.matches(client.player, null);
        boolean capturePlayer = localPlayer.due(connection, now, playerPresent != localPlayer.wasVisible || inspectPlayer);
        boolean inspectWorld = inspect.wantsDynamic() && !inspectPlayer;
        long caps = connection.controlShm.peerCapabilities();
        boolean lights = (caps & ControlSharedMemory.CAP_API_LIGHTS) != 0;
        boolean renderStates = (caps & ControlSharedMemory.CAP_DYNAMIC_RENDER_STATES) != 0;
        boolean lightingChanged = emissionClusters.setEnabled(lights && renderStates
                && connection.controlShm.automaticLights(scene));
        // A downgrade still publishes the explicit API lights (or an empty list) to retire old tracks.
        boolean captureWorld = world.due(connection, now, inspectWorld || lightingChanged);
        var timing = BridgeLatencyCapture.current(connection);
        if (timing != null && !captureWorld && (inspectWorld || now - world.nextCapture >= 0)) {
            timing.event("worldQueueBusy", scene, 0, 0, 0);
        }
        if (inspect.inFrame()) inspect.event("capture-schedule", "world", captureWorld,
                "worldQueueAvailable", connection.canQueueDynamic(DYNAMIC_WORLD), "localPlayer", capturePlayer);
        boolean emission = (caps & ControlSharedMemory.CAP_TEXTURE_EMISSION) != 0;
        boolean specialMaterials = (caps & ControlSharedMemory.CAP_DYNAMIC_SPECIAL_MATERIALS) != 0;
        boolean waterBodies = (caps & ControlSharedMemory.CAP_WATER_BODIES) != 0;
        if (emission != textureEmission || renderStates != dynamicRenderStates || specialMaterials != dynamicSpecialMaterials
                || waterBodies != waterBodiesSupported) {
            invalidateWorldCaptureCache();
        }
        textureEmission = emission;
        dynamicRenderStates = renderStates;
        dynamicSpecialMaterials = specialMaterials;
        waterBodiesSupported = waterBodies;
        particles.waterParticleKinds = (caps & ControlSharedMemory.CAP_WATER_PARTICLE_KINDS) != 0;
        geometry.waterParticleKinds = particles.waterParticleKinds;
        geometry.submergedCamera = cameraState.fogType == FogType.WATER;
        geometry.setDynamicRenderStates(dynamicRenderStates);
        geometry.setDynamicSpecialMaterials(dynamicSpecialMaterials);
        boolean captureParticles = particles.due(connection, now, false);
        if (captureHand || capturePlayer || captureWorld || captureParticles) {
            var context = geometry.prepare(client, camera, renderState);
            if (captureHand) {
                hand.begin(now, null);
                if (handContentVisible) {
                    captureHands(client, camera, delta, context, handEffects, handsVisible, itemActivationActive);
                }
                hand.publish(connection, scene, cameraState.hudFov);
                hand.wasVisible = handContentVisible;
            }
            if (capturePlayer) {
                localPlayer.begin(now, null);
                if (playerPresent) {
                    if (inspectPlayer) inspect.enterTarget();
                    try {
                        var capture = captureEntity(client, cameraState, context, client.player,
                                delta.camera(), localPlayer, forceAuthoritative, false, null);
                        if (capture != null && dynamicRenderStates && !client.player.isSpectator()) {
                            try {
                                capture = heldItemEmission.apply(client, textures, capture, localPlayer.remaining);
                            } catch (RuntimeException failure) {
                                logFailure("held item emission", failure);
                            }
                        }
                        if (capture != null) {
                            int added = localPlayer.add(capture.parts, capture.position, capture.yaw, null, false, false);
                            if (inspectPlayer) inspectGeometry(inspect, capture, 1, false, added);
                        }
                    } finally {
                        if (inspectPlayer) inspect.leaveTarget();
                    }
                }
                localPlayer.publish(connection, scene, 0);
                localPlayer.wasVisible = playerPresent;
            }
            // Refresh particle samples before encoding this frame's lights. A long frame
            // may have expired the previous sample. Keep the world first on the wire.
            if (captureParticles) {
                particles.begin(now, null);
                captureParticles(client, camera, cameraState, delta, context, now);
            }
            if (captureWorld) {
                // Request zero carries only the world motion clock, never a diagnostic session.
                FrameStamp stamp = (caps & ControlSharedMemory.CAP_FRAME_TIMING) != 0
                        ? new FrameStamp(connection.timingRequest, FrameStamp.counterNow(), FrameStamp.frequencyHz()) : null;
                world.begin(now, stamp);
                world.timing = stamp != null && stamp.request() != 0 ? timing : null;
                translators.beginFrame();
                try {
                    var water = waterBodiesSupported ? new WaterBodyStream(cameraState.pos) : null;
                    var lamps = captureWorld(client, level, camera, cameraState, delta, context, scene, lights, water);
                    world.compatibilityFrame = worldCaptureTick;
                    world.publish(connection, scene, 0, lights ? encodeLights(cameraState.pos, lamps, scene, now) : null,
                            water == null ? null : water.snapshot());
                } finally {
                    translators.endFrame();
                }
            }
            if (captureParticles) particles.publish(connection, scene, 0);
        }
        world.protectTextures(connection, protectedTextures);
        hand.protectTextures(connection, protectedTextures);
        localPlayer.protectTextures(connection, protectedTextures);
        particles.protectTextures(connection, protectedTextures);
        textures.flush(client, connection, scene, now, translators::owns);
    }

    private void captureParticles(Minecraft client, Camera camera, CameraRenderState cameraState, McFrameTime delta,
                                  DynamicMeshCapture.Context context, long now) {
        try {
            var parts = geometry.particles(client, camera, cameraState, delta, context, particles.remaining);
            emissionClusters.particles(parts, cameraState.pos, now);
            if (!parts.isEmpty()) particles.add(parts, cameraState.pos, 0);
        } catch (RuntimeException failure) {
            logFailure("particles", failure);
        }
    }

    private void captureHands(Minecraft client, Camera camera, McFrameTime delta, DynamicMeshCapture.Context context,
                              Consumer<PoseStack> handEffects, boolean handsVisible, boolean itemActivationActive) {
        try {
            hand.add(geometry.hands(client, camera, delta, context, hand.remaining, handEffects,
                    handsVisible, itemActivationActive), Vec3.ZERO, 0);
        } catch (RuntimeException failure) {
            logFailure("first-person hands", failure);
        }
    }

    private record CapturedLamps(int scene, List<TranslatorHost.Lamp> dependent, List<TranslatorHost.Lamp> independent,
                                 Set<TranslatorHost.Scope> inspected, EntityEmission.Lamps emitters) {
        CapturedLamps(int scene, boolean automatic) {
            this(scene, new ArrayList<>(), new ArrayList<>(), new HashSet<>(), automatic ? new EntityEmission.Lamps() : null);
        }
    }

    private CapturedLamps captureWorld(Minecraft client, ClientLevel level, Camera camera,
                                                   CameraRenderState cameraState, McFrameTime delta,
                                                   DynamicMeshCapture.Context context, int scene, boolean lightsSupported,
                                                   WaterBodyStream water) {
        worldCaptureTick++;
        claimAttempts = claimedObjects = 0;
        InspectProbe inspect = InspectProbe.INSTANCE;
        boolean inspecting = inspect.wantsDynamic();
        var blocks = client.getBlockEntityRenderDispatcher();
        Vec3 eye = cameraState.pos;
        geometry.prepareBlocks(client, camera, eye);
        var selection = new DynamicSelection<WorldObject>();
        Frustum frustum = context.frustum();
        Entity pickedEntity = client.hitResult instanceof EntityHitResult hit ? hit.getEntity() : client.crosshairPickEntity;
        var pickedBlock = client.hitResult instanceof BlockHitResult hit && hit.getType() == HitResult.Type.BLOCK
                ? hit.getBlockPos() : null;
        CapturedLamps lamps = new CapturedLamps(scene, emissionClusters.enabled());
        boolean hasObjectCallbacks = translators.hasObjectCallbacks();
        boolean hasHooks = translators.hasActiveHooks();
        int viewDistance = client.options.getEffectiveRenderDistance();
        double radius = Math.min(DynamicSelection.WORLD_RANGE, viewDistance * 16);
        double rangeSquared = radius * radius;
        Entity.setViewScale(BridgeMath.clamp(viewDistance / 8.0, 1.0, 2.5) * client.options.entityDistanceScaling().get());
        for (Entity entity : level.entitiesForRendering()) {
            if (entity == client.player || entity.isRemoved() || entity instanceof LightningBolt) continue;
            if (water != null) {
                water.capture(entity, delta.entity(level, entity));
            }
            if (entity == McView.entity(camera) && !camera.isDetached()
                    && !(entity instanceof LivingEntity living && living.isSleeping())) continue;
            double distance = entity.distanceToSqr(eye);
            // Capture around the camera, including behind it, so a UE-local turn can reveal objects immediately.
            if (distance <= rangeSquared && entity.shouldRender(eye.x, eye.y, eye.z)) {
                boolean picked = entity == pickedEntity;
                selection.add(new WorldObject(distance, entity, null, true, picked || frustum.isVisible(entity.getBoundingBox()),
                        false, DynamicSelection.priority(distance, picked, entity instanceof Player)));
            }
        }
        int firstX = SectionPos.blockToSectionCoord(Mth.floor(eye.x - radius));
        int lastX = SectionPos.blockToSectionCoord(Mth.floor(eye.x + radius));
        int firstZ = SectionPos.blockToSectionCoord(Mth.floor(eye.z - radius));
        int lastZ = SectionPos.blockToSectionCoord(Mth.floor(eye.z + radius));
        for (int z = firstZ; z <= lastZ; z++) {
            for (int x = firstX; x <= lastX; x++) {
                var chunk = McChunks.loaded(level.getChunkSource(), x, z);
                if (chunk == null) {
                    continue;
                }
                for (BlockEntity block : chunk.getBlockEntities().values()) {
                    double distance = block.getBlockPos().distToCenterSqr(eye.x, eye.y, eye.z);
                    if (distance > rangeSquared || block.isRemoved()) continue;
                    boolean vanilla = !(block instanceof BeaconBlockEntity)
                            && !(block instanceof SignBlockEntity sign && isEmptySign(sign, client.isTextFilteringEnabled()))
                            && blocks.getRenderer(block) != null;
                    boolean explicit = !vanilla && hasObjectCallbacks && translators.hasClaim(Kind.BLOCK_ENTITY,
                            BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(block.getType()).toString());
                    if (vanilla || explicit || hasHooks) {
                        boolean picked = block.getBlockPos().equals(pickedBlock);
                        selection.add(new WorldObject(distance, null, block, vanilla,
                                picked || frustum.isVisible(new AABB(block.getBlockPos())), !vanilla && !explicit,
                                DynamicSelection.priority(distance, picked, false)));
                    }
                }
            }
        }
        var nearby = selection.ordered();
        if (inspecting) {
            int rank = -1;
            for (int i = 0; i < nearby.size(); i++) {
                var candidate = nearby.get(i);
                if (inspect.matches(candidate.entity, candidate.block)) {
                    rank = i + 1;
                    break;
                }
            }
            inspect.event("world-selection", "rank", rank, "candidates", selection.size(), "objectLimit",
                    DynamicSelection.LIMIT, "maxRange", Math.sqrt(rangeSquared));
        }
        int i = 0, admitted = 0;
        int timedObjects = 0;
        MissingTarget missingTarget = null;
        for (; i < nearby.size() && admitted < DynamicSelection.LIMIT && (world.hasRoom() || hasObjectCallbacks); i++) {
            WorldObject object = nearby.get(i);
            boolean target = inspecting && inspect.matches(object.entity, object.block);
            boolean pickedForTiming = world.timing != null && (object.entity != null ? object.entity == pickedEntity
                    : object.block.getBlockPos().equals(pickedBlock));
            boolean trackTiming = pickedForTiming || (world.timing != null && timedObjects < 2 && object.visible
                    && object.entity != null && object.entity.getDeltaMovement().lengthSqr() > 1.e-6);
            int firstTimedInstance = trackTiming ? world.instances.size() : 0;
            if (target) inspect.enterTarget();
            try {
                TranslatorHost.Capture translated = hasObjectCallbacks ? translateObject(level, delta, object, scene) : null;
                TranslatorHost.Submission claim = translated == null ? null : translated.claim();
                DynamicAdmission.Result translation = claim == null ? null
                        : submitApiCapture(client, claim, lamps, lightsSupported, true);
                boolean claimed = translation != null && translation.admitted();
                if (translated != null) claimAttempts++;
                if (claimed) claimedObjects++;
                List<TranslatorHost.Issue> issues = translated == null ? List.of() : translated.issues();
                TranslatorHost.Issue claimIssue = null;
                for (var issue : issues) {
                    noteTranslatorIssue(issue);
                    if (claimIssue == null && issue.claim()) claimIssue = issue;
                }
                boolean vanillaCaptured = false;
                boolean collectEmission = lamps.emitters != null && (translated == null || translated.lightCount() == 0);
                if (object.vanilla && !claimed) {
                    if (world.hasRoom()) vanillaCaptured = captureWorldObject(client, level, cameraState, delta, context, object,
                            collectEmission);
                    else if (MissedCaptureTracker.hooksEnabled) world.noteBudgetLoss("world object", 1);
                }
                if (target) inspect.event("object-route", "distance", Math.sqrt(object.distance), "vanillaEligible", object.vanilla,
                        "vanillaCaptured", vanillaCaptured, "hasBudget", world.hasRoom(), "claimed", claimed, "claimResult", translation,
                        "translatorParts", translated == null ? 0 : translated.partCount(),
                        "translatorLights", translated == null ? 0 : translated.lightCount());
                if (!claimed && (claim != null || claimIssue != null)) {
                    String translatorId = claim == null ? claimIssue.translatorId() : claim.scope().translatorId();
                    noteOutcome(translatorId, vanillaCaptured ? TranslatorOutcome.VANILLA_CAPTURED : TranslatorOutcome.NO_VANILLA_GEOMETRY);
                    if (!vanillaCaptured) {
                        String geometryType = object.entity != null ? BuiltInRegistries.ENTITY_TYPE.getKey(object.entity.getType()).toString()
                                : BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(object.block.getType()).toString();
                        if (MissedCaptureTracker.hooksEnabled) {
                            MissedCaptureTracker.note(TRANSLATOR_NO_GEOMETRY, translatorId + " · " + geometryType, 1);
                        }
                        boolean picked = object.entity != null ? object.entity == pickedEntity : object.block.getBlockPos().equals(pickedBlock);
                        if (picked) missingTarget = new MissingTarget(object.entity != null ? object.entity : object.block,
                                geometryType, translatorId, claim == null ? claimIssue.kind().name() : translation.name());
                    }
                }
                boolean attached = false;
                if (translated != null) {
                    for (var attachment : translated.additions()) {
                        attached |= submitApiCapture(client, attachment, lamps, lightsSupported, false).admitted();
                    }
                }
                if (collectEmission && vanillaCaptured && object.entity != null) {
                    lamps.emitters.offer(object.entity, object.distance, level, delta);
                }
                if (trackTiming) {
                    ++timedObjects;
                    long key = world.sample.counter();
                    long objectId = object.entity != null ? Integer.toUnsignedLong(object.entity.getId())
                            : object.block.getBlockPos().asLong();
                    int count = world.instances.size() - firstTimedInstance;
                    world.timing.event("worldObjectExpected", scene, key, objectId, pickedForTiming ? 1 : 0);
                    if (count == 0) {
                        int reason = translation == null ? (world.hasRoom() ? 1 : 2) : translation.ordinal() + 3;
                        world.timing.event("worldObjectNoGeometry", scene, key, objectId, reason);
                    }
                    for (int index = firstTimedInstance; index < world.instances.size() && index < 8; ++index) {
                        world.timing.event("worldObjectInstance", scene, key, index, pickedForTiming ? 1 : 0);
                    }
                }
                if (!object.hookOnly || attached) admitted++;
            } finally {
                if (target) inspect.leaveTarget();
            }
        }
        if (MissedCaptureTracker.hooksEnabled && i < selection.size()) {
            int budgetLoss = world.hasRoom() ? 0 : Math.min(DynamicSelection.LIMIT - admitted, nearby.size() - i);
            if (budgetLoss > 0) world.noteBudgetLoss("world objects", budgetLoss);
            MissedCaptureTracker.note(OBJECT_LIMIT, "world objects", selection.size() - i - budgetLoss);
        }
        String dimension = McWorld.id(level.dimension()).toString();
        var global = translators.capture(new TranslatorHost.Source(Kind.WORLD, dimension, level, dimension,
                scene, eye.x, eye.y, eye.z, delta.world()));
        for (var issue : global.issues()) noteTranslatorIssue(issue);
        for (var group : global.additions()) submitApiCapture(client, group, lamps, lightsSupported, false);
        warnMissingTarget(client, missingTarget);
        worldCaptureCache.values().removeIf(cached -> worldCaptureTick - cached.lastSeenTick > 4);
        return lamps;
    }

    private TranslatorHost.Capture translateObject(ClientLevel level, McFrameTime delta, WorldObject object, int scene) {
        if (object.entity != null) {
            Entity entity = object.entity;
            String type = BuiltInRegistries.ENTITY_TYPE.getKey(entity.getType()).toString();
            if (!translators.observes(Kind.ENTITY, type)) return null;
            initializeEntityPosition(entity);
            float partial = delta.entity(level, entity);
            Vec3 p = entity.getPosition(partial);
            return translators.capture(new TranslatorHost.Source(Kind.ENTITY, type, entity, entity.getUUID(), scene,
                    p.x, p.y, p.z, partial));
        }
        BlockEntity block = object.block;
        String type = BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(block.getType()).toString();
        if (!translators.observes(Kind.BLOCK_ENTITY, type)) return null;
        var pos = block.getBlockPos();
        return translators.capture(new TranslatorHost.Source(Kind.BLOCK_ENTITY, type, block, pos.asLong(), scene,
                pos.getX(), pos.getY(), pos.getZ(), delta.world()));
    }

    private DynamicAdmission.Result submitApiCapture(Minecraft client, TranslatorHost.Submission capture,
                                                       CapturedLamps lamps, boolean lightsSupported, boolean claim) {
        boolean dependent = claim || !capture.parts().isEmpty();
        int lightSlots = dependent ? MAX_API_LIGHTS - lamps.dependent.size() : MAX_API_LIGHTS;
        var result = admission.prepare(capture, world.remaining, world.instanceBudget - world.instances.size(), lightSlots,
                lightsSupported, dynamicRenderStates && dynamicSpecialMaterials, source -> {
                    if (source instanceof Material.White) return DYNAMIC_WHITE;
                    if (source instanceof Material.BlockAtlas) return DYNAMIC_BLOCK_ATLAS;
                    if (source instanceof Material.ResourceId resource) {
                        return textures.useApiResource(client, McResources.parse(resource.id()));
                    }
                    if (source instanceof Material.Dynamic dynamic) return textures.useManaged(dynamic.texture());
                    throw new IllegalArgumentException("Unsupported texture source: " + source);
                });
        noteOutcome(capture.scope().translatorId(), result == DynamicAdmission.Result.READY ? (claim ? TranslatorOutcome.REPLACED : TranslatorOutcome.ATTACHED)
                : TranslatorOutcome.valueOf(result.name()));
        if (!result.admitted()) return result;
        if (admission.omittedLayers()) noteOptionalLoss(capture.scope(), TranslatorOutcome.OMITTED_ADDITIVE);
        if (admission.omittedLights()) noteOptionalLoss(capture.scope(), TranslatorOutcome.OMITTED_LIGHTS);
        var inspect = InspectProbe.INSTANCE;
        if (inspect.collectingGeometry()) lamps.inspected.add(capture.scope());
        var parts = capture.parts();
        for (int i = 0; i < parts.size(); i++) {
            var part = parts.get(i);
            Model model = part.model();
            Material material = model.material();
            int texture = admission.texture(i);
            boolean noShadow = part.visibility() == Visibility.NO_SHADOW || !material.castShadow()
                    || (dynamicRenderStates && lightsSupported && !part.forceShadow()
                        && TranslatorHost.enclosesAnyLight(part, capture.lights()));
            int blend = apiBlend(material, noShadow, dynamicRenderStates, textureEmission);
            ByteBuffer vertices = apiVertices.computeIfAbsent(model, DynamicSceneStream::encodeApiVertices);
            var mesh = new DynamicGeometry(texture, blend, model.mesh().topology().wireValue(), vertices);
            int partId = world.addApi(part, mesh);
            translators.countInstance(part.scope());
            Integer additiveId = null;
            if (admission.additiveTexture(i) >= 0) {
                additiveId = world.addApi(part, additivePass(mesh, admission.additiveTexture(i), material.sortLayer()));
                translators.countInstance(part.scope());
            }
            if (inspect.collectingGeometry()) {
                inspect.event("translator-part", "translator", part.scope().translatorId(), "part", part.name(),
                        "partId", partId, "additivePartId", additiveId, "scene", lamps.scene, "captureFrame", worldCaptureTick,
                        "position", List.of(part.pose().x(), part.pose().y(), part.pose().z()),
                        "rotation", List.of(part.pose().qx(), part.pose().qy(), part.pose().qz(), part.pose().qw()),
                        "texture", texture, "vertices", mesh.vertexCount(), "blend", blend,
                        "additiveTexture", additiveId == null ? null : admission.additiveTexture(i));
            }
        }
        if (lightsSupported) (dependent ? lamps.dependent : lamps.independent).addAll(capture.lights());
        return result;
    }

    static DynamicGeometry additivePass(DynamicGeometry base, int texture, int baseLayer) {
        int blend = BLEND_ALPHA | DYNAMIC_NO_SHADOW | (Math.min(3, baseLayer + 1) << DYNAMIC_SORT_LAYER_SHIFT);
        return new DynamicGeometry(texture, DYNAMIC_WHITE, DYNAMIC_SHADER_ADDITIVE, blend, base.topology(),
                base.vertices(), base.hash());
    }

    static int apiBlend(Material material, boolean noShadow, boolean renderStates, boolean emission) {
        int blend = material.blendMode() == Material.BlendMode.TRANSLUCENT ? BLEND_ALPHA : BLEND_MASKED;
        if (emission || renderStates) blend |= material.emissionMode().wireValue() << DYNAMIC_EMISSION_SHIFT;
        if (renderStates) {
            if (noShadow) blend |= DYNAMIC_NO_SHADOW;
            if (material.textSurface()) blend |= DYNAMIC_TEXT_SURFACE;
            blend |= material.sortLayer() << DYNAMIC_SORT_LAYER_SHIFT;
        }
        return blend;
    }

    static ByteBuffer encodeApiVertices(Model model) {
        ByteBuffer out = ByteBuffer.allocate(model.mesh().vertices().size() * DYNAMIC_VERTEX_BYTES);
        for (var vertex : model.mesh().vertices()) {
            var p = vertex.position();
            int argb = vertex.argb();
            out.putFloat(p.x()).putFloat(p.y()).putFloat(p.z()).putFloat(vertex.u()).putFloat(vertex.v())
                    .put((byte) (argb >>> 16)).put((byte) (argb >>> 8)).put((byte) argb).put((byte) (argb >>> 24))
                    .put((byte) Math.round(vertex.nx() * 127)).put((byte) Math.round(vertex.ny() * 127))
                    .put((byte) Math.round(vertex.nz() * 127)).put((byte) ((vertex.skyLight() << 4) | vertex.blockLight()))
                    // Neutral overlay (OverlayTexture.WHITE_OVERLAY_V << 4 == 0xA0); 0 triggers permanent red hurt flash in UE.
                    .put((byte) 0xA0).put((byte) 0);
        }
        return out.flip().asReadOnlyBuffer();
    }

    private void noteOutcome(String id, TranslatorOutcome outcome) {
        translatorOutcomes.merge(outcome, 1L, Long::sum);
        translatorOutcomesByOwner.computeIfAbsent(id, ignored -> new EnumMap<>(TranslatorOutcome.class)).merge(outcome, 1L, Long::sum);
    }

    private void noteOptionalLoss(TranslatorHost.Scope scope, TranslatorOutcome outcome) {
        noteOutcome(scope.translatorId(), outcome);
        if (warnedOptional.add(scope.translatorId() + " " + outcome)) {
            String effect = outcome == TranslatorOutcome.OMITTED_ADDITIVE ? "additive layer" : "API lights";
            LOGGER.info("VoxGlint translator {} keeps its base geometry because the viewer does not support {}", scope.translatorId(), effect);
        }
    }

    private void noteTranslatorIssue(TranslatorHost.Issue issue) {
        noteOutcome(issue.translatorId(), TranslatorOutcome.valueOf(issue.kind().name()));
        if (MissedCaptureTracker.hooksEnabled) {
            var reason = switch (issue.kind()) {
                case CAPABILITY_MISSING -> TRANSLATOR_CAPABILITY_MISSING;
                case CALLBACK_EXCEPTION -> TRANSLATOR_CALLBACK_EXCEPTION;
                case CALLBACK_BACKOFF -> TRANSLATOR_CALLBACK_BACKOFF;
                case OUTPUT_BUDGET -> TRANSLATOR_OUTPUT_BUDGET;
            };
            MissedCaptureTracker.note(reason, issue.translatorId() + " · " + issue.detail(), 1);
        }
    }

    private void warnMissingTarget(Minecraft client, MissingTarget target) {
        if (!RenderModeController.INSTANCE.active() || target == null) {
            previousMissingTarget = null;
            missedTargetFrames = 0;
            return;
        }
        if (previousMissingTarget == null || previousMissingTarget.source != target.source) missedTargetFrames = 0;
        previousMissingTarget = target;
        if (++missedTargetFrames != MISSED_TARGET_WARNING_FRAMES
                || !warnedTargets.add(target.translatorId + " " + target.type)) return;
        boolean chinese = "zh_cn".equals(client.getLanguageManager().getSelected());
        String message = chinese ? "[VoxGlint] 当前目标的扩展几何未显示。" : "[VoxGlint] The targeted extension's geometry is missing. ";
        String returnLabel = chinese ? "[切回原版]" : "[Return to Minecraft]";
        McClient.message(client, Component.literal(message + target.type + " · " + target.cause + " ")
                .append(Component.literal(returnLabel).withStyle(style -> style.withUnderlined(true)
                        .withClickEvent(McClient.runCommand("/voxglint native")))));
    }

    private List<BridgeWire.ApiLight> encodeLights(Vec3 eye, CapturedLamps lamps, int scene, long now) {
        List<BridgeWire.ApiLight> encoded = new ArrayList<>();
        for (var entry : apiLights.select(lamps.dependent, lamps.independent, eye.x, eye.y, eye.z, MAX_API_LIGHTS)) {
            var light = entry.lamp().light();
            encoded.add(new BridgeWire.ApiLight(entry.id(), light.kind().wireValue(), light.flags(), light.rgb() & 0x00ffffff,
                    light.innerConeHalfDeg(), light.x(), light.y(), light.z(), light.intensityLumens(), light.radiusBlocks(),
                    light.sourceRadiusCm(), light.dirX(), light.dirY(), light.dirZ(),
                    light.outerConeHalfDeg(), light.volumetricScaleFixed()));
            translators.countLight(entry.lamp().scope());
            if (lamps.inspected.contains(entry.lamp().scope())) {
                InspectProbe.INSTANCE.event("translator-light", "translator", entry.lamp().scope().translatorId(),
                        "scene", scene, "captureFrame", worldCaptureTick, "lightId", entry.id(), "localId", light.localId());
            }
        }
        int dropped = lamps.dependent.size() + lamps.independent.size() - encoded.size();
        if (dropped > 0) {
            translatorOutcomes.merge(TranslatorOutcome.LIGHT_LIMIT, (long) dropped, Long::sum);
            if (MissedCaptureTracker.hooksEnabled) MissedCaptureTracker.note(TRANSLATOR_LIGHT_LIMIT, "independent lights", dropped);
        }
        if (lamps.emitters != null) lamps.emitters.appendTo(encoded);
        emissionClusters.appendTo(encoded, eye, scene, now);
        return encoded;
    }

    private boolean captureWorldObject(Minecraft client, ClientLevel level, CameraRenderState cameraState, McFrameTime delta,
                                    DynamicMeshCapture.Context context, WorldObject object, boolean collectEmission) {
        Entity entity = object.entity;
        BlockEntity block = object.block;
        int stride = DynamicSelection.samplingStrideForDistanceSq(object.distance);
        Object source = entity != null ? entity : block;
        ObjectKey key = entity != null ? new ObjectKey(entity.getUUID(), 0) : new ObjectKey(null, block.getBlockPos().asLong());
        float partial = 0;
        Vec3 samplePosition = null;
        if (entity != null) {
            initializeEntityPosition(entity);
            partial = delta.entity(level, entity);
            if (stride > 1) {
                samplePosition = entity.getPosition(partial);
            }
        }

        CachedCapture cached = worldCaptureCache.get(key);
        boolean submergedItem = waterBodiesSupported && dynamicSpecialMaterials && entity instanceof ItemEntity && entity.isInWater();
        InspectProbe inspect = InspectProbe.INSTANCE;
        boolean target = inspect.collectingGeometry();
        boolean reuse = !DynamicSelection.shouldSampleThisTick(worldCaptureTick, key.hashCode(), stride, cached != null)
                && canReuse(cached, source, samplePosition) && cached.submergedItem == submergedItem;
        long unavailableBefore = textures.unavailableUses();
        CapturedObject capture;
        if (reuse && !(stride == 2 && cached.capture.explicitRigid && entity instanceof ItemEntity)) {
            capture = cached.capture;
        } else if (entity != null) {
            capture = captureEntity(client, cameraState, context, entity, partial, world, false, submergedItem,
                    reuse ? cached.capture : null);
            reuse = reuse && capture != null && capture.parts == cached.capture.parts;
        } else {
            capture = captureBlockEntity(client, cameraState, delta, context, block);
        }
        if (reuse) {
            tierReuseHits++;
            cached.textureLeases.keySet().forEach(textures::touchLiveTexture);
        } else {
            tierFullCaptures++;
        }
        if (capture == null || capture.parts.isEmpty()) {
            if (target) inspect.event("no-geometry", "stride", stride, "reused", reuse);
            worldCaptureCache.remove(key);
            return false;
        }
        boolean track = capture.trackable && object.distance <= TRACKED_OBJECT_RANGE_SQ;
        Vec3 submitPosition = (reuse && entity != null && !capture.explicitRigid
                && samplePosition != null && cached != null && cached.samplePosition != null)
                ? capture.position.add(samplePosition.subtract(cached.samplePosition))
                : capture.position;
        int added = world.add(capture.parts, submitPosition, capture.yaw, key, capture.explicitRigid, track);
        if (collectEmission && entity != null && added == capture.parts.size() && object.distance < 14 * 14) {
            emissionClusters.entity(entity, entity.getPosition(partial), capture.parts);
        }
        if (target) inspectGeometry(inspect, capture, stride, reuse, added);
        if (stride == 1 || added != capture.parts.size()
                || (!reuse && (textures.unavailableUses() != unavailableBefore || !world.hasRoom()))) {
            worldCaptureCache.remove(key);
        } else if (reuse) {
            // The latest lightweight item pose can carry into the far tier. Teleport checks keep the full capture origin.
            cached.capture = capture;
            cached.lastSeenTick = worldCaptureTick;
        } else {
            Map<Integer, Long> leases = new HashMap<>();
            int vertexCount = 0;
            for (DynamicGeometry part : capture.parts) {
                leases.computeIfAbsent(part.texture(), textures::textureLease);
                leases.computeIfAbsent(part.secondaryTexture(), textures::textureLease);
                vertexCount += part.vertexCount();
            }
            worldCaptureCache.put(key, new CachedCapture(capture, source, samplePosition, captureGeneration,
                    worldCaptureTick, leases, vertexCount, submergedItem));
        }
        return added != 0;
    }

    private boolean canReuse(CachedCapture cached, Object source, Vec3 position) {
        if (cached.source != source || cached.generation != captureGeneration || cached.lastSeenTick != worldCaptureTick - 1
                || cached.vertexCount > world.remaining || cached.capture.parts.size() > world.instanceBudget - world.instances.size()
                || (position != null && !(position.distanceToSqr(cached.samplePosition) <= TELEPORT_RECAPTURE_DIST_SQ))) {
            return false;
        }
        for (var lease : cached.textureLeases.entrySet()) {
            int id = lease.getKey();
            if (!textures.isTextureIdLive(id) || textures.textureLease(id) != lease.getValue()) {
                return false;
            }
        }
        return true;
    }

    private static void initializeEntityPosition(Entity entity) {
        if (entity.tickCount == 0) {
            entity.xOld = entity.getX();
            entity.yOld = entity.getY();
            entity.zOld = entity.getZ();
        }
    }

    private CapturedObject captureEntity(Minecraft client, CameraRenderState cameraState, DynamicMeshCapture.Context context,
                                         Entity entity, float partial, Stream stream, boolean forceAuthoritative, boolean submergedItem,
                                         CapturedObject reusableItem) {
        try {
            boolean local = stream == localPlayer;
            if (local) initializeEntityPosition(entity);
            var captured = geometry.entity(client, cameraState, context, entity, partial, stream.remaining, local,
                    forceAuthoritative, submergedItem, reusableItem);
            return dynamicRenderStates && !local ? EntityEmission.apply(entity,
                    EmissionClusters.classify(entity, captured, client.level, partial)) : captured;
        } catch (RuntimeException failure) {
            logFailure(entity.getType(), failure);
            return null;
        }
    }

    private CapturedObject captureBlockEntity(Minecraft client, CameraRenderState cameraState, McFrameTime delta,
                                              DynamicMeshCapture.Context context, BlockEntity block) {
        try {
            boolean staticBlockMesh = (dynamicRenderStates && block instanceof SignBlockEntity)
                    || (dynamicSpecialMaterials && block instanceof TheEndPortalBlockEntity);
            int emission = 0;
            if (textureEmission && block instanceof net.minecraft.world.level.block.entity.EnderChestBlockEntity) emission = 1;
            if (textureEmission && block instanceof net.minecraft.world.level.block.entity.ConduitBlockEntity conduit) emission = conduit.isActive() ? 2 : 3;
            if (dynamicRenderStates && block instanceof SignBlockEntity sign
                    && (McScene.front(sign).hasGlowingText() || McScene.back(sign).hasGlowingText())) {
                emission = DYNAMIC_EMISSION_LIGHT_MAX;
            }
            var parts = geometry.block(client, cameraState, delta, context, block, world.remaining, emission);
            if (parts != null) {
                return new CapturedObject(parts, Vec3.atLowerCornerOf(block.getBlockPos()), 0, false, !staticBlockMesh);
            }
        } catch (RuntimeException failure) {
            logFailure(block.getType(), failure);
        }
        return null;
    }

    private static boolean isEmptySign(SignBlockEntity sign, boolean filtered) {
        return !hasSignText(McScene.front(sign), filtered) && !hasSignText(McScene.back(sign), filtered);
    }

    private static boolean hasSignText(SignText text, boolean filtered) {
        if (text == null) {
            return false;
        }
        for (var line : text.getMessages(filtered)) {
            if (!line.getString().isEmpty()) {
                return true;
            }
        }
        return false;
    }

    private void logFailure(Object type, RuntimeException failure) {
        if (MissedCaptureTracker.hooksEnabled) {
            MissedCaptureTracker.note(RENDER_EXCEPTION, type + " · " + failure.getClass().getName(), 1);
        }
        if (loggedFailures.add(type)) {
            LOGGER.warn("Could not export Minecraft UE dynamic renderer {}", type, failure);
        }
    }

    private static void inspectGeometry(InspectProbe inspect, CapturedObject capture, int stride, boolean reuse, int added) {
        inspect.event("geometry", "samplingStride", stride, "reused", reuse, "explicitRigid", capture.explicitRigid,
                "trackable", capture.trackable, "parts", capture.parts.size(), "added", added,
                "position", capture.position, "yawRadians", capture.yaw);
        for (DynamicGeometry part : capture.parts) {
            inspect.event("mesh-part", "vertices", part.vertexCount(), "texture", part.texture(),
                    "secondaryTexture", part.secondaryTexture(), "topology", part.topology(),
                    "shader", part.shaderKind(), "blend", part.blend());
        }
    }

    private record WorldObject(double distance, Entity entity, BlockEntity block, boolean vanilla,
                               boolean visible, boolean hookOnly, double priority) implements DynamicSelection.Candidate {}

    record CapturedObject(List<DynamicGeometry> parts, Vec3 position, float yaw, boolean explicitRigid,
                                  boolean trackable) {}

    private static final class CachedCapture {
        CapturedObject capture;
        final Object source;
        final Vec3 samplePosition;
        final long generation;
        final Map<Integer, Long> textureLeases;
        final int vertexCount;
        final boolean submergedItem;
        long lastSeenTick;

        CachedCapture(CapturedObject capture, Object source, Vec3 samplePosition, long generation, long lastSeenTick,
                      Map<Integer, Long> textureLeases, int vertexCount, boolean submergedItem) {
            this.capture = capture;
            this.source = source;
            this.samplePosition = samplePosition;
            this.generation = generation;
            this.lastSeenTick = lastSeenTick;
            this.textureLeases = textureLeases;
            this.vertexCount = vertexCount;
            this.submergedItem = submergedItem;
        }
    }

    static final class Stream {
        private final int space;
        private int vertexBudget;
        private boolean waterParticleKinds;
        private int instanceBudget = MAX_DYNAMIC_INSTANCES;
        private float scaleBudget = 16;
        private Map<ApiPartKey, Integer> previousApiParts = new HashMap<>();
        private Map<ApiPartKey, Integer> apiParts = new HashMap<>();
        private final long intervalNs;
        private Map<PartKey, Integer> previousParts = new HashMap<>();
        private Map<PartKey, Integer> parts = new HashMap<>();
        private Map<PartKey, RigidRef> previousRigidRefs = new HashMap<>();
        private Map<PartKey, RigidRef> rigidRefs = new HashMap<>();
        private Map<DynamicGeometry, Integer> previousMeshes = new HashMap<>();
        private BitSet previousTextures = new BitSet(MAX_DYNAMIC_TEXTURES + 2);
        private BitSet replacedTextures = new BitSet(MAX_DYNAMIC_TEXTURES + 2);
        private List<Instance> previousInstances = List.of();
        private List<BridgeWire.ApiLight> previousApiLights = List.of();
        private List<WaterBodyStream.Body> previousWaterBodies;
        private float previousFov = -1;
        private int previousVertices;
        private Map<DynamicGeometry, Integer> meshes = new HashMap<>();
        private List<Instance> instances = new ArrayList<>();
        private long nextCapture;
        private int nextId;
        private int nextPartId;
        private int posedPartCount;
        private long rigidRecoveryHits;
        private long rigidRecoveryMisses;
        private int remaining;
        private boolean wasVisible;
        private long compatibilityFrame;

        Stream(int space, int vertexBudget, int fps) {
            this.space = space;
            this.vertexBudget = vertexBudget;
            intervalNs = 1_000_000_000L / fps;
        }

        void reset() {
            previousMeshes.clear();
            previousTextures.clear();
            replacedTextures.clear();
            previousParts.clear();
            parts.clear();
            previousApiParts.clear();
            apiParts.clear();
            previousRigidRefs.clear();
            rigidRefs.clear();
            previousInstances = List.of();
            previousApiLights = List.of();
            previousWaterBodies = null;
            previousFov = -1;
            previousVertices = 0;
            meshes.clear();
            instances.clear();
            nextCapture = 0;
            nextId = 0;
            nextPartId = 0;
            rigidRecoveryHits = 0;
            rigidRecoveryMisses = 0;
            wasVisible = false;
        }

        boolean due(LocalTransport.Connection connection, long now, boolean force) {
            return (force || now - nextCapture >= 0) && connection.canQueueDynamic(space);
        }

        void protectTextures(LocalTransport.Connection connection, BitSet protectedTextures) {
            // The old snapshot is still live until the replacement batch, after its meshes, leaves TCP.
            if (connection.canQueueDynamic(space)) {
                replacedTextures.clear();
            }
            protectedTextures.or(replacedTextures);
            protectedTextures.or(previousTextures);
        }

        private FrameStamp sample;
        private BridgeLatencyCapture.Session timing;

        void begin(long now, FrameStamp stamp) {
            sample = stamp;
            long scheduled = nextCapture + intervalNs;
            nextCapture = scheduled > now && nextCapture <= now ? scheduled : now + intervalNs;
            remaining = vertexBudget;
            meshes.clear();
            parts.clear();
            apiParts.clear();
            rigidRefs.clear();
            posedPartCount = 0;
            // Reserve the old baked IDs before admitting new parts in distance order.
            for (int partId : previousParts.values()) {
                if (partId < 0) ++posedPartCount;
            }
            instances.clear();
        }

        boolean hasRoom() {
            return remaining >= 3 && instances.size() < instanceBudget;
        }

        void noteBudgetLoss(Object detail, int count) {
            MissedCaptureTracker.note(instances.size() >= instanceBudget ? INSTANCE_LIMIT : VERTEX_LIMIT, detail, count);
        }

        Map<String, Object> diagnostics() {
            return JsonWriter.object("instances", previousInstances.size(), "instanceLimit", instanceBudget,
                    "uniqueMeshes", previousMeshes.size(), "uniqueVertices",
                    previousMeshes.keySet().stream().mapToLong(DynamicGeometry::vertexCount).sum(),
                    "verticesUsed", previousVertices, "vertexLimit", vertexBudget,
                    "textures", previousTextures.cardinality());
        }

        void add(List<DynamicGeometry> parts, Vec3 position, float yaw) {
            add(parts, position, yaw, null, false, false);
        }

        int add(List<DynamicGeometry> geometryParts, Vec3 position, float yaw, ObjectKey object,
                boolean explicitRigid, boolean trackPose) {
            if (!validPosition(position.x, position.y, position.z) || !Float.isFinite(yaw)) {
                return 0;
            }
            Pose base = new Pose(position.x, position.y, position.z, 0, (float) Math.sin(yaw * 0.5), 0,
                    (float) Math.cos(yaw * 0.5));
            boolean worldObject = space == DYNAMIC_WORLD && object != null;
            Map<PartLayer, Integer> slots = worldObject ? new HashMap<>() : null;
            int added = 0;
            for (DynamicGeometry part : geometryParts) {
                if (!hasRoom() || part.vertexCount() > remaining) {
                    if (MissedCaptureTracker.hooksEnabled) noteBudgetLoss("dynamic space " + space, geometryParts.size() - added);
                    break;
                }
                int partId = 0;
                DynamicGeometry mesh = part;
                Pose pose = base;
                if (slots != null) {
                    var layer = new PartLayer(part.texture(), part.secondaryTexture(), part.shaderKind(), part.blend(), part.topology());
                    int ordinal = slots.merge(layer, 1, Integer::sum);
                    var key = new PartKey(object, layer, ordinal);
                    Integer existing = previousParts.get(key);
                    if (existing != null || explicitRigid || (trackPose && posedPartCount < MAX_POSED_PARTS)) {
                        partId = existing != null ? existing : allocatePartId(explicitRigid);
                        parts.put(key, partId);
                        RigidRef ref = resolveRigidRef(key, part, base);
                        rigidRefs.put(key, ref);
                        mesh = ref.refGeometry;
                        pose = ref.worldPose;
                    }
                }
                int id = meshes.computeIfAbsent(mesh, geometry -> {
                    Integer old = previousMeshes.get(geometry);
                    return old == null ? ++nextId : old;
                });
                Vec3 outputPosition = pose == base ? position : new Vec3(pose.tx(), pose.ty(), pose.tz());
                instances.add(new Instance(id, partId, outputPosition, pose.qx(), pose.qy(), pose.qz(), pose.qw(), 1));
                if (InspectProbe.INSTANCE.collectingGeometry()) {
                    InspectProbe.INSTANCE.event("instance", "space", space, "meshId", id, "partId", partId,
                            "position", outputPosition, "qx", pose.qx(), "qy", pose.qy(), "qz", pose.qz(), "qw", pose.qw(),
                            "reusedMesh", previousMeshes.containsKey(mesh));
                }
                remaining -= mesh.vertexCount();
                added++;
            }
            return added;
        }

        int addApi(TranslatorHost.Part part, DynamicGeometry mesh) {
            var key = new ApiPartKey(part.scope(), part.localId(), part.name(), mesh.shaderKind());
            Integer id = previousApiParts.get(key);
            if (id == null) id = allocatePartId(true);
            apiParts.put(key, id);
            int meshId = meshes.computeIfAbsent(mesh, geometry -> {
                Integer old = previousMeshes.get(geometry);
                return old == null ? ++nextId : old;
            });
            var pose = part.pose();
            instances.add(new Instance(meshId, id, new Vec3(pose.x(), pose.y(), pose.z()),
                    pose.qx(), pose.qy(), pose.qz(), pose.qw(), pose.scale()));
            remaining -= mesh.vertexCount();
            return id;
        }

        private int allocatePartId(boolean explicitRigid) {
            nextPartId = (nextPartId & 0x7fff_ffff) + 1;
            if (nextPartId == Integer.MIN_VALUE) nextPartId = 1;
            if (explicitRigid) return nextPartId;
            ++posedPartCount;
            return nextPartId | Integer.MIN_VALUE;
        }

        private RigidRef resolveRigidRef(PartKey key, DynamicGeometry part, Pose base) {
            // PartKey includes the material and topology. The original reference stays fixed across hits.
            RigidRef previous = previousRigidRefs.get(key);
            if (previous != null && previousMeshes.containsKey(previous.refGeometry)) {
                boolean repeatedSample = part == previous.sampleGeometry;
                Pose local = previous.localPose;
                if (!repeatedSample) {
                    local = part.equals(previous.refGeometry) ? Pose.IDENTITY : RigidPoseRecovery.recover(
                            previous.refGeometry.vertices(), previous.anchors, part.vertices(), part.vertexCount());
                }
                if (local != null) {
                    Pose composed = local == Pose.IDENTITY ? base : RigidPoseRecovery.compose(base.tx(), base.ty(), base.tz(),
                            base.qx(), base.qy(), base.qz(), base.qw(), local);
                    if (composed != null && validPosition(composed.tx(), composed.ty(), composed.tz())) {
                        if (!repeatedSample) rigidRecoveryHits++;
                        return new RigidRef(previous.refGeometry, previous.anchors, part, local,
                                alignSign(composed, previous));
                    }
                }
                rigidRecoveryMisses++;
            }
            return new RigidRef(part, RigidPoseRecovery.selectAnchors(part.vertices(), part.vertexCount()),
                    part, Pose.IDENTITY, alignSign(base, previous));
        }

        private static Pose alignSign(Pose pose, RigidRef previous) {
            if (previous == null) return pose;
            Pose old = previous.worldPose;
            return RigidPoseRecovery.alignSign(pose, old.qx(), old.qy(), old.qz(), old.qw());
        }

        private static boolean validPosition(double x, double y, double z) {
            return Math.abs(x) <= 32_000_000 && Math.abs(y) <= 32_000_000 && Math.abs(z) <= 32_000_000;
        }

        void publish(LocalTransport.Connection connection, int scene, float verticalFov) {
            publish(connection, scene, verticalFov, null, null);
        }

        void publish(LocalTransport.Connection connection, int scene, float verticalFov, List<BridgeWire.ApiLight> lights) {
            publish(connection, scene, verticalFov, lights, null);
        }

        void publish(LocalTransport.Connection connection, int scene, float verticalFov, List<BridgeWire.ApiLight> lights,
                     List<WaterBodyStream.Body> waterBodies) {
            boolean lightsChanged = lights != null && !lights.equals(previousApiLights);
            boolean waterChanged = waterBodies != null && !waterBodies.equals(previousWaterBodies);
            if (space == DYNAMIC_HAND && !(verticalFov > 0.1f && verticalFov < 179)) {
                verticalFov = 70;
            }
            if (verticalFov == previousFov && instances.equals(previousInstances)) {
                if (timing != null) timing.event("worldBatchUnchanged", scene, sample.counter(), 0, instances.size());
                if (lightsChanged || waterChanged) {
                    List<ByteBuffer> changes = new ArrayList<>(2);
                    if (lightsChanged) changes.add(BridgeWire.apiLights(scene, lights));
                    if (waterChanged) changes.add(WaterBodyStream.encode(scene, waterBodies));
                    if (connection.sendDynamic(space, changes)) {
                        if (lightsChanged) {
                            traceCompatibilityChanges(scene, lights, false);
                            previousApiLights = lights;
                        }
                        if (waterChanged) previousWaterBodies = waterBodies;
                    }
                }
                if (InspectProbe.INSTANCE.wantsDynamic() && (space == DYNAMIC_WORLD || space == DYNAMIC_LOCAL_PLAYER)) {
                    InspectProbe.INSTANCE.event("instance-batch", "space", space, "state", "unchanged", "instances", instances.size());
                }
                return;
            }
            List<ByteBuffer> messages = new ArrayList<>();
            for (var entry : meshes.entrySet()) {
                if (!previousMeshes.containsKey(entry.getKey())) {
                    messages.add(entry.getKey().encode(scene, space, entry.getValue(), waterParticleKinds));
                }
            }
            ByteBuffer snapshot = frame(INSTANCE_BATCH, DYNAMIC_BATCH_HEADER_BYTES + instances.size() * DYNAMIC_INSTANCE_BYTES + FrameStamp.bytes(sample))
                    .putInt(scene).put((byte) space).putFloat(verticalFov).putShort((short) instances.size());
            for (Instance instance : instances) {
                Vec3 p = instance.position;
                float lengthSq = instance.qx * instance.qx + instance.qy * instance.qy
                        + instance.qz * instance.qz + instance.qw * instance.qw;
                if (!validPosition(p.x, p.y, p.z) || !(Math.abs(lengthSq - 1) <= 0.005f)
                        || !(instance.scale > 0 && instance.scale <= scaleBudget)) {
                    throw new IllegalStateException("Invalid dynamic instance transform for mesh " + instance.meshId);
                }
                snapshot.putInt(instance.meshId).putInt(instance.partId).putDouble(p.x).putDouble(p.y).putDouble(p.z)
                        .putFloat(instance.qx).putFloat(instance.qy).putFloat(instance.qz).putFloat(instance.qw)
                        .putFloat(instance.scale);
            }
            int newMeshes = messages.size();
            if (sample != null) sample.write(snapshot);
            messages.add(snapshot.flip());
            // Share one bounded transfer. A busy socket cannot publish a lamp ahead of its model or lose a clear.
            if (lightsChanged) messages.add(BridgeWire.apiLights(scene, lights));
            if (waterChanged) messages.add(WaterBodyStream.encode(scene, waterBodies));
            boolean queued = connection.sendDynamic(space, messages);
            if (timing != null) timing.event(queued ? "worldBatchQueued" : "worldBatchRejected", scene,
                    sample.counter(), newMeshes, instances.size());
            if (InspectProbe.INSTANCE.wantsDynamic() && (space == DYNAMIC_WORLD || space == DYNAMIC_LOCAL_PLAYER)) {
                InspectProbe.INSTANCE.event("instance-batch", "space", space, "state", queued ? "queued" : "queue-rejected",
                        "instances", instances.size(), "newMeshes", newMeshes, "scene", scene);
            }
            if (queued) {
                traceCompatibilityChanges(scene, lightsChanged ? lights : null, true);
                if (lightsChanged) previousApiLights = lights;
                if (waterChanged) previousWaterBodies = waterBodies;
                BitSet reusable = replacedTextures;
                replacedTextures = previousTextures;
                previousTextures = reusable;
                previousTextures.clear();
                for (DynamicGeometry mesh : meshes.keySet()) {
                    previousTextures.set(mesh.texture());
                    if (mesh.secondaryTexture() != DYNAMIC_WHITE) {
                        previousTextures.set(mesh.secondaryTexture());
                    }
                }
                var previous = previousMeshes;
                previousMeshes = meshes;
                meshes = previous;
                meshes.clear();
                var oldApiParts = previousApiParts;
                previousApiParts = apiParts;
                apiParts = oldApiParts;
                apiParts.clear();
                var oldParts = previousParts;
                previousParts = parts;
                parts = oldParts;
                parts.clear();
                var oldRigidRefs = previousRigidRefs;
                previousRigidRefs = rigidRefs;
                rigidRefs = oldRigidRefs;
                rigidRefs.clear();
                previousInstances = List.copyOf(instances);
                previousVertices = vertexBudget - remaining;
                previousFov = verticalFov;
            }
        }

        private void traceCompatibilityChanges(int scene, List<BridgeWire.ApiLight> lights, boolean geometryChanged) {
            var inspect = InspectProbe.INSTANCE;
            if (space != DYNAMIC_WORLD || !TRACE_COMPATIBILITY && !inspect.inFrame()) return;
            if (geometryChanged && !previousApiParts.keySet().equals(apiParts.keySet())) {
                traceIds(scene, "part", previousApiParts.values(), apiParts.values());
            }
            if (lights != null) {
                traceIds(scene, "light", previousApiLights.stream().map(BridgeWire.ApiLight::lightId).toList(),
                        lights.stream().map(BridgeWire.ApiLight::lightId).toList());
            }
        }

        private void traceIds(int scene, String kind, java.util.Collection<Integer> previous,
                              java.util.Collection<Integer> current) {
            var removed = new java.util.TreeSet<>(previous);
            removed.removeAll(current);
            var added = new java.util.TreeSet<>(current);
            added.removeAll(previous);
            if (added.isEmpty() && removed.isEmpty()) return;
            var inspect = InspectProbe.INSTANCE;
            if (inspect.inFrame()) {
                inspect.event("translator-transfer", "kind", kind, "scene", scene, "captureFrame", compatibilityFrame,
                        "queuedIds", added.size(), "revokedIds", removed.size());
                for (int id : removed) inspect.event("translator-revoked", "kind", kind, "id", id, "scene", scene,
                        "captureFrame", compatibilityFrame);
            }
            if (TRACE_COMPATIBILITY) {
                LOGGER.info("VoxGlint translator transfer scene={} captureFrame={} kind={} added={} removed={} idsAdded={} idsRemoved={}",
                        scene, compatibilityFrame, kind, added.size(), removed.size(),
                        added.stream().limit(32).toList(), removed.stream().limit(32).toList());
            }
        }
    }

    private record ApiPartKey(TranslatorHost.Scope scope, int localId, String name, int shaderKind) {}
    private record ObjectKey(UUID entity, long block) {}
    private record PartLayer(int texture, int secondaryTexture, int shaderKind, int blend, int topology) {}
    private record PartKey(ObjectKey object, PartLayer layer, int ordinal) {}
    private record RigidRef(DynamicGeometry refGeometry, Anchors anchors, DynamicGeometry sampleGeometry,
                            Pose localPose, Pose worldPose) {}
    private record Instance(int meshId, int partId, Vec3 position, float qx, float qy, float qz, float qw, float scale) {}
}
