package dev.minecraftue.bridge;

import com.mojang.blaze3d.platform.InputConstants;
import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.LoadingOverlay;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.network.chat.Component;
import org.slf4j.Logger;

import java.io.IOException;
import java.util.ArrayDeque;
import java.util.List;
import java.util.Map;

import static dev.minecraftue.bridge.BridgeWire.*;
import static dev.minecraftue.bridge.RenderHandoff.*;

/** Owns presentation, input and recovery on the Minecraft client thread. */
public final class RenderModeController {
    public static final RenderModeController INSTANCE = new RenderModeController();
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final int MAX_EVENTS = 64;

    enum State { VANILLA_OR_IRIS, SWITCHING_TO_UE, VOXGLINT_ACTIVE, SWITCHING_TO_MC }
    private enum Request { NONE, ENABLE, CANCEL, DISABLE }
    @FunctionalInterface interface IrisApply { void run() throws ReflectiveOperationException; }

    private final RenderHandoff handoff = new RenderHandoff();
    private final ArrayDeque<Map<String, Object>> events = new ArrayDeque<>();
    private Request request = Request.NONE;
    private RendererProcess renderer;
    private RendererProcess.StartupFailure lastFailure;
    private String lastIncompatibleProtocol;
    private LocalTransport transport;
    private LocalTransport.Connection prepared;
    private IrisApply pendingIris;
    private IrisCompat.Suspension suspendedIris;
    private McGpu.Fence irisReleaseFence;
    private ClientLevel attemptLevel;
    private Grant grant;
    private Focus focus = Focus.UNKNOWN;
    private boolean initialized;
    private boolean loadingTitle;
    private boolean consumedEscape;
    private boolean foregroundRequested;
    private boolean foregroundRequestAccepted;
    private boolean restoreMouseGrab;
    private boolean releaseObserved;
    private boolean exitSent;
    private boolean forcedStop;
    private boolean processExitObserved;
    private boolean hudRetiring;
    private boolean savePreference;
    private boolean notifyRestored;
    private int transition;
    private int currentScene;
    private int readyScene;
    private int grantViewport;
    private long attempt;
    private long attemptStarted;
    private long sceneDeadline;
    private long stopDeadline;
    private long rendererWindow;
    private String lastReason = "native";
    private String blockingReason;
    private String failureReason;

    private RenderModeController() {}

    public boolean available() { return RendererProcess.autostartEnabled(); }

    private State state() {
        return switch (handoff.phase()) {
            case NATIVE -> State.VANILLA_OR_IRIS;
            case IRIS_FENCE, START_PROCESS, PREPARE_SCENE, WAIT_FOREGROUND, GRANT, CANDIDATE -> State.SWITCHING_TO_UE;
            case ACTIVE, BACKGROUND -> State.VOXGLINT_ACTIVE;
            case DETACH, REDRAW, REPAIR, CLEANUP, ISOLATED -> State.SWITCHING_TO_MC;
        };
    }

    public boolean busy() {
        return request != Request.NONE || state() == State.SWITCHING_TO_MC || state() == State.SWITCHING_TO_UE;
    }

    public boolean active() { return state() == State.VOXGLINT_ACTIVE; }

    boolean enteringOrActive() { return state() == State.SWITCHING_TO_UE || active(); }

    public Component label(boolean chinese) {
        if (request == Request.CANCEL || request == Request.DISABLE) {
            return Component.literal(chinese ? "正在撤回 VoxGlint…" : "Stopping VoxGlint…");
        }
        if (handoff.phase() == Phase.WAIT_FOREGROUND) {
            return Component.literal(chinese ? "返回 Minecraft 以继续，或取消启动" : "Return to Minecraft to continue, or cancel startup");
        }
        if (request == Request.ENABLE || state() == State.SWITCHING_TO_UE) {
            return Component.literal(chinese ? "取消启动 VoxGlint（Esc）" : "Cancel VoxGlint startup (Esc)");
        }
        if (handoff.phase() == Phase.REPAIR) {
            return Component.literal(chinese ? "Minecraft 窗口尚未恢复出帧" : "Minecraft has not resumed presenting frames");
        }
        if (handoff.phase() == Phase.CLEANUP || handoff.phase() == Phase.ISOLATED) {
            return Component.literal(chinese ? "正在等待 VoxGlint 释放资源…" : "Waiting for VoxGlint resources…");
        }
        if (state() == State.SWITCHING_TO_MC) {
            return Component.literal(chinese ? "正在恢复 Minecraft 窗口…" : "Restoring the Minecraft window…");
        }
        return Component.literal(active() ? (chinese ? "关闭 VoxGlint" : "Turn off VoxGlint")
                : (chinese ? "开启 VoxGlint" : "Turn on VoxGlint"));
    }

