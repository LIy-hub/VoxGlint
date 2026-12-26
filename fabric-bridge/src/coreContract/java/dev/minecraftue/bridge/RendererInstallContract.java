package dev.minecraftue.bridge;

import java.io.IOException;
import java.io.StringWriter;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Properties;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

public final class RendererInstallContract {
    private static final String PAKS = "MinecraftUEViewer/Content/Paks/";
    private static final String DLL = "Engine/Binaries/ThirdParty/test.dll";
    private static final List<String> CONTENTS = List.of(RendererInstaller.EXECUTABLE, DLL,
            PAKS + "global.utoc", PAKS + "global.ucas", PAKS + "MinecraftUEViewer-Windows.pak",
            PAKS + "MinecraftUEViewer-Windows.utoc", PAKS + "MinecraftUEViewer-Windows.ucas",
            "Licenses/Term \u00e9 #1 = notice.txt");
    private static final String PREFIX = RendererInstaller.MANUAL_DIRECTORY + "/";

    public static void main(String[] args) throws Exception {
        Path outputDirectory = Files.createDirectories(Path.of(args[0]));
        Path root = Files.createTempDirectory(outputDirectory, "renderer-install-");
        Path game = Files.createDirectory(root.resolve("Game Instance")).resolve(".");
        Path manual = Files.createDirectory(game.resolve(RendererInstaller.MANUAL_DIRECTORY));
        Path existing = Files.writeString(manual.resolve("keep.txt"), "manual files");
        RendererInstaller.Release packaged = RendererInstaller.RELEASE;
        require(packaged != null, "Renderer release metadata is missing");
        // Synthetic fixtures must not stand in for an explicitly pinned real release.
        Properties defaults = new Properties();
        defaults.setProperty("version", "1.2.3");
        defaults.setProperty("protocol", Integer.toString(packaged.protocol()));
        RendererInstaller.Release release = RendererInstaller.parseRelease(defaults);
        require(release.version().equals("1.2.3"), "Default renderer should match the Mod");

        Map<String, byte[]> contents = new LinkedHashMap<>();
        for (String file : CONTENTS) {
            contents.put(file, new byte[] {1});
        }
        byte[] manifest = manifest(release.version(), release.protocol(), contents);
        Path archive = archive(root.resolve("renderer.zip"), manifest, contents);
        Path target = RendererInstaller.installedDirectory(game, release);
        require(RendererInstaller.installedExecutable(game, release) == null, "Empty instance reported as installed");

        Path lockPath = Files.createDirectories(target.getParent()).resolve(release.version() + ".lock");
        try (var channel = FileChannel.open(lockPath, StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             var ignored = channel.lock()) {
            expectInstallFailure(game, release, archive, "already being installed");
        }

        RendererInstaller.install(game, release, archive, progress -> { });
        require(target.resolve(RendererInstaller.EXECUTABLE).equals(RendererInstaller.installedExecutable(game, release)),
                "Complete installation was not discoverable");
        RendererInstaller.install(game, release, root.resolve("unneeded.zip"), progress -> {
            throw new AssertionError("A valid installation should be reused");
        });

        Properties patch = new Properties();
        patch.putAll(defaults);
        patch.setProperty("version", "1.2.4");
        require(RendererInstaller.installedExecutable(game, RendererInstaller.parseRelease(patch)) == null,
                "Matching protocol alone must not select a different renderer");
        patch.setProperty("rendererVersion", release.version());
        expectInvalidRelease(patch);
        patch.setProperty("manifestSha256", HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(manifest)));
        RendererInstaller.Release pinned = RendererInstaller.parseRelease(patch);
        require(target.resolve(RendererInstaller.EXECUTABLE).equals(RendererInstaller.installedExecutable(game, pinned)),
                "Explicitly paired renderer was not reused");
        patch.setProperty("rendererVersion", "1.2.*");
        expectInvalidRelease(patch);
        patch.setProperty("rendererVersion", release.version());
        patch.setProperty("manifestSha256", "0".repeat(64));
        RendererInstaller.Release wrongBuild = RendererInstaller.parseRelease(patch);
        require(RendererInstaller.installedExecutable(game, wrongBuild) == null, "Manifest pin was ignored at startup");
        expectInstallFailure(game, wrongBuild, archive, "manifest SHA-256");
        patch.setProperty("manifestSha256", "invalid");
        expectInvalidRelease(patch);

        Files.delete(target.resolve(DLL));
        require(RendererInstaller.installedExecutable(game, release) == null, "Missing DLL was not detected");
        expectInstallFailure(game, release, archive(root.resolve("no-manifest.zip"), null, contents), "no VoxGlint");
        expectInstallFailure(game, release, archive(root.resolve("old.zip"), manifest("0.29.1", 29, contents), contents),
                "0.29.1 (protocol 29)");
        expectInstallFailure(game, release, archive(root.resolve("wrong-protocol.zip"),
                manifest(release.version(), 29, contents), contents), "protocol 29");
        contents.put(DLL, new byte[] {2});
        expectInstallFailure(game, release, archive(root.resolve("corrupt.zip"), manifest, contents), "SHA-256");
        contents.put("unlisted.txt", new byte[] {1});
        expectInstallFailure(game, release, archive(root.resolve("unlisted.zip"), manifest, contents), "differ");
        contents.remove("unlisted.txt");
        contents.put("../escaped.txt", new byte[] {1});
        expectInstallFailure(game, release, archive(root.resolve("escape.zip"), manifest, contents), "Unsafe");
        require(!Files.exists(game.resolve("escaped.txt")), "An archive wrote outside the staging directory");
        require(Files.isRegularFile(target.resolve(RendererInstaller.EXECUTABLE)) && !Files.exists(target.resolve(DLL)),
                "An invalid archive changed the existing installation");
        try (var children = Files.list(target.getParent())) {
            require(children.noneMatch(path -> path.getFileName().toString().startsWith(".install-")),
                    "A failed installation left staging files");
        }

        RendererInstaller.install(game, pinned, archive, progress -> { });
        require(RendererInstaller.installedExecutable(game, release) != null, "A valid archive did not repair the renderer");
        require("manual files".equals(Files.readString(existing)), "The manual renderer directory was touched");
        System.out.println("RendererInstallContract OK (manifest, exact pair, protocol, SHA-256, isolation, lock, repair)");

        if (args.length == 3) {
            Path zip = Path.of(args[1]);
            Path gameDirectory = Path.of(args[2]);
            require(Files.isRegularFile(zip) && (Files.isDirectory(gameDirectory) || Files.notExists(gameDirectory)),
                    "Pass a renderer ZIP and a game directory");
            Path installed = RendererInstaller.installedExecutable(gameDirectory, packaged);
            require(installed == null, "The test directory already contains a complete renderer");
            RendererInstaller.install(gameDirectory, packaged, zip, progress -> { });
            installed = RendererInstaller.installedExecutable(gameDirectory, packaged);
            require(installed != null, "The real renderer ZIP did not install");
            System.out.println("Installed renderer " + packaged.version() + " executable: " + installed);
        }
    }

