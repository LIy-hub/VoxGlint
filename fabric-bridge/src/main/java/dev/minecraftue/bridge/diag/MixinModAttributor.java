package dev.minecraftue.bridge.diag;

import jdk.jfr.consumer.RecordedStackTrace;
import jdk.jfr.consumer.RecordingFile;
import net.fabricmc.loader.api.FabricLoader;

import java.io.IOException;
import java.net.JarURLConnection;
import java.net.URL;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Pattern;

public final class MixinModAttributor {
    private static final Pattern MIXIN = Pattern.compile(
            "^(?:handler|redirect|modifyArg|modifyArgs|modifyVariable|constant|wrapOperation|wrapWithCondition|modifyExpressionValue|modifyReturnValue|modifyReceiver|wrapMethod|modifyConstant)\\$[a-zA-Z]{3}[0-9a-fA-F]+\\$([^$]+)\\$.+$");
    private final Set<String> mods;
    private final Map<String, String> packages;
    private final Map<Path, String> codeSources;
    private final ClassLoader loader;
    private final Map<String, String> sourceCache = new HashMap<>();
    private final Map<String, Attribution> methodCache = new HashMap<>();
    private final Map<String, Stats> statistics = new HashMap<>();
    private long samples;

    public record Frame(String className, String method, String descriptor, Path codeSource) {}
    public record Attribution(String mod, String layer) {}
    public record MethodCount(String method, String layer, long exclusive, long inclusive) {}
    public record ModCount(String mod, long exclusive, long inclusive, List<MethodCount> topMethods) {}
    public record Report(long samples, List<ModCount> mods) {}

    public MixinModAttributor(Set<String> mods, Map<String, String> packages,
                             Map<Path, String> codeSources, ClassLoader loader) {
        this.mods = Set.copyOf(mods);
        this.packages = Map.copyOf(packages);
        this.codeSources = new HashMap<>();
        codeSources.forEach((path, mod) -> this.codeSources.put(path.toAbsolutePath().normalize(), mod));
        this.loader = loader;
    }

    public static MixinModAttributor fabric() {
        Set<String> mods = new HashSet<>();
        Map<Path, String> paths = new HashMap<>();
        Set<Path> shared = new HashSet<>();
        for (var mod : FabricLoader.getInstance().getAllMods()) {
            String id = mod.getMetadata().getId();
            mods.add(id);
            for (Path root : mod.getRootPaths()) {
                var uri = root.toUri();
                try {
                    Path path = "jar".equals(uri.getScheme())
                            ? Path.of(java.net.URI.create(uri.getRawSchemeSpecificPart().split("!/", 2)[0]))
                            : root;
                    String old = paths.putIfAbsent(path, id);
                    if (old != null && !old.equals(id)) shared.add(path);
                } catch (IllegalArgumentException | java.nio.file.FileSystemNotFoundException unsupported) {
                    // Some Fabric roots use a virtual filesystem. Class resource lookup can still resolve other roots.
                }
            }
        }
        shared.forEach(paths::remove);
        return new MixinModAttributor(mods, Map.of("dev.minecraftue", "minecraft_ue_bridge"),
                paths, MixinModAttributor.class.getClassLoader());
    }

    public Attribution attribute(Frame frame) {
        if (frame.method.startsWith("minecraftUe$")) return new Attribution("minecraft_ue_bridge", "voxglint-mixin");
        var match = MIXIN.matcher(frame.method);
        if (match.matches()) {
            String tag = canonical(match.group(1));
            List<String> matches = mods.stream().filter(id -> canonical(id).equals(tag)).toList();
            if (matches.size() == 1) return new Attribution(matches.get(0), "mixin");
            return new Attribution("unresolved-mixin:" + match.group(1), "mixin");
        }
        if (frame.codeSource != null) {
            String mod = codeSources.get(frame.codeSource.toAbsolutePath().normalize());
            if (mod != null) return new Attribution(mod, "code-source");
        }
        if (loader != null) {
            String mod = sourceCache.computeIfAbsent(frame.className, this::resourceOwner);
            if (!mod.isEmpty()) return new Attribution(mod, "code-source");
        }
        String prefix = packages.keySet().stream()
                .filter(key -> frame.className.equals(key) || frame.className.startsWith(key + "."))
                .max(Comparator.comparingInt(String::length)).orElse(null);
        return prefix == null ? new Attribution("unattributed", "unknown")
                : new Attribution(packages.get(prefix), "package");
    }

