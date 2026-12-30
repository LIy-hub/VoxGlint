package dev.minecraftue.bridge;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URI;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.AccessDeniedException;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.InvalidPathException;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HashMap;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Properties;
import java.util.function.Consumer;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

final class RendererInstaller {
    private static final System.Logger LOGGER = System.getLogger(RendererInstaller.class.getName());
    static final String MANUAL_DIRECTORY = "minecraftue-renderer";
    static final String EXECUTABLE = "MinecraftUEViewer/Binaries/Win64/MinecraftUEViewer-Win64-Shipping.exe";
    private static final String INSTALL_DIRECTORY = "voxglint-renderers";
    static final String MANIFEST_NAME = "voxglint-renderer-manifest.properties";
    private static final int MAX_MANIFEST_BYTES = 2 * 1024 * 1024;
    private static final String PLATFORM = "windows-x64";
    private static final Pattern WINDOWS_DEVICE = Pattern.compile(
            "(?i)(?:CON|PRN|AUX|NUL|COM[1-9\u00b9\u00b2\u00b3]|LPT[1-9\u00b9\u00b2\u00b3])(?:\\..*)?");
    private static final String FILE_KEY = "file.";
    private static final String PAKS = "MinecraftUEViewer/Content/Paks/";
    private static final List<String> REQUIRED_FILES = List.of(EXECUTABLE,
            PAKS + "global.utoc", PAKS + "global.ucas", PAKS + "MinecraftUEViewer-Windows.pak",
            PAKS + "MinecraftUEViewer-Windows.utoc", PAKS + "MinecraftUEViewer-Windows.ucas");
    static final Release RELEASE = readRelease();

    // The managed directory and ZIP must always match one exact renderer build.
    record Release(String modVersion, String version, int protocol, Download download, String manifestSha256) {
        Release {
            if (!validVersion(modVersion) || !validVersion(version) || protocol <= 0
                    || (manifestSha256 != null && !validHash(manifestSha256))
                    || (!version.equals(modVersion) && manifestSha256 == null)) {
                throw new IllegalArgumentException("Invalid renderer release metadata");
            }
        }
    }

    record Download(URI url, String sha256, long archiveBytes) {
        Download {
            if (!isHttps(url) || !validHash(sha256) || archiveBytes <= 0) {
                throw new IllegalArgumentException("Invalid renderer download metadata");
            }
        }
    }

    private record PackageFile(long bytes, String sha256) { }

    private record PackageManifest(Map<String, PackageFile> files, long bytes) { }

    private record PackageContents(Map<String, ZipEntry> files, ZipEntry manifest) { }

    static final class PackageMismatch extends IOException {
        final String version;
        final int protocol;

        PackageMismatch(Release release, String version, int protocol) {
            super("Renderer ZIP is " + version + " (protocol " + protocol + "); expected "
                    + release.version() + " (protocol " + release.protocol() + ")");
            this.version = version;
            this.protocol = protocol;
        }
    }

    static final class MissingManifest extends IOException {
        MissingManifest(Release release) {
            super("The selected ZIP has no VoxGlint renderer manifest; use the Windows renderer ZIP for "
                    + release.version());
        }
    }

    enum Phase { DOWNLOADING, VERIFYING, EXTRACTING }

    record Progress(Phase phase, int percent) { }

    private RendererInstaller() { }

    private static Release readRelease() {
        try (InputStream stream = RendererInstaller.class.getResourceAsStream(
                "/assets/minecraft_ue_bridge/renderer-release.properties")) {
            if (stream == null) {
                return null;
            }
            Properties properties = new Properties();
            properties.load(stream);
            return parseRelease(properties);
        } catch (IOException | IllegalArgumentException e) {
            LOGGER.log(System.Logger.Level.WARNING, "Could not load the VoxGlint renderer release", e);
            return null;
        }
    }

    static Release parseRelease(Properties properties) {
        String modVersion = properties.getProperty("version");
        String url = properties.getProperty("url");
        Download download = url == null ? null : new Download(URI.create(url),
                properties.getProperty("sha256"), Long.parseLong(properties.getProperty("archiveBytes")));
        return new Release(modVersion, properties.getProperty("rendererVersion", modVersion),
                Integer.parseInt(properties.getProperty("protocol")), download, properties.getProperty("manifestSha256"));
    }

