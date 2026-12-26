package dev.minecraftue.bridge.translator;

import com.mojang.logging.LogUtils;
import dev.minecraftue.api.*;
import dev.minecraftue.api.RigInstance.PartPose;
import dev.minecraftue.api.Translator.Kind;
import dev.minecraftue.bridge.BridgeMath;
import dev.minecraftue.bridge.translator.TranslatorDiagnosticsSnapshot.Status;
import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.Logger;

import java.util.*;
import java.util.function.LongSupplier;

/** Runs callbacks on the capture thread and publishes immutable diagnostics for command readers. */
public final class TranslatorHost {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int[] BACKOFF_SECONDS = {10, 20, 40, 80, 160, 300};
    private static final Comparator<Binding> CLAIM_ORDER = Comparator.comparingInt(Binding::priority).reversed()
            .thenComparing(binding -> binding.owner.id);
    private final Map<String, Owner> owners = new TreeMap<>();
    private final Map<ClaimKey, List<Binding>> claims = new HashMap<>();
    private final List<Binding> worlds = new ArrayList<>();
    private final List<Binding> hooks = new ArrayList<>();
    private final LongSupplier nanoTime;
    private volatile VoxGlintApi.Capabilities capabilities = new VoxGlintApi.Capabilities(false, false, false, false);
    private volatile boolean additiveLayers;
    private boolean loaded;
    private boolean dispatching;
    private int nextBinding;

    public TranslatorHost() { this(System::nanoTime); }
    public TranslatorHost(LongSupplier nanoTime) { this.nanoTime = Objects.requireNonNull(nanoTime); }

    public synchronized void configure(VoxGlintApi.Capabilities capabilities, boolean additiveLayers) {
        this.capabilities = Objects.requireNonNull(capabilities);
        this.additiveLayers = additiveLayers;
        if (loaded) return;
        loaded = true;
        try {
            for (var container : FabricLoader.getInstance().getEntrypointContainers(VoxGlintApi.ENTRYPOINT_KEY,
                    VoxGlintTranslator.class)) {
                try {
                    registerForTest(container.getEntrypoint());
                } catch (OutOfMemoryError fatal) {
                    throw fatal;
                } catch (Throwable failure) {
                    rethrowWrappedOutOfMemory(failure);
                    LOGGER.warn("Could not load VoxGlint translator from {}", container.getProvider().getMetadata().getId(), failure);
                }
            }
        } catch (OutOfMemoryError fatal) {
            throw fatal;
        } catch (Throwable failure) {
            rethrowWrappedOutOfMemory(failure);
            LOGGER.warn("Could not discover VoxGlint translators", failure);
        }
    }

    private static void rethrowWrappedOutOfMemory(Throwable failure) {
        Set<Throwable> chain = Collections.newSetFromMap(new IdentityHashMap<>());
        for (Throwable cause = failure; cause != null && chain.add(cause); cause = cause.getCause()) {
            if (cause instanceof OutOfMemoryError fatal) throw fatal;
        }
    }

    public synchronized void registerForTest(VoxGlintTranslator translator) {
        String id = Objects.requireNonNull(translator.id());
        if (id.isBlank() || owners.containsKey(id)) throw new IllegalArgumentException("Invalid or duplicate translator ID " + id);
        Owner owner = new Owner(id, translator, new TranslatorChannelImpl(() -> capabilities, () -> additiveLayers));
        owners.put(id, owner);
        activate(owner);
    }

    private void activate(Owner owner) {
        Registrar registrar = new Registrar(owner);
        try {
            if (!owner.translator.supportedApi().contains(VoxGlintApi.API_VERSION)) {
                owner.status = Status.INCOMPATIBLE;
                return;
            }
            owner.translator.register(registrar);
            for (var entry : registrar.claims.entrySet()) {
                List<Binding> candidates = claims.computeIfAbsent(entry.getKey(), ignored -> new ArrayList<>());
                candidates.add(entry.getValue());
                candidates.sort(CLAIM_ORDER);
            }
            worlds.addAll(registrar.worlds);
            hooks.addAll(registrar.hooks);
            owner.registered = true;
            owner.status = Status.ACTIVE;
        } catch (OutOfMemoryError fatal) {
            throw fatal;
        } catch (Throwable failure) {
            owner.resetCallbacks.clear();
            owner.channel.clear();
            fail(owner, failure);
        } finally {
            registrar.open = false;
        }
    }

