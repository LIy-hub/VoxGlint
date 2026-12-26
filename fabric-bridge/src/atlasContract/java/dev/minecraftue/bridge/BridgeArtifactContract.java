package dev.minecraftue.bridge;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Properties;
import java.util.jar.JarFile;

/** Inspect the distributable, including Loom's production remap, independently of the dev client classpath. */
public final class BridgeArtifactContract {
    public static void main(String[] args) throws IOException {
        String minecraft = args[0], version = args[1], loader = args[2], java = args[3], namespace = args[4];
        String protocol = Integer.toString(BridgeWire.VERSION);
        try (var jar = new JarFile(args[5])) {
            var manifest = jar.getManifest().getMainAttributes();
            equal("Loom game", minecraft, manifest.getValue("Fabric-Minecraft-Version"));
            equal("mapping namespace", namespace, manifest.getValue("Fabric-Mapping-Namespace"));
            equal("protocol", protocol, manifest.getValue("VoxGlint-Protocol"));
            equal("bridge release", version, manifest.getValue("Implementation-Version"));
            var wordmark = jar.getJarEntry(WordmarkAsset.BUNDLED);
            if (wordmark == null) throw new AssertionError("Bundled loading wordmark missing");
            try (var input = jar.getInputStream(wordmark)) {
                var image = javax.imageio.ImageIO.read(input);
                if (image == null || image.getWidth() != WordmarkAsset.TEXTURE_WIDTH
                        || image.getHeight() != WordmarkAsset.TEXTURE_HEIGHT || !image.getColorModel().hasAlpha()) {
                    throw new AssertionError("Invalid bundled loading wordmark");
                }
            }
            var mod = json(jar, "fabric.mod.json");
            var depends = mod.getAsJsonObject("depends");
            equal("mod release", version, mod.get("version").getAsString());
            equal("game dependency", minecraft, depends.get("minecraft").getAsString());
            equal("loader dependency", ">=" + loader, depends.get("fabricloader").getAsString());
            equal("runtime dependency", ">=" + java, depends.get("java").getAsString());
            String widener = mod.get("accessWidener").getAsString();
            try (var input = jar.getInputStream(jar.getJarEntry(widener))) {
                String header = new String(input.readNBytes(64), StandardCharsets.UTF_8).lines().findFirst().orElseThrow();
                equal("access widener", "accessWidener v2 " + namespace, header.trim().replaceAll("\\s+", " "));
            }
            var renderer = new Properties();
            try (var input = jar.getInputStream(jar.getJarEntry("assets/minecraft_ue_bridge/renderer-release.properties"))) {
                renderer.load(input);
            }
            var pair = RendererInstaller.parseRelease(renderer);
            if (!RendererInstaller.RELEASE.equals(pair)) throw new AssertionError("Packaged renderer pairing changed");
            equal("renderer metadata", version, pair.modVersion());
            equal("renderer protocol", protocol, Integer.toString(pair.protocol()));
            var mixins = new HashSet<String>();
            for (var entry : mod.getAsJsonArray("mixins")) {
                String name = entry.getAsString();
                var config = json(jar, name);
                equal(name, "JAVA_" + java, config.get("compatibilityLevel").getAsString());
                for (var mixin : config.getAsJsonArray("client")) {
                    String type = config.get("package").getAsString() + "." + mixin.getAsString();
                    if (!mixins.add(type)) throw new AssertionError("Duplicate packaged mixin " + type);
                    classLevel(jar, type, Integer.parseInt(java));
                }
            }
            classLevel(jar, "dev.minecraftue.bridge.BridgeWire", 17);
            classLevel(jar, "dev.minecraftue.api.VoxGlintApi", 17);
            System.out.printf("Minecraft %s distribution OK (%s, Java %s, Loader %s, %d mixins, renderer %s, v%s)%n",
                    minecraft, namespace, java, loader, mixins.size(), pair.version(), protocol);
        }
    }

    private static void classLevel(JarFile jar, String name, int release) throws IOException {
        var entry = jar.getJarEntry(name.replace('.', '/') + ".class");
        if (entry == null) throw new AssertionError("Missing class " + name);
        try (var input = new DataInputStream(jar.getInputStream(entry))) {
            if (input.readInt() != 0xcafebabe || input.readUnsignedShort() != 0 || input.readUnsignedShort() != 44 + release) {
                throw new AssertionError(name + " must be a Java " + release + " class without preview flags");
            }
        }
    }

    private static JsonObject json(JarFile jar, String name) throws IOException {
        try (var input = new InputStreamReader(jar.getInputStream(jar.getJarEntry(name)), StandardCharsets.UTF_8)) {
            return JsonParser.parseReader(input).getAsJsonObject();
        }
    }

    private static void equal(String field, String expected, String actual) {
        if (!expected.equals(actual)) throw new AssertionError(field + " expected " + expected + ", got " + actual);
    }
}