    private static boolean validVersion(String version) {
        return version != null && version.matches("[0-9]{1,8}\\.[0-9]{1,8}\\.[0-9]{1,8}");
    }

    private static boolean validHash(String hash) {
        return hash != null && hash.matches("[0-9a-f]{64}");
    }

    static Path installedDirectory(Path gameDirectory, Release release) {
        return gameDirectory.toAbsolutePath().normalize().resolve(INSTALL_DIRECTORY).resolve(release.version());
    }

    static Path selectedExecutable(Path gameDirectory, Release release, String configured) {
        if (release == null) {
            return null;
        }
        Path instance = gameDirectory.toAbsolutePath().normalize();
        if (configured == null) {
            Path managed = installedExecutable(instance, release);
            return managed != null ? managed : packagedExecutable(instance.resolve(MANUAL_DIRECTORY), release);
        }

        Path directory = instance.resolve(configured).normalize();
        // An explicit development path can point to a raw UAT staging directory.
        // A present but invalid manifest must never be treated as an unsealed build.
        if (release.manifestSha256() == null && Files.notExists(directory.resolve(MANIFEST_NAME), LinkOption.NOFOLLOW_LINKS)) {
            Path executable = directory.resolve(EXECUTABLE);
            if (!Files.isRegularFile(executable)) {
                return null;
            }
            LOGGER.log(System.Logger.Level.WARNING,
                    "Explicit development renderer has no manifest. Version and protocol cannot be verified at {0}", directory);
            return executable;
        }
        return packagedExecutable(directory, release);
    }

    static Path installedExecutable(Path gameDirectory, Release release) {
        return release == null ? null : packagedExecutable(installedDirectory(gameDirectory, release), release);
    }

