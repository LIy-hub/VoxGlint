package dev.minecraftue.bridge;

import java.time.Duration;
import java.util.concurrent.atomic.AtomicReference;

/** Client-thread handoff policy. The controller supplies independently verified window and transport facts. */
final class RenderHandoff {
    enum Phase {
        NATIVE, IRIS_FENCE, START_PROCESS, PREPARE_SCENE, WAIT_FOREGROUND, GRANT, CANDIDATE,
        ACTIVE, BACKGROUND, DETACH, REDRAW, REPAIR, CLEANUP, ISOLATED
    }

    enum Focus { MINECRAFT, RENDERER, OTHER, UNKNOWN }

    record Decision(boolean streamScene, boolean captureHud, boolean holdSurface, boolean nativeInput,
                    boolean remoteInput, boolean newWrites) {}

    private static final Decision NATIVE = new Decision(false, false, false, true, false, false);
    private static final Decision PREVIEW = new Decision(true, false, false, true, false, false);
    private static final Decision LOADING_TITLE = new Decision(true, true, false, true, false, false);
    private static final Decision CANDIDATE = new Decision(true, true, true, false, false, false);
    private static final Decision REMOTE = new Decision(true, true, true, false, true, true);
    private static final Decision WITHDRAWING = new Decision(false, false, true, false, false, false);
    private static final Decision RECOVERING = new Decision(false, false, false, false, false, false);

    /** A CLOSE belongs to the committed window, even after focus moves elsewhere.
     * The transport drops its live connection as soon as the frame is decoded. */
    static final class CloseRequests<T> {
        private volatile T owner;
        private final AtomicReference<T> pending = new AtomicReference<>();

        void commit(T connection) { owner = connection; }

        void receive(T source, boolean retiring, boolean unmanagedInput) {
            if (!retiring && (source == owner || unmanagedInput)) {
                pending.compareAndSet(null, source);
            }
        }

        T take() { return pending.getAndSet(null); }
    }

    static <T> boolean acceptsGameClose(Phase phase, boolean withdrawing, boolean hidden, T prepared, T sender) {
        return hidden && !withdrawing && sender != null && sender == prepared
                && (phase == Phase.ACTIVE || phase == Phase.BACKGROUND);
    }

    record PresentationSample(long sequence, long receivedAt, long candidateReceivedAt, int readyScene, int reportedScene,
                              int viewportGeneration, long window) {
        static final PresentationSample EMPTY = new PresentationSample(0, 0, 0, 0, 0, 0, 0);
    }

    record Release(int transition, long receivedAt) {
        static final Release NONE = new Release(0, 0);
    }

    enum CandidateWindow {
        VALID, MISSING, WRONG_PROCESS, INVISIBLE, DISABLED, MINIMIZED;

        boolean lostOwnership() {
            return this == MISSING || this == WRONG_PROCESS;
        }
    }

    enum Candidate { WAITING, VALID, SCENE_CHANGED, VIEWPORT_CHANGED, WINDOW_CHANGED }
    enum CandidateAction { WAIT, REQUEST_FOREGROUND, COMMIT, WITHDRAW }

    static CandidateAction candidateAction(Focus focus, boolean requested) {
        return switch (focus) {
            case MINECRAFT -> requested ? CandidateAction.WAIT : CandidateAction.REQUEST_FOREGROUND;
            case RENDERER -> CandidateAction.COMMIT;
            case OTHER -> CandidateAction.WITHDRAW;
            case UNKNOWN -> CandidateAction.WAIT;
        };
    }

    record Grant(int transition, int scene, boolean world, int viewportGeneration, long sampleSequence, long queuedAt) {
        long firstFrameTimeout() {
            return world ? FIRST_WORLD_FRAME_TIMEOUT : FIRST_FRAME_TIMEOUT;
        }

        boolean awaitingWorldFrame(long now) {
            return world && now - queuedAt < firstFrameTimeout();
        }

