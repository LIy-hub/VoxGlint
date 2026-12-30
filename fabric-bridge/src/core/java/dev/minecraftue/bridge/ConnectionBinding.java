package dev.minecraftue.bridge;

import java.util.function.Predicate;
import java.util.function.Function;

/**
 * Client-thread binding state; connection identity and control memory deliberately
 * bind at separate original host lifecycle points. Not a socket or window grant.
 */
final class ConnectionBinding<Transport, Peer, Control> {
    private Transport transport;
    private Peer peer;
    private Control control;
    private boolean selectionOutlineSupported;

    Transport transport() { return transport; }
    Peer peer() { return peer; }
    Control control() { return control; }
    boolean selectionOutlineSupported() { return selectionOutlineSupported; }
    void setTransport(Transport value) { transport = value; }
    void adoptPeer(Peer value) { peer = value; }
    void clearControl() { control = null; }

    void bindControl(Peer ready, Function<Peer, Control> getControl,
                     Predicate<Control> supportsSelectionOutline) {
        control = ready == null ? null : getControl.apply(ready);
        selectionOutlineSupported = control != null && supportsSelectionOutline.test(control);
    }

    /** Calls viewport and transport reads only when old short-circuit guards pass. */
    Peer presentationPeer(Predicate<Peer> hasViewport, Function<Transport, Peer> current) {
        return peer != null && transport != null && hasViewport.test(peer)
                && current.apply(transport) == peer ? peer : null;
    }
}