    public record Source(Kind kind, String typeId, Object nativeSource, Object key, int scene,
                         double x, double y, double z, float partialTick) {}

    /** Binding scopes include the source and registration, so different mods may reuse local IDs. */
    public record Scope(String translatorId, int bindingId, Kind kind, Object sourceKey) {}
    public record Part(Scope scope, int localId, String name, Model model, PartPose pose, Visibility visibility,
                       boolean forceShadow) {}
    public record Lamp(Scope scope, Light light) {}
    /** One successful callback is one resource dependency group, even if it emitted nothing. */
    public record Submission(Scope scope, List<Part> parts, List<Lamp> lights) {}
    public enum IssueKind { CALLBACK_EXCEPTION, CALLBACK_BACKOFF, CAPABILITY_MISSING, OUTPUT_BUDGET }
    public record Issue(String translatorId, boolean claim, IssueKind kind, String detail) {}
    public record Capture(Submission claim, List<Submission> additions, List<Issue> issues) {
        public int partCount() {
            int count = claim == null ? 0 : claim.parts.size();
            for (var extra : additions) count += extra.parts.size();
            return count;
        }
        public int lightCount() {
            int count = claim == null ? 0 : claim.lights.size();
            for (var extra : additions) count += extra.lights.size();
            return count;
        }
    }

    public synchronized void beginFrame() {
        dispatching = true;
        for (Owner owner : owners.values()) {
            owner.frameNanos = 0;
            owner.activeInstances = 0;
            owner.activeLights = 0;
            if (owner.status == Status.BACKOFF && nanoTime.getAsLong() - owner.retryAt >= 0) {
                if (owner.registered) owner.status = Status.ACTIVE;
                else activate(owner);
            }
        }
    }

    public synchronized void endFrame() {
        dispatching = false;
        for (Owner owner : owners.values()) {
            double micros = owner.frameNanos / 1000.0;
            owner.emaMicros = 0.1 * micros + 0.9 * owner.emaMicros;
            owner.peakMicros = Math.max(owner.peakMicros, micros);
        }
    }

    public synchronized boolean hasObjectCallbacks() { return !claims.isEmpty() || !hooks.isEmpty(); }

    public synchronized boolean observes(Kind kind, String typeId) {
        return hasActiveHooks() || hasClaim(kind, typeId);
    }

    public synchronized boolean hasClaim(Kind kind, String typeId) {
        for (Binding binding : claims.getOrDefault(new ClaimKey(kind, typeId), List.of())) {
            if (binding.owner.status != Status.DISABLED) return true;
        }
        return false;
    }

    public synchronized boolean hasActiveHooks() {
        for (Binding hook : hooks) if (hook.active()) return true;
        return false;
    }

    public synchronized boolean hasActiveClaim(Kind kind, String typeId) {
        for (Binding binding : claims.getOrDefault(new ClaimKey(kind, typeId), List.of())) {
            if (binding.active()) return true;
        }
        return false;
    }

    public synchronized Capture capture(Source source) {
        Submission claim = null;
        List<Issue> issues = new ArrayList<>();
        if (source.kind != Kind.WORLD) {
            for (Binding binding : claims.getOrDefault(new ClaimKey(source.kind, source.typeId), List.of())) {
                claim = invoke(binding, source, true, issues);
                if (claim != null) break;
            }
        }
        List<Submission> additions = new ArrayList<>();
        for (Binding binding : source.kind == Kind.WORLD ? worlds : hooks) {
            // A general hook has no declared target. Report its exception where it happens only.
            if (!binding.active()) continue;
            Submission output = invoke(binding, source, false, issues);
            if (output != null && (!output.parts.isEmpty() || !output.lights.isEmpty())) additions.add(output);
        }
        return new Capture(claim, additions, issues);
    }

