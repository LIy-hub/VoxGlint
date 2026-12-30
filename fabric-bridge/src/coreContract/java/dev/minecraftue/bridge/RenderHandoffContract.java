package dev.minecraftue.bridge;

import java.util.List;

import static dev.minecraftue.bridge.RenderHandoff.*;

public final class RenderHandoffContract {
    public static void main(String[] args) {
        ownership();
        closeRequests();
        candidate();
        deadlines();
        recovery();
        retiredInput();
        System.out.println("RenderHandoffContract passed (ownership, close requests, candidate freshness, deadlines, recovery and retired input)");
    }

    private static void ownership() {
        for (Phase phase : Phase.values()) {
            for (boolean withdrawing : new boolean[]{false, true}) {
                Decision decision = decide(phase, withdrawing, false);
                Decision loading = decide(phase, withdrawing, true);
                if (phase != Phase.GRANT || withdrawing) {
                    require(loading.equals(decision), "title screen changed ownership in " + phase);
                } else {
                    require(loading.captureHud() && loading.nativeInput() && !loading.holdSurface()
                            && !loading.remoteInput() && !loading.newWrites(), "loading UI frozen or remote input enabled before first frame");
                }
                require(!decision.nativeInput() || !decision.remoteInput(), "duplicate input in " + phase);
                require(decision.remoteInput() == (phase == Phase.ACTIVE && !withdrawing), "remote input leak in " + phase);
                require(decision.newWrites() == decision.remoteInput(), "write permission diverged in " + phase);
            }
        }
        require(decide(Phase.PREPARE_SCENE, false, false).streamScene(), "prewarm never starts");
        require(!decide(Phase.PREPARE_SCENE, false, false).holdSurface(), "prewarm freezes native");
        require(decide(Phase.WAIT_FOREGROUND, false, false).nativeInput(), "foreground wait blocks native input");
        require(decide(Phase.GRANT, false, false).captureHud(), "grant never renders candidate HUD");
        require(decide(Phase.GRANT, false, false).holdSurface(), "world rendered by both processes during Grant");
        require(!decide(Phase.GRANT, true, false).captureHud(), "cancelled grant publishes HUD");
        require(!decide(Phase.REPAIR, false, false).nativeInput(), "before-frame recovery allows native input");
        require(decide(Phase.ISOLATED, false, false).nativeInput(), "isolation blocks recovered native input");
    }

    private static void closeRequests() {
        var requests = new CloseRequests<Object>();
        var owner = new Object();
        var other = new Object();
        requests.receive(owner, false, false);
        require(requests.take() == null, "candidate closed the game before commit");
        requests.commit(owner);
        requests.receive(other, false, false);
        requests.receive(owner, true, false);
        require(requests.take() == null, "uncommitted or retiring peer delivered CLOSE");
        requests.receive(owner, false, false);
        requests.receive(other, false, false);
        var sender = requests.take();
        require(sender == owner && requests.take() == null, "CLOSE sender lost or delivered twice");
        for (Phase phase : Phase.values()) {
            boolean active = phase == Phase.ACTIVE || phase == Phase.BACKGROUND;
            require(acceptsGameClose(phase, false, true, owner, sender) == active, "close ownership in " + phase);
            require(!acceptsGameClose(phase, true, true, owner, sender), "withdrawal closed game in " + phase);
            require(!acceptsGameClose(phase, false, false, owner, sender), "visible native closed in " + phase);
            require(!acceptsGameClose(phase, false, true, other, sender), "stale peer closed game in " + phase);
            require(!acceptsGameClose(phase, false, true, null, null), "missing sender closed game in " + phase);
        }
        var external = new CloseRequests<Object>();
        external.receive(other, false, true);
        require(external.take() == other, "unmanaged CLOSE lost");
        external.receive(other, true, true);
        require(external.take() == null, "retired external CLOSE accepted");
    }