    public boolean toggle() {
        if (!available()) return false;
        if (request == Request.ENABLE || (request == Request.NONE && state() == State.SWITCHING_TO_UE)) {
            request = Request.CANCEL;
            return true;
        }
        if (busy()) return false;
        request = active() ? Request.DISABLE : Request.ENABLE;
        if (request == Request.DISABLE) WorldBridge.INSTANCE.pauseWrites();
        return true;
    }

    public boolean consumeCancelKey(Minecraft minecraft, long window, int key, int action) {
        if (key != InputConstants.KEY_ESCAPE || window != McClient.handle(minecraft.getWindow())) return false;
        if (action != InputConstants.PRESS) {
            boolean consume = consumedEscape;
            if (action == InputConstants.RELEASE) consumedEscape = false;
            return consume;
        }
        consumedEscape = (state() == State.SWITCHING_TO_UE || request == Request.ENABLE)
                && BridgePresentation.foreground(minecraft, rendererWindow, renderer == null ? 0 : renderer.pid()) == Focus.MINECRAFT
                && toggle();
        return consumedEscape;
    }

    boolean managesWindow() { return renderer != null || handoff.phase() != Phase.NATIVE; }
    boolean blocksIrisActivation() { return managesWindow() || request == Request.ENABLE; }
    RendererProcess.StartupFailure lastFailure() { return lastFailure; }
    String lastIncompatibleProtocol() { return lastIncompatibleProtocol; }

    void enableIrisAfterRetirement(IrisApply apply) {
        if (!blocksIrisActivation()) return;
        pendingIris = apply;
        if (active()) {
            WorldBridge.INSTANCE.pauseWrites();
            request = Request.DISABLE;
        } else if (state() == State.SWITCHING_TO_UE || request == Request.ENABLE) request = Request.CANCEL;
    }

    boolean consumeGameClose() {
        if (transport == null) return false;
        var sender = transport.takeCloseRequest();
        return sender != null && RenderHandoff.acceptsGameClose(handoff.phase(), withdrawing(),
                BridgePresentation.isHidden(), prepared, sender);
    }

    private boolean withdrawing() { return request == Request.CANCEL || request == Request.DISABLE; }

    private Decision decision() {
        return RenderHandoff.decide(handoff.phase(), withdrawing(), loadingTitle);
    }

    boolean streams(LocalTransport.Connection peer) {
        return peer != null && peer == prepared && decision().streamScene();
    }

    boolean capturesHud(LocalTransport.Connection peer) {
        return peer != null && peer == prepared && decision().captureHud();
    }

    boolean acceptsRemoteInput(LocalTransport.Connection peer) {
        return peer != null && peer == prepared && decision().remoteInput();
    }

    boolean allowsNewWrites(LocalTransport.Connection peer) {
        return peer != null && peer == prepared && decision().newWrites();
    }

    boolean ownsWorld() { return holdNativeSurface(); }

    public boolean holdNativeSurface() {
        return decision().holdSurface() || (handoff.phase() == Phase.DETACH && handoff.interrupted());
    }

    public boolean blocksNativeInput() {
        return BridgePresentation.isHidden() || !decision().nativeInput();
    }

    void connect(LocalTransport.Connection peer) {
        if (handoff.phase() != Phase.START_PROCESS || prepared != null || peer == null
                || transport == null || transport.current() != peer) return;
        if (peer.controlShm.supports(ControlSharedMemory.CAP_RUNTIME_PRESENTATION)
                && peer.sendPresentation(PRESENTATION_PREPARE, transition)) {
            prepared = peer;
            long now = System.nanoTime();
            sceneDeadline = now + SCENE_TIMEOUT;
            enter(Phase.PREPARE_SCENE, now, SCENE_TIMEOUT, "prepare-queued");
        }
    }