    private Submission invoke(Binding binding, Source source, boolean claim, List<Issue> issues) {
        Owner owner = binding.owner;
        if (!binding.active()) {
            if (owner.status == Status.BACKOFF) {
                issues.add(new Issue(owner.id, claim, IssueKind.CALLBACK_BACKOFF, owner.lastFailure));
            }
            return null;
        }
        long start = nanoTime.getAsLong();
        var scope = new Scope(owner.id, binding.id, source.kind, source.key);
        var output = new Output(owner.channel, scope);
        try {
            binding.handler.attach(new Translator.Context(owner.channel, source.kind, source.typeId, source.nativeSource,
                    source.key, source.scene, source.x, source.y, source.z, source.partialTick), output);
            return new Submission(scope, output.parts, output.lights);
        } catch (OutputUnavailable unavailable) {
            issues.add(new Issue(owner.id, claim, unavailable.kind, unavailable.getMessage()));
            return null;
        } catch (OutOfMemoryError fatal) {
            throw fatal;
        } catch (Throwable failure) {
            fail(owner, failure);
            issues.add(new Issue(owner.id, claim, IssueKind.CALLBACK_EXCEPTION, owner.lastFailure));
            return null;
        } finally {
            output.close();
            owner.frameNanos += Math.max(0, nanoTime.getAsLong() - start);
        }
    }

    public synchronized void countInstance(Scope scope) { owners.get(scope.translatorId).activeInstances++; }
    public synchronized void countLight(Scope scope) { owners.get(scope.translatorId).activeLights++; }

    private void fail(Owner owner, Throwable failure) {
        rethrowWrappedOutOfMemory(failure);
        int seconds = BACKOFF_SECONDS[(int) Math.min(owner.totalErrors, BACKOFF_SECONDS.length - 1)];
        owner.totalErrors++;
        owner.lastFailure = failure.getClass().getName();
        owner.status = Status.BACKOFF;
        owner.retryAt = nanoTime.getAsLong() + seconds * 1_000_000_000L;
        LOGGER.warn("VoxGlint translator {} failed, retry in {}s", owner.id, seconds, failure);
    }

    public synchronized boolean retry(String id) {
        Owner owner = owners.get(id);
        if (owner == null || owner.status != Status.BACKOFF) return false;
        owner.retryAt = nanoTime.getAsLong();
        return true;
    }

    public synchronized boolean disable(String id) {
        Owner owner = owners.get(id);
        if (owner == null || dispatching || owner.status != Status.ACTIVE) return false;
        owner.status = Status.DISABLED;
        return true;
    }

    public record Declaration(String kind, String type, int priority, int order) {}

    public synchronized Map<String, List<Declaration>> claimDeclarations() {
        Map<String, List<Declaration>> snapshot = new LinkedHashMap<>();
        owners.keySet().forEach(id -> snapshot.put(id, new ArrayList<>()));
        claims.forEach((key, candidates) -> {
            for (int i = 0; i < candidates.size(); i++) {
                Binding binding = candidates.get(i);
                snapshot.get(binding.owner.id).add(new Declaration(key.kind.name(), key.type, binding.priority, i + 1));
            }
        });
        snapshot.replaceAll((id, entries) -> List.copyOf(entries));
        return Collections.unmodifiableMap(snapshot);
    }

    public synchronized List<TranslatorDiagnosticsSnapshot> diagnostics() {
        long now = nanoTime.getAsLong();
        return owners.values().stream().map(owner -> new TranslatorDiagnosticsSnapshot(owner.id, owner.status,
                owner.emaMicros, owner.peakMicros, owner.totalErrors, owner.activeInstances, owner.activeLights,
                owner.status == Status.BACKOFF ? Math.max(0, BridgeMath.ceilDiv(owner.retryAt - now, 1_000_000_000L)) : 0)).toList();
    }