    private static void candidate() {
        for (var window : CandidateWindow.values()) {
            boolean lost = switch (window) {
                case MISSING, WRONG_PROCESS -> true;
                case VALID, MINIMIZED, DISABLED, INVISIBLE -> false;
            };
            require(window.lostOwnership() == lost, "window lifetime misclassified: " + window);
        }
        Grant grant = new Grant(45, 6, true, 4, 10, 1_000);
        require(grant.check(6, new PresentationSample(10, 1_020, 1_010, 6, 6, 4, 99), 0) == Candidate.WAITING,
                "a pre-Grant sample confirmed a candidate");
        require(grant.check(6, new PresentationSample(11, 1_020, 999, 6, 6, 4, 99), 0) == Candidate.WAITING,
                "repeated pre-Grant HWND confirmed as current");
        require(grant.check(6, new PresentationSample(11, 1_021, 1_021, 6, 5, 4, 99), 0) == Candidate.SCENE_CHANGED,
                "old scene's HWND accepted even though ready scene matched");
        require(grant.check(7, new PresentationSample(11, 1_021, 1_021, 6, 6, 4, 99), 0) == Candidate.SCENE_CHANGED,
                "world change after Grant accepted");
        require(grant.check(6, new PresentationSample(11, 1_021, 1_021, 6, 6, 5, 99), 0) == Candidate.VIEWPORT_CHANGED,
                "viewport change after Grant accepted");
        PresentationSample current = new PresentationSample(11, 1_021, 1_021, 6, 6, 4, 99);
        require(grant.check(6, current, 88) == Candidate.WINDOW_CHANGED, "candidate HWND changed during confirmation");
        require(grant.check(6, current, 99) == Candidate.VALID, "valid world candidate rejected");

        Grant title = new Grant(48, 7, false, 4, 20, 2_000);
        require(title.check(7, new PresentationSample(21, 2_020, 2_010, 0, 7, 4, 99), 0) == Candidate.VALID,
                "title requires terrain readiness");
        require(title.check(7, new PresentationSample(21, 2_020, 2_010, 0, 6, 4, 99), 0) == Candidate.SCENE_CHANGED,
                "stale world candidate accepted on title");

        require(candidateAction(Focus.MINECRAFT, false) == CandidateAction.REQUEST_FOREGROUND, "cannot request focus from native");
        require(candidateAction(Focus.MINECRAFT, true) == CandidateAction.WAIT, "retries a previous foreground request");
        require(candidateAction(Focus.OTHER, false) == CandidateAction.WITHDRAW, "can steal from another application");
        require(candidateAction(Focus.UNKNOWN, false) == CandidateAction.WAIT, "can request focus when unknown");
        require(candidateAction(Focus.RENDERER, false) == CandidateAction.COMMIT, "verified foreground cannot commit");
    }

    private static void deadlines() {
        RenderHandoff handoff = new RenderHandoff();
        long grantAt = Long.MAX_VALUE - 1_000;
        Grant world = new Grant(1, 6, true, 4, 10, grantAt);
        handoff.enter(Phase.GRANT, grantAt, world.firstFrameTimeout());
        long coldFrame = grantAt + 10_510_000_000L;
        PresentationSample cold = new PresentationSample(11, coldFrame, coldFrame, 6, 6, 4, 99);
        require(!handoff.startupExpired(coldFrame, Focus.MINECRAFT) && world.check(6, cold, 0) == Candidate.VALID,
                "cold world draw rejected before the first candidate could arrive");
        require(handoff.startupExpired(grantAt + 20_000_000_000L, Focus.MINECRAFT), "world grant exceeded 20s");
        Grant title = new Grant(2, 0, false, 4, 10, grantAt);
        require(world.awaitingWorldFrame(grantAt + 15_042_000_000L), "write stall preempted the first world frame");
        require(!world.awaitingWorldFrame(grantAt + 20_000_000_000L), "write stall guard extended past the grant");
        require(!title.awaitingWorldFrame(grantAt + 1), "title grant relaxed transport protection");
        handoff.enter(Phase.GRANT, grantAt, title.firstFrameTimeout());
        require(handoff.expired(grantAt + 10_000_000_000L), "title inherited the cold world timeout");
        require(!handoff.expired(grantAt + 4_500_000_000L), "slow first world frame consumed the focus timeout");
        require(handoff.expired(grantAt + FIRST_FRAME_TIMEOUT), "first frame wait is unbounded");
        require(handoff.startupExpired(grantAt + FIRST_FRAME_TIMEOUT, Focus.RENDERER),
                "renderer foreground bypassed first-frame validation");
        long candidateAt = grantAt + FIRST_FRAME_TIMEOUT - 1;
        require(!handoff.expired(candidateAt), "Grant expired early near clock wrap");
        handoff.enter(Phase.CANDIDATE, candidateAt, FOCUS_CONFIRMATION_TIMEOUT);
        require(!handoff.expired(candidateAt + 1_499_999_999L), "verified window did not get its own focus deadline");
        require(handoff.expired(candidateAt + 1_500_000_000L), "focus wait exceeded 1.5 seconds");
        long slowFrame = candidateAt + FOCUS_CONFIRMATION_TIMEOUT + 104_000_000L;
        require(!handoff.startupExpired(slowFrame, Focus.RENDERER), "late poll lost a confirmed foreground window");
        for (Focus observed : List.of(Focus.MINECRAFT, Focus.UNKNOWN, Focus.OTHER)) {
            require(handoff.startupExpired(slowFrame, observed), "unconfirmed foreground extended the wait: " + observed);
        }
        handoff.enter(Phase.DETACH, 100, RELEASE_TIMEOUT);
        require(!handoff.expired(100 + RELEASE_TIMEOUT - 1), "release wait expired early");
        require(handoff.expired(100 + RELEASE_TIMEOUT), "release wait is unbounded");

        handoff.enter(Phase.REDRAW, 1_000, 0);
        require(!handoff.expired(1_000 + REDRAW_TIMEOUT), "redraw expires while minimized");
        handoff.armRedraw(2_000);
        handoff.armRedraw(3_000);
        require(handoff.expired(2_000 + REDRAW_TIMEOUT), "redraw progress extends timeout");
    }