    private static Path packagedExecutable(Path directory, Release release) {
        Path manifestPath = directory.resolve(MANIFEST_NAME);
        if (!Files.isRegularFile(manifestPath, LinkOption.NOFOLLOW_LINKS)) {
            return null;
        }
        try (InputStream stream = Files.newInputStream(manifestPath)) {
            PackageManifest manifest = readManifest(readManifestBytes(stream), release, directory);
            for (var entry : manifest.files().entrySet()) {
                Path file = resolveEntry(directory, entry.getKey());
                if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS) || Files.size(file) != entry.getValue().bytes()) {
                    return null;
                }
            }
            return directory.resolve(EXECUTABLE);
        } catch (IOException | IllegalArgumentException e) {
            return null;
        }
    }

    static void install(Path gameDirectory, Release release, Path localArchive, Consumer<Progress> progress)
            throws IOException {
        Path target = installedDirectory(gameDirectory, release);
        Path parent = Files.createDirectories(target.getParent());
        Path lockPath = parent.resolve(release.version() + ".lock");
        try (FileChannel channel = FileChannel.open(lockPath, StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             FileLock lock = channel.tryLock()) {
            if (lock == null) {
                throw new IOException("Another Minecraft instance is installing this renderer");
            }
            if (installedExecutable(gameDirectory, release) != null) {
                return;
            }
            Path staging = Files.createTempDirectory(parent, ".install-");
            Path previous = staging.resolve("previous");
            try {
                Path archive = localArchive;
                if (archive == null) {
                    Download download = release.download();
                    if (download == null) {
                        throw new IOException("Select a local VoxGlint renderer ZIP for " + release.version());
                    }
                    if (Files.getFileStore(parent).getUsableSpace() < download.archiveBytes()) {
                        throw new IOException("Insufficient free space for the renderer ZIP");
                    }
                    archive = staging.resolve("renderer.zip");
                    download(download, archive, progress);
                }
                Path contents = Files.createDirectory(staging.resolve("renderer"));
                extract(archive, contents, release, progress);
                activate(contents, target, previous);
            } finally {
                // Preserve the old installation in staging if a Windows lock prevented restoring it.
                if (Files.exists(previous, LinkOption.NOFOLLOW_LINKS)) {
                    removeStaging(staging.resolve("renderer"));
                    removeStaging(staging.resolve("renderer.zip"));
                } else {
                    removeStaging(staging);
                }
            }
        } catch (OverlappingFileLockException e) {
            throw new IOException("This renderer is already being installed", e);
        }
    }

    private static void download(Download download, Path archive, Consumer<Progress> progress) throws IOException {
        URI url = download.url();
        for (int redirects = 0; redirects <= 5; redirects++) {
            HttpURLConnection connection = (HttpURLConnection) url.toURL().openConnection();
            try {
                connection.setInstanceFollowRedirects(false);
                connection.setConnectTimeout(15_000);
                connection.setReadTimeout(30_000);
                connection.setRequestProperty("User-Agent", "VoxGlint");
                int status = connection.getResponseCode();
                if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                    String location = connection.getHeaderField("Location");
                    if (location == null) {
                        throw new IOException("The renderer download redirect did not specify a destination");
                    }
                    url = url.resolve(location);
                    if (!isHttps(url)) {
                        throw new IOException("The renderer download requires an HTTPS destination");
                    }
                    continue;
                }
                if (status != HttpURLConnection.HTTP_OK) {
                    throw new IOException("Renderer download failed (HTTP " + status + ")");
                }
                long length = connection.getContentLengthLong();
                if (length >= 0 && length != download.archiveBytes()) {
                    throw new IOException("The download size differs from the pinned renderer release");
                }
                try (InputStream input = connection.getInputStream()) {
                    copyVerified(input, archive, new PackageFile(download.archiveBytes(), download.sha256()),
                            0, download.archiveBytes(), Phase.DOWNLOADING, progress);
                }
                return;
            } finally {
                connection.disconnect();
            }
        }
        throw new IOException("Too many redirects while downloading the renderer");
    }

    private static boolean isHttps(URI url) {
        return url != null && "https".equalsIgnoreCase(url.getScheme())
                && url.getHost() != null && url.getUserInfo() == null;
    }

    private static void copyVerified(InputStream input, Path outputFile, PackageFile file, long previous, long total,
                                     Phase phase, Consumer<Progress> progress) throws IOException {
        MessageDigest digest;
        try {
            digest = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
        long received = 0;
        int lastPercent = -1;
        byte[] buffer = new byte[128 * 1024];
        try (OutputStream output = Files.newOutputStream(outputFile, StandardOpenOption.CREATE_NEW)) {
            int count;
            while ((count = input.read(buffer)) != -1) {
                if (count > file.bytes() - received) {
                    throw new IOException("Renderer entry exceeds its declared size: " + outputFile.getFileName());
                }
                output.write(buffer, 0, count);
                digest.update(buffer, 0, count);
                received += count;
                int percent = (int) (100.0 * (previous + received) / total);
                if (percent != lastPercent) {
                    progress.accept(new Progress(phase, percent));
                    lastPercent = percent;
                }
            }
        }
        if (received != file.bytes()) {
            throw new IOException("Incomplete renderer file: " + outputFile.getFileName());
        }
        if (!file.sha256().equals(HexFormat.of().formatHex(digest.digest()))) {
            throw new IOException("Renderer SHA-256 verification failed: " + outputFile.getFileName());
        }
    }

    private static byte[] readManifestBytes(InputStream stream) throws IOException {
        byte[] bytes = stream.readNBytes(MAX_MANIFEST_BYTES + 1);
        if (bytes.length == 0 || bytes.length > MAX_MANIFEST_BYTES) {
            throw new IOException("Invalid VoxGlint renderer manifest size");
        }
        return bytes;
    }

    private static PackageManifest readManifest(byte[] bytes, Release release, Path directory) throws IOException {
        if (release.manifestSha256() != null) {
            try {
                byte[] digest = MessageDigest.getInstance("SHA-256").digest(bytes);
                if (!release.manifestSha256().equals(HexFormat.of().formatHex(digest))) {
                    throw new IOException("Renderer manifest SHA-256 differs from the build verified for this Mod");
                }
            } catch (NoSuchAlgorithmException e) {
                throw new AssertionError(e);
            }
        }
        Properties properties = new Properties() {
            @Override
            public synchronized Object put(Object key, Object value) {
                if (containsKey(key)) {
                    throw new IllegalArgumentException("Duplicate renderer manifest field");
                }
                return super.put(key, value);
            }
        };
        try {
            properties.load(new InputStreamReader(new ByteArrayInputStream(bytes), StandardCharsets.UTF_8));
            String version = properties.getProperty("version");
            int protocol = Integer.parseInt(properties.getProperty("protocol", ""));
            if (!"1".equals(properties.getProperty("schema")) || !PLATFORM.equals(properties.getProperty("platform"))
                    || !validVersion(version) || protocol <= 0) {
                throw new IOException("Invalid VoxGlint Windows renderer manifest");
            }
            if (!release.version().equals(version) || release.protocol() != protocol) {
                throw new PackageMismatch(release, version, protocol);
            }
            Map<String, PackageFile> files = new HashMap<>();
            long total = 0;
            for (String key : properties.stringPropertyNames()) {
                if (!key.startsWith(FILE_KEY)) {
                    continue;
                }
                String name = key.substring(FILE_KEY.length());
                resolveEntry(directory, name);
                String value = properties.getProperty(key);
                int separator = value.indexOf(':');
                if (name.equalsIgnoreCase(MANIFEST_NAME) || separator <= 0) {
                    throw new IOException("Invalid renderer manifest file: " + name);
                }
                long length = Long.parseLong(value.substring(0, separator));
                String sha256 = value.substring(separator + 1);
                if (length < 0 || !validHash(sha256)) {
                    throw new IOException("Invalid renderer manifest file: " + name);
                }
                total = Math.addExact(total, length);
                files.put(name, new PackageFile(length, sha256));
            }
            if (properties.size() != files.size() + 4 || REQUIRED_FILES.stream().anyMatch(file ->
                    !files.containsKey(file) || files.get(file).bytes() == 0)) {
                throw new IOException("The manifest is missing expected Windows renderer files");
            }
            return new PackageManifest(Map.copyOf(files), total);
        } catch (IllegalArgumentException | ArithmeticException e) {
            throw new IOException("Invalid VoxGlint renderer manifest", e);
        }
    }

    private static PackageContents listPackage(ZipFile zip, Path contents, Release release) throws IOException {
        String prefix = MANUAL_DIRECTORY + "/";
        Map<String, ZipEntry> files = new LinkedHashMap<>();
        Map<String, String> foldedPaths = new HashMap<>();
        ZipEntry manifest = null;
        var entries = zip.entries();
        while (entries.hasMoreElements()) {
            ZipEntry entry = entries.nextElement();
            String path = entry.getName();
            if (!path.startsWith(prefix)) {
                throw new IOException("Unexpected entry outside the renderer directory in the ZIP");
            }
            if (path.equals(prefix) && entry.isDirectory()) {
                continue;
            }
            String name = path.substring(prefix.length(), path.length() - (entry.isDirectory() ? 1 : 0));
            resolveEntry(contents, name);
            if (entry.isDirectory()) {
                continue;
            }
            if (foldedPaths.putIfAbsent(name.toLowerCase(Locale.ROOT), name) != null) {
                throw new IOException("Duplicate renderer ZIP entry: " + name);
            }
            if (name.equals(MANIFEST_NAME)) {
                manifest = entry;
            } else {
                files.put(name, entry);
            }
        }
        if (manifest == null) {
            throw new MissingManifest(release);
        }
        return new PackageContents(files, manifest);
    }

    private static void extract(Path archive, Path contents, Release release, Consumer<Progress> progress)
            throws IOException {
        progress.accept(new Progress(Phase.VERIFYING, 0));
        try (ZipFile zip = new ZipFile(archive.toFile())) {
            PackageContents packageContents = listPackage(zip, contents, release);
            byte[] manifestBytes;
            try (InputStream stream = zip.getInputStream(packageContents.manifest())) {
                manifestBytes = readManifestBytes(stream);
            }
            PackageManifest manifest = readManifest(manifestBytes, release, contents);
            if (!packageContents.files().keySet().equals(manifest.files().keySet())) {
                throw new IOException("Renderer ZIP files differ from the manifest");
            }
            if (manifest.bytes() > Files.getFileStore(contents).getUsableSpace() - manifestBytes.length) {
                throw new IOException("Insufficient free space for the extracted renderer");
            }
            long expanded = 0;
            progress.accept(new Progress(Phase.EXTRACTING, 0));
            for (var entry : packageContents.files().entrySet()) {
                String name = entry.getKey();
                PackageFile file = manifest.files().get(name);
                if (entry.getValue().getSize() != file.bytes()) {
                    throw new IOException("Renderer ZIP entry size differs from the manifest: " + name);
                }
                Path destination = resolveEntry(contents, name);
                Files.createDirectories(destination.getParent());
                try (InputStream input = zip.getInputStream(entry.getValue())) {
                    copyVerified(input, destination, file, expanded, manifest.bytes(), Phase.EXTRACTING, progress);
                }
                expanded += file.bytes();
            }
            Files.write(contents.resolve(MANIFEST_NAME), manifestBytes, StandardOpenOption.CREATE_NEW);
        }
    }

    private static Path resolveEntry(Path directory, String name) throws IOException {
        try {
            if (name.isBlank() || name.indexOf('\\') >= 0 || name.indexOf(':') >= 0) {
                throw new IOException("Unsafe renderer ZIP entry: " + name);
            }
            for (String part : name.split("/", -1)) {
                if (part.isBlank() || part.endsWith(".") || part.endsWith(" ")
                        || WINDOWS_DEVICE.matcher(part).matches()) {
                    throw new IOException("Unsafe renderer ZIP entry: " + name);
                }
            }
            Path relative = Path.of(name);
            Path destination = directory.resolve(relative).normalize();
            if (relative.isAbsolute() || !destination.startsWith(directory)) {
                throw new IOException("Unsafe renderer ZIP entry: " + name);
            }
            return destination;
        } catch (InvalidPathException e) {
            throw new IOException("Invalid name in renderer ZIP", e);
        }
    }

    private static void activate(Path contents, Path target, Path previous) throws IOException {
        boolean repairing = Files.exists(target, LinkOption.NOFOLLOW_LINKS);
        if (repairing) {
            moveDirectory(target, previous);
        }
        try {
            moveDirectory(contents, target);
        } catch (IOException failure) {
            if (repairing) {
                try {
                    moveDirectory(previous, target);
                } catch (IOException rollback) {
                    failure.addSuppressed(rollback);
                }
            }
            throw failure;
        }
        removeStaging(previous);
    }

    private static void moveDirectory(Path from, Path to) throws IOException {
        for (int attempt = 0; ; attempt++) {
            try {
                Files.move(from, to, StandardCopyOption.ATOMIC_MOVE);
                return;
            } catch (AccessDeniedException e) {
                // Windows can briefly hold the newly extracted executable open.
                if (attempt == 19) {
                    throw e;
                }
                try {
                    Thread.sleep(150);
                } catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    throw new IOException("Interrupted while activating the renderer", interrupted);
                }
            }
        }
    }

    private static void removeStaging(Path staging) {
        try {
            if (Files.exists(staging, LinkOption.NOFOLLOW_LINKS)) {
                Path realRoot = staging.getParent().toRealPath().resolve(staging.getFileName());
                Files.walkFileTree(staging, new SimpleFileVisitor<>() {
                    @Override
                    public FileVisitResult preVisitDirectory(Path directory, BasicFileAttributes attrs) throws IOException {
                        Path expected = realRoot.resolve(staging.relativize(directory));
                        if (!directory.toRealPath().equals(expected)) {
                            Files.delete(directory);
                            return FileVisitResult.SKIP_SUBTREE;
                        }
                        return FileVisitResult.CONTINUE;
                    }

                    @Override
                    public FileVisitResult visitFile(Path file, BasicFileAttributes attrs) throws IOException {
                        Files.delete(file);
                        return FileVisitResult.CONTINUE;
                    }

                    @Override
                    public FileVisitResult postVisitDirectory(Path directory, IOException failure) throws IOException {
                        if (failure != null) {
                            throw failure;
                        }
                        Files.delete(directory);
                        return FileVisitResult.CONTINUE;
                    }
                });
            }
        } catch (IOException e) {
            LOGGER.log(System.Logger.Level.WARNING, "Could not clean renderer staging at " + staging, e);
        }
    }
}