    public synchronized void resetWorld() {
        for (Owner owner : owners.values()) {
            owner.activeInstances = owner.activeLights = 0;
            if (!owner.registered || owner.status == Status.DISABLED) continue;
            for (Translator translator : owner.resetCallbacks) {
                try {
                    translator.onWorldReset(owner.channel);
                } catch (OutOfMemoryError fatal) {
                    throw fatal;
                } catch (Throwable failure) {
                    fail(owner, failure);
                    break;
                }
            }
        }
    }

    public synchronized boolean owns(DynamicTexture texture) {
        return owners.values().stream().anyMatch(owner -> owner.channel.owns(texture));
    }

    /** Transform the part once, even when its callback supplies the full 256-light budget. */
    public static boolean enclosesAnyLight(Part part, List<Lamp> lamps) {
        if (lamps.isEmpty()) return false;
        var vertices = part.model.mesh().vertices();
        if (vertices.isEmpty()) return false;
        double minX = Double.POSITIVE_INFINITY, minY = Double.POSITIVE_INFINITY, minZ = Double.POSITIVE_INFINITY;
        double maxX = Double.NEGATIVE_INFINITY, maxY = Double.NEGATIVE_INFINITY, maxZ = Double.NEGATIVE_INFINITY;
        for (var v : vertices) {
            var p = v.position();
            double[] world = part.pose.transform(p.x(), p.y(), p.z());
            minX = Math.min(minX, world[0]);
            minY = Math.min(minY, world[1]);
            minZ = Math.min(minZ, world[2]);
            maxX = Math.max(maxX, world[0]);
            maxY = Math.max(maxY, world[1]);
            maxZ = Math.max(maxZ, world[2]);
        }
        double span = Math.max(maxX - minX, Math.max(maxY - minY, maxZ - minZ));
        if (span > 4.0) return false;
        for (Lamp lamp : lamps) {
            Light light = lamp.light();
            if (span > light.radiusBlocks() * 2.0) continue;
            double margin = Math.max(0.05, light.sourceRadiusCm() / 100.0);
            if (light.x() >= minX - margin && light.x() <= maxX + margin
                    && light.y() >= minY - margin && light.y() <= maxY + margin
                    && light.z() >= minZ - margin && light.z() <= maxZ + margin) return true;
        }
        return false;
    }

    private record ClaimKey(Kind kind, String type) {}
    private record Binding(Owner owner, int id, int priority, PartHook handler) {
        boolean active() { return owner.status == Status.ACTIVE; }
    }

    private static final class Owner {
        final String id;
        final VoxGlintTranslator translator;
        final TranslatorChannelImpl channel;
        final Set<Translator> resetCallbacks = Collections.newSetFromMap(new IdentityHashMap<>());
        Status status = Status.BACKOFF;
        boolean registered;
        String lastFailure = "";
        long totalErrors, retryAt, frameNanos;
        double emaMicros, peakMicros;
        int activeInstances, activeLights;

        Owner(String id, VoxGlintTranslator translator, TranslatorChannelImpl channel) {
            this.id = id;
            this.translator = translator;
            this.channel = channel;
        }
    }

    private static final class OutputUnavailable extends RuntimeException {
        final IssueKind kind;
        OutputUnavailable(IssueKind kind, String detail) {
            super(detail, null, false, false);
            this.kind = kind;
        }
    }