    private static void recovery() {
        RenderHandoff handoff = new RenderHandoff();
        handoff.enter(Phase.REDRAW, 500, 0);
        require(!handoff.recovered(true, true), "native has never presented a frame");
        handoff.presented(501);
        require(handoff.recovered(true, true), "always-visible native path blocked after frame");
        handoff.enter(Phase.REDRAW, 502, 0);
        require(!handoff.recovered(true, true), "an already visible window accepted an older frame as recovery");

        handoff.enter(Phase.GRANT, 600, FIRST_FRAME_TIMEOUT);
        handoff.surfaceInterrupted();
        handoff.enter(Phase.DETACH, 650, RELEASE_TIMEOUT);
        handoff.enter(Phase.REDRAW, 750, 0);
        require(!handoff.recovered(true, true), "visible native falsely confirmed while last frame was before Grant");
        handoff.enter(Phase.REPAIR, 751, 0);
        require(!handoff.recovered(true, true), "repair falsely confirmed native recovery");
        handoff.presented(752);
        require(!handoff.recovered(true, false), "renderer obstruction ignored");
        require(!handoff.recovered(false, true), "minimized/disabled native window considered recovered");
        require(handoff.recovered(true, true), "real native frame plus window checks did not restore native");
        require(!released(45, 46) && !released(0, 0) && released(-1, -1), "stale, reserved or wrapped release mishandled");

        for (int mask = 0; mask < 16; ++mask) {
            require(mayFinishRetirement((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0)
                    == (mask == 15), "startup or Iris may overlap uncleared resources, mask " + mask);
        }
    }

    private static void retiredInput() {
        InputMailbox mailbox = new InputMailbox();
        mailbox.changeScene(6);
        var press = new InputMailbox.InputEvent(1, 5, 0);
        mailbox.setAllowed(false);
        require(mailbox.update(6, 100, 1, 2, 27, List.of(press)), "precommit sample rejected transport");
        require(mailbox.drain().events().isEmpty(), "precommit sample dispatched gameplay");
        mailbox.setAllowed(true);
        mailbox.update(6, 100, 1, 2, 27, List.of(press));
        require(mailbox.drain().capture() == 0, "precommit capture replayed after takeover");

        mailbox.update(6, 101, 1, 2, 28, List.of(press));
        mailbox.setAllowed(false);
        mailbox.update(6, 101, 1, 2, 29, List.of(press));
        mailbox.setAllowed(true);
        mailbox.update(6, 101, 1, 2, 30, List.of(press));
        InputMailbox.Sample blocked = mailbox.drain();
        require(blocked.capture() == 0 && blocked.mouseX() == 0 && blocked.lookSerial() == 0 && blocked.events().isEmpty(),
                "released capture, queued movement or pressed input survived focus loss");
        mailbox.update(6, 102, 3, 4, 31, List.of(press));
        InputMailbox.Sample current = mailbox.drain();
        require(current.capture() == 102 && current.mouseX() == 3 && current.lookSerial() == 31
                && current.events().equals(List.of(press)), "fresh foreground capture lost after resume");

        InputMailbox wrapped = new InputMailbox();
        wrapped.setAllowed(false);
        wrapped.update(0, -1, 1, 2, 1, List.of(press));
        wrapped.setAllowed(true);
        wrapped.update(0, -2, 1, 2, 2, List.of(press));
        require(wrapped.drain().capture() == 0, "older capture accepted near rollover");
        wrapped.update(0, 1, 1, 2, 3, List.of(press));
        require(wrapped.drain().capture() == 1, "new capture after uint32 rollover rejected");
    }

    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
