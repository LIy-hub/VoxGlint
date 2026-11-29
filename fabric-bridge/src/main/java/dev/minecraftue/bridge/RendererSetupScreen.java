package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.toasts.SystemToast;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.Component;
import net.minecraft.util.Util;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.util.tinyfd.TinyFileDialogs;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.Files;
import java.nio.file.Path;

public final class RendererSetupScreen extends Screen {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final SystemToast.SystemToastId MISSING_TOAST = new SystemToast.SystemToastId();
    private static final SystemToast.SystemToastId RESTORED_TOAST = new SystemToast.SystemToastId();
    private static final String TEXT = "voxglint.renderer.";
    private static final String VC_RUNTIME_URL =
            "https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist/";
    private static boolean missingNoticeShown;
    private static InstallJob currentJob;

    private final Screen parent;
    private Component initialStatus;
    private boolean canInstall;
    private Button download;
    private Button importZip;
    private int panelWidth;
    private int left;
    private int top;

    public RendererSetupScreen(Screen parent) {
        super(text("title"));
        this.parent = parent;
    }

    private static Component text(String key, Object... arguments) {
        return VoxGlintLanguage.text(TEXT + key, arguments);
    }

    public static Component entryLabel() {
        return text("entry");
    }

    public static boolean available() {
        return RendererProcess.installerAvailable();
    }

    public static boolean showTitleEntry() {
        return available() && (!RendererProcess.INSTANCE.enabled() || RendererProcess.INSTANCE.startupFailure() != null);
    }

    public static void showMissingNotice(Minecraft minecraft) {
        if (missingNoticeShown || RendererProcess.INSTANCE.enabled()) {
            return;
        }
        missingNoticeShown = true;
        Path notice = FabricLoader.getInstance().getConfigDir().resolve("voxglint-renderer-notice");
        try {
            Files.createDirectories(notice.getParent());
            Files.createFile(notice);
        } catch (FileAlreadyExistsException ignored) {
            return;
        } catch (IOException e) {
            LOGGER.debug("Could not record the VoxGlint renderer notice", e);
        }
        SystemToast.addOrUpdate(minecraft.gui.toastManager(), MISSING_TOAST, text("notice_title"), text("notice"));
    }

    static Component protocolMismatch(String rendererProtocol) {
        return text("protocol_mismatch", rendererProtocol, BridgeWire.VERSION);
    }

    static void showRestoredNotice(Minecraft minecraft) {
        SystemToast.addOrUpdate(minecraft.gui.toastManager(), RESTORED_TOAST, text("restored_title"), text("restored"));
    }

    @Override
    protected void init() {
        RendererInstaller.Release release = RendererInstaller.RELEASE;
        Path gameDir = FabricLoader.getInstance().getGameDir();
        RendererProcess renderer = RendererProcess.INSTANCE;
        RendererProcess.StartupFailure startupFailure = renderer.startupFailure();
        String incompatibleProtocol = renderer.incompatibleProtocol();
        boolean needsRuntimeHelp = startupFailure == RendererProcess.StartupFailure.MISSING_DLL;
        boolean managedInstalled = RendererInstaller.installedExecutable(gameDir, release) != null;
        boolean installedForRestart = !renderer.enabled() && managedInstalled;
        canInstall = !managedInstalled && (!renderer.enabled() || (startupFailure != null && !needsRuntimeHelp));
        if (canInstall && currentJob != null && currentJob.finished && currentJob.installed) {
            currentJob = null;
        }
        boolean incomplete = canInstall && (Files.exists(RendererInstaller.installedDirectory(gameDir, release))
                || Files.exists(gameDir.resolve(RendererInstaller.MANUAL_DIRECTORY)));
        if (needsRuntimeHelp) {
            initialStatus = text("missing_dll");
        } else if (incompatibleProtocol != null) {
            initialStatus = protocolMismatch(incompatibleProtocol);
        } else if (startupFailure == RendererProcess.StartupFailure.DISCONNECTED) {
            initialStatus = text("restored");
        } else if (startupFailure != null) {
            initialStatus = text("startup_failed");
        } else if (renderer.enabled()) {
            initialStatus = text("installed");
        } else if (installedForRestart) {
            initialStatus = text("restart");
        } else {
            initialStatus = text(incomplete ? "incomplete" : "missing", release.version());
        }

        panelWidth = Math.min(width - 24, 340);
        left = (width - panelWidth) / 2;
        top = Math.max(6, (height - 150) / 2);
        int buttonX = left + 14;
        int buttonWidth = panelWidth - 28;
        download = null;
        if (release.download() != null) {
            long mib = Math.round(release.download().archiveBytes() / (1024.0 * 1024.0));
            download = addRenderableWidget(Button.builder(
                    text(incomplete ? "repair" : "download", mib),
                    button -> startInstall(false)).bounds(buttonX, top + 72, buttonWidth, 20).build());
        }
        importZip = addRenderableWidget(Button.builder(text("import"),
                button -> startInstall(true)).bounds(buttonX, top + (download == null ? 72 : 96), buttonWidth, 20).build());
        if (needsRuntimeHelp) {
            addRenderableWidget(Button.builder(text("runtime_link"),
                    button -> Util.getPlatform().openUri(VC_RUNTIME_URL))
                    .bounds(buttonX, top + 96, buttonWidth, 20).build());
        }
        String closeLabel = renderer.enabled() && startupFailure == null ? "back" : "continue";
        addRenderableWidget(Button.builder(text(closeLabel),
                button -> onClose()).bounds(buttonX, top + 120, buttonWidth, 20).build());
        updateButtons();
    }