    void update(Minecraft minecraft, LocalTransport.Connection peer, int scene, boolean sceneReady) {
        if (!available()) return;
        long now = System.nanoTime();
        currentScene = scene;
        BridgePresentation.applyDeferredNativeMode(minecraft);
        if (request != Request.NONE) {
            Request next = request;
            request = Request.NONE;
            switch (next) {
                case ENABLE -> start(minecraft, now, true);
                case CANCEL -> {
                    initialized = true;
                    if (state() == State.SWITCHING_TO_UE) detach(minecraft, now, false, "startup-cancelled");
                    else if (handoff.phase() == Phase.NATIVE) applyIrisAfterRetirement(minecraft);
                }
                case DISABLE -> detach(minecraft, now, true, pendingIris == null ? "disabled-by-player" : "iris-shaders-requested");
                case NONE -> { }
            }
        } else if (!initialized && (McClient.overlay(minecraft) == null
                || McClient.overlay(minecraft) instanceof LoadingOverlay && McClient.screen(minecraft) instanceof TitleScreen)) {
            initialized = true;
            if (handoff.phase() == Phase.NATIVE && BridgeSettings.rendererEnabled() && RendererProcess.installed()) {
                try {
                    if (!IrisCompat.hasStartupPack()) {
                        start(minecraft, now, false);
                        // Install under the fading Mojang overlay only on a normal title launch.
                        // Quick Play, onboarding and toggling inside a world retain their own screens.
                        if (state() == State.SWITCHING_TO_UE && McClient.screen(minecraft) instanceof TitleScreen title) {
                            McClient.setScreen(minecraft, new VoxGlintLoadingScreen(title, () -> {
                                if (state() == State.SWITCHING_TO_UE) request = Request.CANCEL;
                            }));
                            record(System.nanoTime(), "startup-screen-opened");
                        }
                    }
                } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
                    irisUnavailable(minecraft, e);
                }
            }
        }
        loadingTitle = minecraft.level == null && McClient.screen(minecraft) instanceof VoxGlintLoadingScreen;
        switch (handoff.phase()) {
            case NATIVE -> restoreNativeMouse(minecraft);
            case IRIS_FENCE -> awaitIris(minecraft, now);
            case START_PROCESS, PREPARE_SCENE, WAIT_FOREGROUND, GRANT, CANDIDATE ->
                    awaitHandoff(minecraft, now, peer, sceneReady);
            case ACTIVE, BACKGROUND -> {
                boolean disconnected = transport.current() != prepared || renderer.stopped();
                var window = disconnected ? null : BridgePresentation.inspectCandidate(rendererWindow, renderer.pid());
                if (disconnected || window.lostOwnership()) {
                    // A CLOSE can arrive between the initial frame poll and observing the disconnect.
                    if (consumeGameClose()) {
                        minecraft.stop();
                        return;
                    }
                    failureReason = disconnected ? "renderer-disconnected"
                            : window == RenderHandoff.CandidateWindow.MISSING ? "renderer-window-lost" : "renderer-window-owner-changed";
                    renderer.markDisconnected();
                    lastFailure = renderer.startupFailure();
                    notifyRestored = true;
                    detach(minecraft, now, false, failureReason);
                } else {
                    refreshRemoteFocus(minecraft, now, window);
                    BridgePresentation.updateManagedFramebuffer(minecraft, peer);
                }
            }
            case DETACH, REDRAW, REPAIR, CLEANUP, ISOLATED -> awaitRetirement(minecraft, now);
        }
        if (McClient.screen(minecraft) instanceof VoxGlintLoadingScreen loading) {
            loading.updateManaged(handoff.phase(), focus, failureReason != null, lastIncompatibleProtocol);
        }
    }

    private void start(Minecraft minecraft, long now, boolean save) {
        RendererProcess next = new RendererProcess();
        if (!next.enabled()) {
            warn(minecraft, "请先安装或更新 Windows 渲染器。", "Install or update the Windows renderer first.");
            return;
        }
        try {
            suspendedIris = IrisCompat.suspendShaders();
            irisReleaseFence = suspendedIris == null ? null : suspendedIris.fence();
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            irisUnavailable(minecraft, e);
            return;
        }
        initialized = true;
        lastFailure = null;
        lastIncompatibleProtocol = null;
        savePreference = save;
        attemptLevel = minecraft.level;
        renderer = next;
        attempt++;
        attemptStarted = now;
        events.clear();
        blockingReason = null;
        failureReason = null;
        focus = Focus.UNKNOWN;
        readyScene = grantViewport = 0;
        nextTransition();
        if (save || !(McClient.screen(minecraft) instanceof TitleScreen)) {
            warn(minecraft, "正在准备 VoxGlint。按 Esc 或使用设置开关取消。", "Preparing VoxGlint. Press Esc or use the renderer toggle to cancel.");
        }
        if (irisReleaseFence == null) openSession(now);
        else enter(Phase.IRIS_FENCE, now, IRIS_TIMEOUT, "waiting-for-iris-release-fence");
    }

    private void awaitIris(Minecraft minecraft, long now) {
        if (irisReleaseFence.ready()) {
            closeIrisFence();
            record(now, "iris-release-fence-complete");
            openSession(now);
        } else if (handoff.expired(now)) {
            failureReason = "iris-release-fence-timeout";
            timeout(now, "iris-release-fence-timeout");
            detach(minecraft, now, false, "iris-release-fence-timeout");
            warn(minecraft, "Iris 的 GPU 资源释放超时。", "Timed out waiting for Iris GPU resources.");
        }
    }

    private void openSession(long now) {
        enter(Phase.START_PROCESS, now, RendererProcess.STARTUP_TIMEOUT.toNanos(), "launching-renderer");
        transport = WorldBridge.INSTANCE.openSession(renderer);
    }

    private void awaitHandoff(Minecraft minecraft, long now, LocalTransport.Connection peer, boolean sceneReady) {
        LocalTransport.Connection handshake = transport.current();
        boolean incompatible = handshake != null && !handshake.controlShm.supports(ControlSharedMemory.CAP_RUNTIME_PRESENTATION);
        if (incompatible || transport.startupFailed() || renderer.stopped() || (prepared != null && handshake != prepared)) {
            fail(minecraft, now, incompatible ? "runtime-presentation-capability-missing"
                    : renderer.stopped() ? "renderer-process-exited"
                    : prepared != null && handshake != prepared ? "prepared-connection-lost" : "renderer-startup-failed");
            return;
        }
        if (minecraft.level != attemptLevel) {
            if (grant != null) {
                fail(minecraft, now, "client-world-changed-after-grant");
                return;
            }
            attemptLevel = minecraft.level;
            if (handoff.phase() == Phase.WAIT_FOREGROUND) {
                reprepareScene(minecraft, now);
                return;
            }
            record(now, "preparing-new-client-world");
        }
        if (handoff.phase() != Phase.START_PROCESS) updateFocus(minecraft, now);
        if (handoff.startupExpired(now, focus)) {
            String reason = switch (handoff.phase()) {
                case START_PROCESS -> "renderer-handshake-timeout";
                case PREPARE_SCENE -> "scene-readiness-timeout";
                case WAIT_FOREGROUND -> "minecraft-foreground-timeout";
                case GRANT -> "candidate-window-timeout";
                case CANDIDATE -> !foregroundRequested ? "foreground-unconfirmed"
                        : foregroundRequestAccepted ? "foreground-confirmation-timeout" : "foreground-request-rejected";
                default -> throw new IllegalStateException("unexpected handoff phase " + handoff.phase());
            };
            timeout(now, reason);
            if (handoff.phase() == Phase.WAIT_FOREGROUND) {
                failureReason = reason;
                detach(minecraft, now, false, reason);
            } else fail(minecraft, now, reason);
            return;
        }
        if (handoff.phase() == Phase.START_PROCESS) return;

        PresentationSample sample = prepared.presentationSample;
        boolean overlay = McClient.overlay(minecraft) instanceof LoadingOverlay;
        boolean validScene = sceneReady && sample.reportedScene() == currentScene
                && (attemptLevel == null || currentScene != 0 && sample.readyScene() == currentScene);
        switch (handoff.phase()) {
            case PREPARE_SCENE -> {
                if (validScene && !overlay && peer == prepared && sample.viewportGeneration() != 0
                        && (!(McClient.screen(minecraft) instanceof VoxGlintLoadingScreen loading) || loading.canCapture())) {
                    readyScene = currentScene;
                    enter(Phase.WAIT_FOREGROUND, now, FOREGROUND_TIMEOUT, attemptLevel == null ? "title-scene-ready" : "world-scene-ready");
                }
            }
            case WAIT_FOREGROUND -> {
                if (readyScene != currentScene || !validScene) {
                    reprepareScene(minecraft, now);
                } else if (focus == Focus.MINECRAFT && !overlay && peer == prepared && sample.viewportGeneration() != 0) {
                    sendGrant(minecraft, now, sample);
                } else if (focus != Focus.MINECRAFT) {
                    block(now, "waiting-for-minecraft-foreground");
                }
            }
            case GRANT, CANDIDATE -> {
                if (focus == Focus.OTHER) fail(minecraft, now, "foreign-foreground-before-commit");
                else if (!validScene || overlay) fail(minecraft, now, "granted-scene-invalidated");
                else finishHandoff(minecraft, now, peer, sample);
            }
            default -> throw new IllegalStateException("unexpected handoff phase " + handoff.phase());
        }
    }

    private void reprepareScene(Minecraft minecraft, long now) {
        long remaining = sceneDeadline - now;
        if (remaining <= 0) {
            block(now, "scene-readiness-timeout");
            fail(minecraft, now, "scene-invalidated-after-prepare-deadline");
        } else {
            enter(Phase.PREPARE_SCENE, now, remaining, "prepared-scene-invalidated");
        }
    }

    private void sendGrant(Minecraft minecraft, long now, PresentationSample sample) {
        if (sample.window() != 0) {
            fail(minecraft, now, "unexpected-candidate-before-grant");
            return;
        }
        long queuedAt = System.nanoTime();
        Grant next = new Grant(transition, currentScene, attemptLevel != null,
                sample.viewportGeneration(), sample.sequence(), queuedAt);
        if (!prepared.sendGrant(next)) {
            fail(minecraft, now, "grant-enqueue-failed");
            return;
        }
        grantViewport = next.viewportGeneration();
        grant = next;
        BridgePresentation.saveNativeWindow(minecraft);
        restoreMouseGrab = minecraft.mouseHandler.isMouseGrabbed();
        RemoteControls.INSTANCE.releaseForHandoff(minecraft);
        minecraft.mouseHandler.releaseMouse();
        enter(Phase.GRANT, queuedAt, grant.firstFrameTimeout(), "grant-queued");
    }

    private void finishHandoff(Minecraft minecraft, long now, LocalTransport.Connection peer, PresentationSample sample) {
        if (grant == null || grant.transition() != transition) throw new IllegalStateException("grant identity lost");
        switch (grant.check(currentScene, sample, rendererWindow)) {
            case WAITING -> {
                if (handoff.expired(now)) fail(minecraft, now, "candidate-sample-timeout");
                return;
            }
            case SCENE_CHANGED -> { fail(minecraft, now, "candidate-scene-changed"); return; }
            case VIEWPORT_CHANGED -> { fail(minecraft, now, "candidate-viewport-changed"); return; }
            case WINDOW_CHANGED -> { fail(minecraft, now, "candidate-window-changed"); return; }
            case VALID -> { }
        }
        if (handoff.phase() == Phase.GRANT) record(sample.candidateReceivedAt(), "candidate-input-decoded");
        var windowStatus = BridgePresentation.inspectCandidate(sample.window(), renderer.pid());
        if (windowStatus != RenderHandoff.CandidateWindow.VALID) {
            fail(minecraft, now, switch (windowStatus) {
                case MISSING -> "candidate-window-missing";
                case WRONG_PROCESS -> "candidate-pid-mismatch";
                case INVISIBLE -> "candidate-window-invisible";
                case DISABLED -> "candidate-window-disabled";
                case MINIMIZED -> "candidate-window-minimized";
                case VALID -> throw new AssertionError();
            });
            return;
        }
        if (handoff.phase() == Phase.GRANT) {
            rendererWindow = sample.window();
            enter(Phase.CANDIDATE, now, FOCUS_CONFIRMATION_TIMEOUT, "candidate-window-verified");
        }
        updateFocus(minecraft, now);
        switch (candidateAction(focus, foregroundRequested)) {
            case WAIT -> { }
            case REQUEST_FOREGROUND -> {
                foregroundRequested = true;
                foregroundRequestAccepted = BridgePresentation.requestRendererForeground(minecraft, rendererWindow, renderer.pid());
                block(now, foregroundRequestAccepted ? "foreground-request-issued" : "foreground-request-rejected");
            }
            case WITHDRAW -> fail(minecraft, now, "foreign-foreground-before-commit");
            case COMMIT -> {
                if (!BridgePresentation.takeManagedWindow(minecraft, rendererWindow, renderer.pid())) {
                    if (BridgePresentation.isHidden()) handoff.surfaceInterrupted();
                    fail(minecraft, now, "native-hide-or-foreground-verification-failed");
                    return;
                }
                handoff.surfaceInterrupted();
                if (transport.current() != prepared || renderer.stopped()
                        || grant.check(currentScene, prepared.presentationSample, rendererWindow) != Candidate.VALID) {
                    fail(minecraft, System.nanoTime(), "candidate-invalidated-during-native-hide");
                    return;
                }
                transport.commitPresentation(prepared);
                prepared.setManagedInputAllowed(true);
                BridgePresentation.updateManagedFramebuffer(minecraft, peer);
                enter(Phase.ACTIVE, System.nanoTime(), 0, "native-hidden-renderer-foreground-input-transferred");
                LOGGER.info("VoxGlint handed off presentation to renderer PID {}", renderer.pid());
                if (savePreference) save(minecraft, true);
            }
        }
    }

    /** Recheck before a tick or render can dispatch buffered input. */
    void refreshRemoteFocus(Minecraft minecraft) {
        if (!active() || request == Request.DISABLE || transport.current() != prepared || renderer.stopped()) return;
        refreshRemoteFocus(minecraft, System.nanoTime(), BridgePresentation.inspectCandidate(rendererWindow, renderer.pid()));
    }

    private void refreshRemoteFocus(Minecraft minecraft, long now, RenderHandoff.CandidateWindow window) {
        updateFocus(minecraft, now);
        boolean usable = focus == Focus.RENDERER && window == RenderHandoff.CandidateWindow.VALID;
        if (usable && handoff.phase() == Phase.BACKGROUND) {
            prepared.setManagedInputAllowed(true);
            enter(Phase.ACTIVE, now, 0, "renderer-foreground-restored");
        } else if (!usable && handoff.phase() == Phase.ACTIVE) {
            WorldBridge.INSTANCE.pauseWrites();
            prepared.setManagedInputAllowed(false);
            RemoteControls.INSTANCE.releaseForHandoff(minecraft);
            enter(Phase.BACKGROUND, now, 0, "renderer-focus-lost-input-released");
        }
    }

    private void updateFocus(Minecraft minecraft, long now) {
        Focus next = BridgePresentation.foreground(minecraft, rendererWindow, renderer.pid());
        if (focus != next) {
            focus = next;
            record(now, "foreground-changed");
        }
    }

    private void fail(Minecraft minecraft, long now, String reason) {
        failureReason = reason;
        lastFailure = renderer.startupFailure();
        if (lastFailure == null) lastFailure = RendererProcess.StartupFailure.FAILED;
        lastIncompatibleProtocol = transport.incompatibleProtocol();
        if (lastIncompatibleProtocol != null) {
            McToast.notify(minecraft, Component.literal("VoxGlint"), RendererSetupScreen.protocolMismatch(lastIncompatibleProtocol));
        } else if ("runtime-presentation-capability-missing".equals(reason)) {
            warn(minecraft, "请更新 Windows 渲染器以使用运行时切换。", "Update the Windows renderer for runtime switching.");
        } else {
            warn(minecraft, "VoxGlint 未能接管窗口。详情见 /voxglint status。", "VoxGlint could not take over the window. See /voxglint status.");
        }
        detach(minecraft, now, false, reason);
    }

    private void detach(Minecraft minecraft, long now, boolean save, String reason) {
        WorldBridge.INSTANCE.pauseWrites();
        savePreference = save;
        releaseObserved = exitSent = forcedStop = processExitObserved = hudRetiring = false;
        if (prepared != null) prepared.setManagedInputAllowed(false);
        if (grant != null) RemoteControls.INSTANCE.releaseForHandoff(minecraft);
        grant = null;
        nextTransition();
        stopDeadline = now + STOP_TIMEOUT;
        enter(Phase.DETACH, now, RELEASE_TIMEOUT, reason);

        if (transport == null) {
            // Cancellation can precede process creation while the Iris fence still owns GPU work.
            enter(Phase.CLEANUP, now, 0, "cancelled-before-transport");
            return;
        }
        UiCapture.INSTANCE.holdForPeerRelease();
        transport.retire();
        if (prepared != null && transport.current() == prepared && prepared.sendPresentation(PRESENTATION_DETACH, transition)) {
            record(now, "detach-queued");
        } else {
            BridgeThreads.startDaemon("VoxGlint cancel startup", renderer::cancelStartup);
            beginNativeRedraw(minecraft, now, "detach-transport-unavailable");
        }
    }

    private void awaitRetirement(Minecraft minecraft, long now) {
        if (renderer != null) updateFocus(minecraft, now);
        boolean noProcess = transport == null;
        boolean stopped = noProcess || renderer.stopped();
        Release reply = prepared == null ? Release.NONE : prepared.presentationReleased;
        boolean release = released(reply.transition(), transition);
        if (irisReleaseFence != null && irisReleaseFence.ready()) {
            closeIrisFence();
            record(now, "iris-release-fence-complete");
        }
        if (release && !releaseObserved) {
            releaseObserved = true;
            record(reply.receivedAt(), "released-received");
        }
        if (!noProcess && stopped && !processExitObserved) {
            processExitObserved = true;
            record(now, "renderer-process-exited");
            transport.close();
        }
        if (!noProcess && !hudRetiring && (release || stopped)) {
            UiCapture.INSTANCE.retireSession();
            hudRetiring = true;
        }
        if (handoff.phase() == Phase.DETACH && (release || stopped || handoff.expired(now))) {
            if (!release && !stopped) timeout(now, "release-wait-timeout");
            beginNativeRedraw(minecraft, now, release ? "released" : stopped ? "renderer-exited" : "release-wait-expired");
        }
        if (release && !exitSent && !stopped && prepared != null && transport.current() == prepared) {
            exitSent = prepared.sendPresentation(PRESENTATION_EXIT, transition);
            if (exitSent) record(now, "exit-queued");
        }
        if (now - stopDeadline >= 0 && !forcedStop && !stopped) {
            forcedStop = true;
            record(now, "renderer-exit-timeout");
            BridgeThreads.startDaemon("VoxGlint stop retired renderer", renderer::forceStop);
        }

        if (handoff.phase() == Phase.REDRAW || handoff.phase() == Phase.REPAIR) {
            var nativeWindow = BridgePresentation.nativeRecovery(minecraft, stopped ? 0 : renderer.pid());
            if (handoff.recovered(nativeWindow.drawable(), nativeWindow.rendererClear())) {
                enter(Phase.CLEANUP, now, 0, handoff.interrupted() ? "native-new-frame-confirmed" : "native-frame-confirmed");
                LOGGER.info("VoxGlint restored the native Minecraft window at verified frame {}", handoff.nativeFrame());
                if (notifyRestored) RendererSetupScreen.showRestoredNotice(minecraft);
                notifyRestored = false;
                restoreNativeMouse(minecraft);
            } else {
                block(now, nativeWindow.rendererObstruction() != null ? nativeWindow.rendererObstruction()
                        : nativeWindow.minimized() ? "minecraft-minimized" : !nativeWindow.drawable()
                        ? "minecraft-window-unavailable" : "waiting-for-native-present");
                if (!nativeWindow.minimized()) {
                    handoff.armRedraw(now);
                    if (handoff.expired(now)) {
                        timeout(now, "native-recovery-timeout");
                        enter(Phase.REPAIR, now, 0, "native-surface-reconfiguration-requested");
                        BridgePresentation.restoreNativeWindow(minecraft, true);
                        warn(minecraft, "Minecraft 窗口恢复超时，正在重建显示表面。", "Minecraft recovery timed out. Reconfiguring the display surface.");
                    }
                }
            }
        }
        if (handoff.phase() == Phase.CLEANUP || handoff.phase() == Phase.ISOLATED) {
            restoreNativeMouse(minecraft);
            if (mayFinishRetirement(irisReleaseFence == null, stopped, noProcess || transport.retired(),
                    noProcess || hudRetiring && UiCapture.INSTANCE.sessionRetired())) {
                finishRetirement(minecraft, now);
            } else if (handoff.phase() == Phase.CLEANUP && now - stopDeadline >= 0) {
                enter(Phase.ISOLATED, now, 0, "resource-retirement-timeout");
            }
        }
    }

    private void beginNativeRedraw(Minecraft minecraft, long now, String reason) {
        BridgePresentation.restoreNativeWindow(minecraft, handoff.interrupted());
        if (!renderer.stopped()) {
            if (BridgePresentation.requestNativeForeground(minecraft, rendererWindow, renderer.pid())) {
                record(now, "minecraft-foreground-request-issued");
            }
            if (!releaseObserved && rendererWindow != 0) BridgePresentation.requestRendererHide(rendererWindow, renderer.pid());
        }
        enter(Phase.REDRAW, now, 0, reason);
    }

    private void restoreNativeMouse(Minecraft minecraft) {
        if (!restoreMouseGrab || !decision().nativeInput()
                || BridgePresentation.foreground(minecraft, 0, 0) != Focus.MINECRAFT) return;
        restoreMouseGrab = false;
        if (RemoteControls.acceptsGameplayInput(minecraft)) minecraft.mouseHandler.grabMouse();
    }

    private void finishRetirement(Minecraft minecraft, long now) {
        focus = BridgePresentation.foreground(minecraft, 0, 0);
        record(now, "shared-resources-retired");
        if (transport != null) WorldBridge.INSTANCE.endSession();
        renderer = null;
        transport = null;
        prepared = null;
        attemptLevel = null;
        rendererWindow = 0;
        foregroundRequested = foregroundRequestAccepted = false;
        enter(Phase.NATIVE, now, 0, "minecraft-owns-presentation");
        if (savePreference) save(minecraft, false);
        applyIrisAfterRetirement(minecraft);
    }

    private void closeIrisFence() {
        irisReleaseFence.close();
        irisReleaseFence = null;
    }

    private void applyIrisAfterRetirement(Minecraft minecraft) {
        IrisApply apply = pendingIris;
        IrisCompat.Suspension previous = suspendedIris;
        pendingIris = null;
        suspendedIris = null;
        if (apply != null) applyIris(minecraft, apply);
        else if (previous != null) applyIris(minecraft, previous::restore);
    }

    private static void applyIris(Minecraft minecraft, IrisApply apply) {
        try {
            apply.run();
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            LOGGER.warn("Iris shaders could not be applied after renderer retirement", e);
            warn(minecraft, "Iris 光影未能应用。", "Iris could not apply the shader pack.");
        }
    }

    private static void irisUnavailable(Minecraft minecraft, Throwable error) {
        LOGGER.warn("VoxGlint could not establish exclusive rendering with Iris", error);
        warn(minecraft, "VoxGlint 无法安全关闭此版本的 Iris 光影。",
                "VoxGlint could not safely disable shaders in this version of Iris.");
    }

    public void nativeSurfaceHeld() {
        if (managesWindow() && !handoff.interrupted()) {
            handoff.surfaceInterrupted();
            record(System.nanoTime(), "native-surface-paused");
        }
    }

    public void nativeFramePresented(Minecraft minecraft) {
        if (BridgePresentation.isHidden()) return;
        if ((handoff.phase() == Phase.REDRAW || handoff.phase() == Phase.REPAIR)
                && !BridgePresentation.nativeRecovery(minecraft, 0).drawable()) return;
        handoff.presented(System.nanoTime());
    }

    Map<String, Object> diagnostic() {
        return JsonWriter.object("state", state().name(), "phase", handoff.phase().name(), "attempt", attempt,
                "transition", Integer.toUnsignedLong(transition), "scene", Integer.toUnsignedLong(currentScene),
                "viewport", Integer.toUnsignedLong(grantViewport), "foreground", focus.name(),
                "reason", lastReason, "blockingReason", blockingReason, "failureReason", failureReason,
                "nativeFrame", handoff.nativeFrame(),
                "nativeLastPresentMs", elapsed(handoff.nativePresentedAt()), "nativeRestoreAfterFrame", handoff.restoreFrame(),
                "events", List.copyOf(events));
    }

    private double elapsed(long time) {
        return time == 0 || attemptStarted == 0 ? 0 : (time - attemptStarted) / 1_000_000.0;
    }

    private void nextTransition() {
        if (++transition == 0) transition++;
    }

    private void enter(Phase next, long now, long timeout, String reason) {
        handoff.enter(next, now, timeout);
        blockingReason = null;
        lastReason = reason;
        record(now, reason);
    }

    private void block(long now, String reason) {
        if (!reason.equals(blockingReason)) {
            blockingReason = reason;
            record(now, reason);
        }
    }

    private void timeout(long now, String reason) {
        blockingReason = reason;
        record(now, reason, Math.max(0, (now - handoff.deadline()) / 1_000_000.0));
    }

    private void record(long now, String reason) {
        record(now, reason, 0);
    }

    private void record(long now, String reason, double overdueMs) {
        if (events.size() == MAX_EVENTS) events.removeFirst();
        double ms = elapsed(now);
        var phase = handoff.phase();
        events.addLast(JsonWriter.object("ms", ms, "attempt", attempt, "transition", Integer.toUnsignedLong(transition),
                "scene", Integer.toUnsignedLong(currentScene), "viewport", Integer.toUnsignedLong(grantViewport),
                "phase", phase.name(), "reason", reason, "foreground", focus.name(), "overdueMs", overdueMs,
                "nativeFrame", handoff.nativeFrame(), "nativePresentMs", elapsed(handoff.nativePresentedAt())));
        LOGGER.info("VoxGlint handoff attempt={} transition={} phase={} reason={} ageMs={} scene={} viewport={} focus={} nativeFrame={} overdueMs={}",
                attempt, Integer.toUnsignedLong(transition), phase, reason, ms, Integer.toUnsignedLong(currentScene),
                Integer.toUnsignedLong(grantViewport), focus, handoff.nativeFrame(), overdueMs);
    }

    private static void save(Minecraft minecraft, boolean enabled) {
        try {
            BridgeSettings.saveRendererEnabled(enabled);
        } catch (IOException e) {
            LOGGER.warn("Could not save VoxGlint renderer preference", e);
            warn(minecraft, "渲染器已切换，启动偏好保存失败。", "Renderer switched. Could not save the startup preference.");
        }
    }

    private static void warn(Minecraft minecraft, String chinese, String english) {
        boolean zh = minecraft.getLanguageManager().getSelected().equals("zh_cn");
        McToast.notify(minecraft, Component.literal("VoxGlint"), Component.literal(zh ? chinese : english));
    }
}