        Candidate check(int currentScene, PresentationSample sample, long acceptedWindow) {
            if (currentScene != scene) return Candidate.SCENE_CHANGED;
            if (sample.sequence <= sampleSequence || sample.receivedAt - queuedAt < 0) return Candidate.WAITING;
            if (sample.viewportGeneration != viewportGeneration) return Candidate.VIEWPORT_CHANGED;
            if (sample.reportedScene != scene || world && sample.readyScene != scene) return Candidate.SCENE_CHANGED;
            if (acceptedWindow != 0 && sample.window != acceptedWindow) return Candidate.WINDOW_CHANGED;
            return sample.window == 0 || sample.candidateReceivedAt - queuedAt < 0 ? Candidate.WAITING : Candidate.VALID;
        }
    }

    static final long IRIS_TIMEOUT = Duration.ofSeconds(5).toNanos();
    static final long SCENE_TIMEOUT = Duration.ofSeconds(35).toNanos();
    static final long FOREGROUND_TIMEOUT = Duration.ofSeconds(30).toNanos();
    static final long FIRST_FRAME_TIMEOUT = Duration.ofSeconds(10).toNanos();
    // Grant starts actual world rendering. Cold Shipping frames have taken over
    // 10 seconds before a window can be reported. Keep title and focus waits short.
    static final long FIRST_WORLD_FRAME_TIMEOUT = Duration.ofSeconds(20).toNanos();
    static final long FOCUS_CONFIRMATION_TIMEOUT = Duration.ofMillis(1500).toNanos();
    static final long RELEASE_TIMEOUT = Duration.ofMillis(250).toNanos();
    static final long REDRAW_TIMEOUT = Duration.ofSeconds(2).toNanos();
    static final long STOP_TIMEOUT = Duration.ofSeconds(12).toNanos();

    private Phase phase = Phase.NATIVE;
    private long deadline;
    private boolean deadlineSet;
    private boolean interrupted;
    private long nativeFrame;
    private long nativePresentedAt;
    private long restoreFrame;

    Phase phase() { return phase; }
    long deadline() { return deadline; }
    long nativeFrame() { return nativeFrame; }
    long nativePresentedAt() { return nativePresentedAt; }
    long restoreFrame() { return restoreFrame; }
    boolean interrupted() { return interrupted; }

    void enter(Phase next, long now, long timeout) {
        phase = next;
        deadlineSet = timeout > 0;
        deadline = deadlineSet ? now + timeout : 0;
        if (next == Phase.NATIVE) interrupted = false;
        if (next == Phase.REDRAW) restoreFrame = nativeFrame;
    }

    void armRedraw(long now) {
        if (phase == Phase.REDRAW && !deadlineSet) {
            deadlineSet = true;
            deadline = now + REDRAW_TIMEOUT;
        }
    }

    boolean expired(long now) { return deadlineSet && now - deadline >= 0; }

    // SetForegroundWindow may complete between frames. The deadline bounds waiting for
    // focus. It must not reject an already foreground, verified candidate on a slow frame.
    boolean startupExpired(long now, Focus observed) {
        return expired(now) && !(phase == Phase.CANDIDATE && observed == Focus.RENDERER);
    }

    void surfaceInterrupted() { interrupted = true; }

    void presented(long now) {
        nativeFrame++;
        nativePresentedAt = now;
    }

    boolean recovered(boolean nativeDrawable, boolean rendererClear) {
        return nativeDrawable && rendererClear && nativeFrame != restoreFrame;
    }

    static boolean released(int observedTransition, int detachTransition) {
        return detachTransition != 0 && observedTransition == detachTransition;
    }

    static boolean mayFinishRetirement(boolean irisReleased, boolean processStopped,
                                       boolean transportRetired, boolean hudRetired) {
        return irisReleased && processStopped && transportRetired && hudRetired;
    }

    static Decision decide(Phase phase, boolean withdrawing, boolean loadingTitle) {
        return switch (phase) {
            case NATIVE, IRIS_FENCE, CLEANUP, ISOLATED -> NATIVE;
            case START_PROCESS, PREPARE_SCENE, WAIT_FOREGROUND -> withdrawing ? NATIVE : PREVIEW;
            case GRANT -> withdrawing ? WITHDRAWING : loadingTitle ? LOADING_TITLE : CANDIDATE;
            case CANDIDATE, BACKGROUND -> withdrawing ? WITHDRAWING : CANDIDATE;
            case ACTIVE -> withdrawing ? WITHDRAWING : REMOTE;
            case DETACH, REDRAW, REPAIR -> RECOVERING;
        };
    }
}