    @Override
    public void tick() {
        updateButtons();
    }

    private void updateButtons() {
        InstallJob job = currentJob;
        boolean busy = job != null && !job.finished;
        boolean installed = job != null && job.finished && job.installed;
        boolean showInstall = canInstall && !installed;
        importZip.visible = showInstall;
        importZip.active = showInstall && !busy;
        if (download != null) {
            download.visible = importZip.visible;
            download.active = importZip.active;
        }
    }

    @Override
    public void extractRenderState(GuiGraphicsExtractor graphics, int mouseX, int mouseY, float partialTick) {
        graphics.fill(left, top, left + panelWidth, top + 150, 0xF010151F);
        graphics.outline(left, top, panelWidth, 150, 0xFF415773);
        graphics.centeredText(font, title, width / 2, top + 10, 0xFFF0F4FA);
        Component status = currentJob != null ? currentJob.status() : null;
        var lines = font.split(status == null ? initialStatus : status, panelWidth - 28);
        for (int index = 0; index < Math.min(lines.size(), 4); index++) {
            graphics.centeredText(font, lines.get(index), width / 2, top + 27 + 10 * index, 0xFFD7E4F4);
        }
        super.extractRenderState(graphics, mouseX, mouseY, partialTick);
    }

    @Override
    public void onClose() {
        minecraft.gui.setScreen(parent);
    }

    private void startInstall(boolean offline) {
        if (currentJob != null && !currentJob.finished) {
            return;
        }
        Path gameDir = FabricLoader.getInstance().getGameDir();
        String dialogTitle = text("import").getString();
        InstallJob job = new InstallJob();
        job.message = text(offline ? "select_zip" : "connecting");
        currentJob = job;
        updateButtons();
        Thread.ofPlatform().daemon().name("VoxGlint renderer install").start(() -> {
            try {
                Path archive = offline ? selectZip(dialogTitle) : null;
                if (!offline || archive != null) {
                    RendererInstaller.install(gameDir, RendererInstaller.RELEASE, archive,
                            progress -> job.progress = progress);
                    LOGGER.info("Installed VoxGlint renderer {} for {}", RendererInstaller.RELEASE.version(), gameDir);
                    job.installed = true;
                    job.message = text("restart");
                } else {
                    job.message = null;
                }
            } catch (RendererInstaller.PackageMismatch mismatch) {
                RendererInstaller.Release release = RendererInstaller.RELEASE;
                job.message = text("zip_mismatch", mismatch.version, mismatch.protocol,
                        release.version(), release.protocol());
            } catch (RendererInstaller.MissingManifest ignored) {
                job.message = text("zip_missing_manifest", RendererInstaller.RELEASE.version());
            } catch (IOException | RuntimeException | LinkageError e) {
                LOGGER.warn("Could not install the VoxGlint renderer", e);
                String reason = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
                job.message = text("install_failed", reason);
            } finally {
                job.finished = true;
            }
        });
    }

    private static Path selectZip(String title) {
        try (MemoryStack stack = MemoryStack.stackPush()) {
            String selected = TinyFileDialogs.tinyfd_openFileDialog(title, "",
                    stack.pointers(stack.UTF8("*.zip")), "VoxGlint renderer ZIP", false);
            return selected == null ? null : Path.of(selected);
        }
    }

    private static final class InstallJob {
        volatile RendererInstaller.Progress progress;
        volatile Component message;
        volatile boolean finished;
        boolean installed;

        Component status() {
            RendererInstaller.Progress current = progress;
            if (finished || current == null) {
                return message;
            }
            String key = switch (current.phase()) {
                case DOWNLOADING -> "downloading";
                case VERIFYING -> "verifying";
                case EXTRACTING -> "extracting";
            };
            return text(key, current.percent());
        }
    }
}