    private String resourceOwner(String name) {
        String resource = name.replace('.', '/') + ".class";
        URL url = loader.getResource(resource);
        if (url == null) return "";
        try {
            Path path;
            if (url.openConnection() instanceof JarURLConnection jar) {
                path = Path.of(jar.getJarFileURL().toURI());
            } else if ("file".equals(url.getProtocol())) {
                path = Path.of(url.toURI());
                for (int i = 0; i < resource.split("/").length; i++) path = path.getParent();
            } else return "";
            return codeSources.getOrDefault(path.toAbsolutePath().normalize(), "");
        } catch (IOException | java.net.URISyntaxException | IllegalArgumentException unavailable) {
            return "";
        }
    }

    private static String canonical(String id) {
        return id.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9]", "");
    }

    public void addSample(List<Frame> frames) {
        if (frames.isEmpty()) return;
        samples++;
        Set<String> seenMods = new HashSet<>();
        Set<String> seenMethods = new HashSet<>();
        boolean top = true;
        for (Frame frame : frames) {
            String name = frame.className + "." + frame.method + frame.descriptor;
            Attribution owner = methodCache.computeIfAbsent(name, key -> attribute(frame));
            Stats mod = statistics.computeIfAbsent(owner.mod, key -> new Stats());
            if (seenMods.add(owner.mod)) mod.inclusive++;
            if (seenMethods.add(name)) {
                Counts method = mod.methods.computeIfAbsent(name, key -> new Counts(owner.layer));
                method.inclusive++;
                if (top) method.exclusive++;
            }
            if (top) mod.exclusive++;
            top = false;
        }
    }

    public void read(Path recording) throws IOException {
        try (var file = new RecordingFile(recording)) {
            while (file.hasMoreEvents()) {
                var event = file.readEvent();
                String type = event.getEventType().getName();
                if (!type.equals("jdk.ExecutionSample") && !type.equals("jdk.NativeMethodSample")) continue;
                RecordedStackTrace stack = event.getStackTrace();
                if (stack == null) continue;
                List<Frame> frames = new ArrayList<>();
                for (var frame : stack.getFrames()) {
                    var method = frame.getMethod();
                    frames.add(new Frame(method.getType().getName(), method.getName(), method.getDescriptor(), null));
                }
                addSample(frames);
            }
        }
    }

    public Report report() {
        return new Report(samples, statistics.entrySet().stream().map(entry -> {
            Stats stats = entry.getValue();
            var top = stats.methods.entrySet().stream()
                    .map(e -> new MethodCount(e.getKey(), e.getValue().layer, e.getValue().exclusive, e.getValue().inclusive))
                    .sorted(Comparator.comparingLong(MethodCount::exclusive).reversed()
                            .thenComparing(Comparator.comparingLong(MethodCount::inclusive).reversed())
                            .thenComparing(MethodCount::method)).limit(10).toList();
            return new ModCount(entry.getKey(), stats.exclusive, stats.inclusive, top);
        }).sorted(Comparator.comparingLong(ModCount::exclusive).reversed()
                .thenComparing(Comparator.comparingLong(ModCount::inclusive).reversed())
                .thenComparing(ModCount::mod)).toList());
    }

    private static final class Stats {
        long exclusive, inclusive;
        final Map<String, Counts> methods = new HashMap<>();
    }

    private static final class Counts {
        final String layer;
        long exclusive, inclusive;
        Counts(String layer) { this.layer = layer; }
    }
}