    private final class Registrar implements VoxGlintRegistrar {
        final Owner owner;
        final Map<ClaimKey, Binding> claims = new HashMap<>();
        final List<Binding> worlds = new ArrayList<>(), hooks = new ArrayList<>();
        final Thread thread = Thread.currentThread();
        boolean open = true;
        Registrar(Owner owner) { this.owner = owner; }
        public VoxGlintApi.Capabilities capabilities() { return capabilities; }
        public Channel channel() { return owner.channel; }
        public void claimEntity(String typeId, int priority, Translator translator) {
            claim(Kind.ENTITY, typeId, priority, translator);
        }
        public void claimBlockEntity(String typeId, int priority, Translator translator) {
            claim(Kind.BLOCK_ENTITY, typeId, priority, translator);
        }
        private void claim(Kind kind, String typeId, int priority, Translator translator) {
            checkOpen();
            if (!typeId.matches("[a-z0-9_.-]+:[a-z0-9_./-]+")) throw new IllegalArgumentException("Invalid claim type " + typeId);
            if (claims.putIfAbsent(new ClaimKey(kind, typeId), bind(priority, translator)) != null) {
                throw new IllegalArgumentException("Duplicate claim " + typeId);
            }
        }
        public void registerWorldTranslator(Translator translator) {
            checkOpen();
            worlds.add(bind(0, translator));
        }
        public void registerPartHook(PartHook hook) {
            checkOpen();
            hooks.add(new Binding(owner, ++nextBinding, 0, Objects.requireNonNull(hook)));
        }
        private Binding bind(int priority, Translator translator) {
            owner.resetCallbacks.add(Objects.requireNonNull(translator));
            return new Binding(owner, ++nextBinding, priority, translator::translate);
        }
        private void checkOpen() {
            if (thread != Thread.currentThread() || !open) throw new IllegalStateException("Registration has closed");
        }
    }

    private static final class Output implements Translator.FrameOutput {
        final TranslatorChannelImpl channel;
        final Scope scope;
        final List<Part> parts = new ArrayList<>();
        final List<Lamp> lights = new ArrayList<>();
        final Set<Integer> instanceIds = new HashSet<>(), lightIds = new HashSet<>();
        final Thread thread = Thread.currentThread();
        boolean open = true;
        Output(TranslatorChannelImpl channel, Scope scope) { this.channel = channel; this.scope = scope; }

        public void model(int localId, Model model, PartPose pose, Visibility visibility, boolean forceShadow) {
            claimInstance(localId);
            addPart(localId, "", model, pose, visibility, forceShadow);
        }
        public void rig(int localId, RigInstance instance) {
            claimInstance(localId);
            channel.requireRig(instance.rig());
            instance.rig().parts().forEach((name, model) -> addPart(localId, name, model,
                    instance.root().compose(instance.poses().getOrDefault(name, PartPose.IDENTITY)), instance.visibility(), false));
        }
        private void addPart(int id, String name, Model model, PartPose pose, Visibility visibility, boolean forceShadow) {
            Objects.requireNonNull(visibility);
            channel.requireModel(model);
            Objects.requireNonNull(pose);
            if (visibility == Visibility.HIDDEN) return;
            checkTexture(model.material().texture());
            if (channel.supportsAdditiveLayers()) checkTexture(model.additive());
            if (parts.size() >= channel.capabilities().maxWorldInstances()) {
                throw new OutputUnavailable(IssueKind.OUTPUT_BUDGET, "callback instance limit");
            }
            if (pose.scale() > channel.capabilities().maxScale()) {
                throw new OutputUnavailable(IssueKind.CAPABILITY_MISSING, "extended dynamic scale");
            }
            parts.add(new Part(scope, id, name, model, pose, visibility, forceShadow));
        }
        private void checkTexture(Material.TextureSource source) {
            if (source instanceof Material.Dynamic dynamic && !channel.capabilities().extendedAtlas()) {
                var texture = dynamic.texture();
                if (texture.width() > 8192 || texture.height() > 8192
                        || (long) texture.width() * texture.height() > 4096L * 1024) {
                    throw new OutputUnavailable(IssueKind.CAPABILITY_MISSING, "extended managed texture limits");
                }
            }
        }
        public void light(Light light) {
            checkOpen();
            if (!lightIds.add(light.localId())) throw new IllegalArgumentException("Duplicate light ID");
            if (lights.size() >= 256) throw new OutputUnavailable(IssueKind.OUTPUT_BUDGET, "callback light limit");
            lights.add(new Lamp(scope, light));
        }
        private void claimInstance(int id) {
            checkOpen();
            if (id == 0 || !instanceIds.add(id)) throw new IllegalArgumentException("Zero or duplicate instance ID");
        }
        private void checkOpen() {
            if (thread != Thread.currentThread() || !open) throw new IllegalStateException("Frame output has closed");
        }
        void close() { open = false; }
    }
}