    private static void expectInvalidRelease(Properties properties) {
        try {
            RendererInstaller.parseRelease(properties);
        } catch (IllegalArgumentException expected) {
            return;
        }
        throw new AssertionError("Invalid renderer pairing accepted");
    }

    private static byte[] manifest(String version, int protocol, Map<String, byte[]> contents) throws Exception {
        Properties properties = new Properties();
        properties.setProperty("schema", "1");
        properties.setProperty("version", version);
        properties.setProperty("protocol", Integer.toString(protocol));
        properties.setProperty("platform", "windows-x64");
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        for (var entry : contents.entrySet()) {
            byte[] bytes = entry.getValue();
            properties.setProperty("file." + entry.getKey(), bytes.length + ":" + HexFormat.of().formatHex(digest.digest(bytes)));
        }
        StringWriter output = new StringWriter();
        properties.store(output, null);
        return output.toString().getBytes(StandardCharsets.UTF_8);
    }

    private static Path archive(Path path, byte[] manifest, Map<String, byte[]> contents) throws IOException {
        try (ZipOutputStream zip = new ZipOutputStream(Files.newOutputStream(path))) {
            zip.putNextEntry(new ZipEntry(PREFIX));
            zip.closeEntry();
            if (manifest != null) {
                write(zip, RendererInstaller.MANIFEST_NAME, manifest);
            }
            for (var entry : contents.entrySet()) {
                write(zip, entry.getKey(), entry.getValue());
            }
        }
        return path;
    }

    private static void write(ZipOutputStream zip, String name, byte[] bytes) throws IOException {
        zip.putNextEntry(new ZipEntry(PREFIX + name));
        zip.write(bytes);
        zip.closeEntry();
    }

    private static void expectInstallFailure(Path game, RendererInstaller.Release release, Path archive, String text)
            throws IOException {
        try {
            RendererInstaller.install(game, release, archive, progress -> { });
        } catch (IOException failure) {
            require(failure.getMessage().contains(text), "Unexpected installation failure: " + failure);
            return;
        }
        throw new AssertionError("Invalid installation unexpectedly succeeded");
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }
}
