package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import org.slf4j.Logger;

import java.io.IOException;
import java.net.InetSocketAddress;
import java.net.StandardSocketOptions;
import java.nio.ByteBuffer;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.SocketChannel;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.StandardCharsets;
import java.nio.file.InvalidPathException;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.ThreadLocalRandom;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import java.util.concurrent.atomic.AtomicReferenceArray;
import java.util.concurrent.locks.LockSupport;

final class LocalTransport {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final InetSocketAddress ENDPOINT = new InetSocketAddress("127.0.0.1",
        Integer.getInteger("minecraftue.port", BridgeWire.PORT));

    private static final boolean MAC_VIEWER = com.sun.jna.Platform.isMac()
            && Long.getLong("minecraftue.viewerPid", 0L) > 0;

    private final Thread worker;
    private final RendererProcess renderer;
    private volatile boolean running = true;
    private volatile boolean retiring;
    private volatile boolean gameClosing;
    private volatile boolean startupFailed;
    private volatile BridgeWire.ProtocolMismatch protocolMismatch;
    private volatile Connection current;
    private final RenderHandoff.CloseRequests<Connection> closeRequests = new RenderHandoff.CloseRequests<>();

    LocalTransport(RendererProcess renderer) {
        this.renderer = renderer;
        worker = BridgeThreads.daemon("Minecraft UE Bridge", this::run);
        worker.start();
    }

    void commitPresentation(Connection peer) { closeRequests.commit(peer); }
    Connection takeCloseRequest() { return closeRequests.take(); }

    boolean retired() { return !worker.isAlive(); }

    Connection current() {
        Connection connection = current;
        return running && connection != null && connection.valid ? connection : null;
    }

    boolean startupFailed() {
        return startupFailed || protocolMismatch != null || (renderer != null && renderer.startupFailure() != null);
    }

    String incompatibleProtocol() {
        if (renderer != null && renderer.incompatibleProtocol() != null) {
            return renderer.incompatibleProtocol();
        }
        BridgeWire.ProtocolMismatch mismatch = protocolMismatch;
        return mismatch != null ? mismatch.rendererProtocol : null;
    }

    void close() {
        close(false);
    }

    void close(boolean gameClosing) {
        this.gameClosing = gameClosing;
        running = false;
        if (renderer != null) {
            renderer.cancelStartup();
        }
        Connection active = current;
        if (active != null) {
            active.selector.wakeup();
        }
        LockSupport.unpark(worker);
    }

    void retire() {
        retiring = true;
        Connection active = current;
        if (active != null) {
            active.selector.wakeup();
        }
        LockSupport.unpark(worker);
    }

    private void run() {
        boolean managed = renderer != null;
        InetSocketAddress endpoint = ENDPOINT;
        if (managed) {
            int port = renderer.start();
            if (port == 0) {
                startupFailed = running;
                return;
            }
            endpoint = new InetSocketAddress("127.0.0.1", port);
        }
        boolean reportedHandshakeFailure = false;
        while (running && !retiring && (!managed || renderer.isRunning())) {
            try (SocketChannel socket = SocketChannel.open(); Selector selector = Selector.open()) {
                startConnect(socket, endpoint);
                long deadline = System.nanoTime() + 500_000_000L;
                while (running && !socket.finishConnect() && System.nanoTime() < deadline) {
                    LockSupport.parkNanos(2_000_000L);
                }
                if (running && !retiring && socket.isConnected()) {
                    long nonce = ThreadLocalRandom.current().nextLong();
                    try (ControlSharedMemory control = new ControlSharedMemory(nonce);
                         TerrainSharedMemory terrain = new TerrainSharedMemory(nonce)) {
                        Connection connection = new Connection(selector, nonce, control, terrain, managed);
                        try {
                            pump(connection, socket.register(selector, SelectionKey.OP_READ), endpoint);
                        } finally {
                            if (!connection.ready && running && !retiring && !reportedHandshakeFailure) {
                                LOGGER.warn("Minecraft UE Bridge handshake at {} ended before protocol {} and shared mappings were confirmed",
                                        endpoint, BridgeWire.VERSION);
                                reportedHandshakeFailure = true;
                            }
                            connection.valid = false;
                            current = null;
                            connection.stopExternalLod();
                            connection.closeVisualEffectsShm();
                        }
                    }
                }
            } catch (BridgeWire.ProtocolMismatch e) {
                if (running) {
                    protocolMismatch = e;
                    startupFailed = true;
                    if (managed) {
                        renderer.rejectProtocol(e);
                        renderer.forceStop();
                    } else {
                        LOGGER.warn("VoxGlint renderer is incompatible: {}", e.getMessage());
                    }
                }
                return;
            } catch (IOException e) {
                if (running && !retiring) {
                    LOGGER.debug("Minecraft UE Bridge connection closed", e);
                }
            } catch (RuntimeException e) {
                if (running && !retiring) {
                    startupFailed = true;
                    LOGGER.error("Minecraft UE Bridge could not initialize the session shared memory", e);
                }
                return;
            }
            if (running && !retiring) {
                LockSupport.parkNanos(500_000_000L);
            }
        }
    }

    private static void startConnect(SocketChannel socket, InetSocketAddress endpoint) throws IOException {
        socket.configureBlocking(false);
        socket.setOption(StandardSocketOptions.TCP_NODELAY, true);
        socket.connect(endpoint);
    }

    private void pump(Connection connection, SelectionKey streamKey, InetSocketAddress endpoint) throws IOException {
        SocketChannel socket = (SocketChannel) streamKey.channel();
        ByteBuffer outgoing = ByteBuffer.allocate(5 + BridgeWire.RESET_PAYLOAD_BYTES + 5 + BridgeWire.CONTROL_SHM_BYTES);
        var controlId = connection.controlShm.id();
        var terrainId = connection.terrainShm.id();
        outgoing.put(BridgeWire.reset(connection.nonce))
                .putInt(1 + BridgeWire.CONTROL_SHM_BYTES).put((byte) BridgeWire.CONTROL_SHM)
                .putLong(controlId.getMostSignificantBits()).putLong(controlId.getLeastSignificantBits())
                .putLong(terrainId.getMostSignificantBits()).putLong(terrainId.getLeastSignificantBits()).flip();
        ByteBuffer incoming = ByteBuffer.allocate(Integer.BYTES + BridgeWire.MAX_FILE_DROP_SIZE);
        long streamProgress = System.nanoTime();
        long handshakeDeadline = streamProgress + 5_000_000_000L;
        int streamTurn = 0;
        int dynamicSlot = -1;
        int sendingTerrainBytes = 0;
        BridgeLatencyCapture.FrameRef timingTerrain = null;
        FrameTransfer sendingTerrain = null;
        while (running && connection.valid && readInput(socket, incoming, connection)) {
            if (current == null && connection.ready) {
                current = connection;
                LOGGER.info("Minecraft UE Bridge connected to {} (protocol {}, one TCP channel, both shared mappings ready)",
                        endpoint, BridgeWire.VERSION);
            }
            long now = System.nanoTime();
            if (outgoing == null && connection.ready) {
                outgoing = connection.presentation.poll();
                if (!retiring && outgoing == null) {
                    outgoing = connection.control.poll();
                    if (outgoing == null) {
                        outgoing = connection.environment.getAndSet(null);
                    }
                }
                // Round robin over the bounded streams at message boundaries. Control retains priority.
                int streamCount = 2 + BridgeWire.DYNAMIC_TRANSFER_COUNT;
                for (int attempt = 0; !retiring && outgoing == null && attempt < streamCount; attempt++) {
                    int turn = streamTurn;
                    streamTurn = (streamTurn + 1) % streamCount;
                    if (turn == 0) {
                        outgoing = connection.ui.poll();
                    } else if (turn == 1) {
                        if (sendingTerrain == null) {
                            sendingTerrain = connection.terrain.poll();
                        }
                        if (sendingTerrain != null) {
                            outgoing = sendingTerrain.nextFrame();
                            sendingTerrainBytes = outgoing.remaining();
                            timingTerrain = BridgeLatencyCapture.terrainFrame(connection, outgoing);
                        }
                    } else {
                        FrameTransfer transfer = connection.dynamic.get(turn - 2);
                        if (transfer != null) {
                            outgoing = transfer.nextFrame();
                            dynamicSlot = turn - 2;
                        }
                    }
                }
                streamProgress = now;
            }
            boolean streamWrote = outgoing != null && socket.write(outgoing) > 0;
            if (streamWrote) {
                streamProgress = now;
                if (!outgoing.hasRemaining()) {
                    outgoing = null;
                    if (sendingTerrainBytes > 0) {
                        if (timingTerrain != null) {
                            BridgeLatencyCapture.descriptorSent(timingTerrain);
                            timingTerrain = null;
                        }
                        connection.terrainBytes.addAndGet(-sendingTerrainBytes);
                        if (!sendingTerrain.hasMore()) {
                            connection.terrainSent++;
                            sendingTerrain = null;
                        }
                        sendingTerrainBytes = 0;
                    }
                    if (dynamicSlot >= 0) {
                        FrameTransfer transfer = connection.dynamic.get(dynamicSlot);
                        if (!transfer.hasMore()) {
                            connection.dynamic.set(dynamicSlot, null);
                        }
                        dynamicSlot = -1;
                    }
                }
            }
            long writeTimeout = connection.ready ? 15_000_000_000L : 3_000_000_000L;
            if (MAC_VIEWER && connection.ready) {
                writeTimeout = Math.max(writeTimeout, connection.sceneDeadline - streamProgress);
            }
            // UE may not drain the socket while its first world frame is in flight.
            // Bound this exception by the original grant, never by incoming traffic.
            if (outgoing != null && now - streamProgress > writeTimeout && !connection.awaitingWorldFrame(now)) {
                LOGGER.warn("Minecraft UE Bridge write stalled for {} ms (readyScene={})",
                        (now - streamProgress) / 1_000_000L, connection.readyScene);
                return;
            }
            if (!connection.ready && now >= handshakeDeadline) {
                throw new IOException("Renderer did not acknowledge protocol " + BridgeWire.VERSION + " shared mappings");
            }
            if (!streamWrote) {
                streamKey.interestOps(outgoing != null ? SelectionKey.OP_READ | SelectionKey.OP_WRITE : SelectionKey.OP_READ);
                // Enqueue operations wake the selector. INPUT wakes it directly through socket readability.
                connection.selector.select(250);
                connection.selector.selectedKeys().clear();
            }
        }
        if (!running && gameClosing && !retiring && (outgoing == null || outgoing.position() == 0)) {
            socket.write(BridgeWire.frame(BridgeWire.CLOSE, 0).flip());
        }
    }

    private boolean readInput(SocketChannel socket, ByteBuffer incoming, Connection connection) throws IOException {
        int read = socket.read(incoming);
        if (read < 0) {
            return false;
        }
        if (read == 0) {
            return true;
        }
        incoming.flip();
        while (incoming.remaining() >= Integer.BYTES) {
            incoming.mark();
            int size = incoming.getInt();
            if (size < 1 || size > BridgeWire.MAX_FILE_DROP_SIZE) {
                return false;
            }
            if (incoming.hasRemaining()) {
                int pendingType = Byte.toUnsignedInt(incoming.get(incoming.position()));
                if ((pendingType == BridgeWire.CLIPMAP_MATERIAL_QUERY && size - 1 > BridgeWire.MAX_CLIPMAP_MATERIAL_QUERY_BYTES)
                        || (pendingType == BridgeWire.PERF_CAPTURE_RESULT && size - 1 > BridgeWire.MAX_PERF_CAPTURE_RESULT_BYTES)) {
                    return false;
                }
            }
            if (incoming.remaining() < size) {
                incoming.reset();
                break;
            }
            int type = Byte.toUnsignedInt(incoming.get());
            if (!connection.ready) {
                if (type != BridgeWire.RESET || !BridgeWire.acceptsReset(incoming, size, connection.nonce)) {
                    return false;
                }
                connection.ready = true;
                continue;
            }
            if (type == BridgeWire.CLOSE && size == 1) {
                closeRequests.receive(connection, retiring, renderer == null && connection.inputAllowed);
                return false;
            }
            if (type == BridgeWire.RUNTIME_PRESENTATION) {
                if (size != 1 + BridgeWire.RUNTIME_PRESENTATION_BYTES
                        || Byte.toUnsignedInt(incoming.get()) != BridgeWire.PRESENTATION_RELEASED) {
                    return false;
                }
                connection.presentationReleased = new RenderHandoff.Release(incoming.getInt(), System.nanoTime());
                continue;
            }
            if (type == BridgeWire.FILE_DROP) {
                int payload = size - 1;
                if (!readFileDrop(incoming.slice(incoming.position(), payload), connection)) {
                    return false;
                }
                incoming.position(incoming.position() + payload);
                continue;
            }
            if (type == BridgeWire.CLIPMAP_MATERIAL_QUERY || type == BridgeWire.PERF_CAPTURE_RESULT) {
                int payload = size - 1;
                var frame = incoming.slice(incoming.position(), payload);
                boolean accepted = type == BridgeWire.CLIPMAP_MATERIAL_QUERY
                        ? connection.materialQueries.offer(BridgeWire.decodeClipmapMaterialQuery(frame))
                        : connection.perfCaptureResults.offer(BridgeWire.decodePerfCaptureResult(frame));
                if (!accepted) {
                    throw new IOException("Auxiliary bridge receive queue is full for message " + type);
                }
                incoming.position(incoming.position() + payload);
                continue;
            }
            if (type != BridgeWire.INPUT || size < BridgeWire.INPUT_BASE_SIZE || size > BridgeWire.MAX_INPUT_SIZE) {
                return false;
            }
            int capture = incoming.getInt();
            float mouseX = incoming.getFloat();
            float mouseY = incoming.getFloat();
            int viewport = incoming.getInt();
            int readyScene = incoming.getInt();
            int releasedSlots = Byte.toUnsignedInt(incoming.get());
            int eventCount = Byte.toUnsignedInt(incoming.get());
            int debugScene = incoming.getInt();
            float frameMs = incoming.getFloat();
            int loadedSections = incoming.getInt();
            int pendingSections = incoming.getInt();
            int receivedColumns = Short.toUnsignedInt(incoming.getShort());
            int viewDistance = Byte.toUnsignedInt(incoming.get());
            int fpsLimit = Short.toUnsignedInt(incoming.getShort());
            int vsync = Byte.toUnsignedInt(incoming.get());
            int debugPanelBottom = Short.toUnsignedInt(incoming.getShort());
            int lookSerial = incoming.getInt();
            long presentingWindow = incoming.getLong();
            int atlasScene = incoming.getInt();
            int atlasStatus = Byte.toUnsignedInt(incoming.get());
            int releaseCount = Byte.toUnsignedInt(incoming.get());
            int viewportGeneration = incoming.getInt();
            if (atlasStatus > BridgeWire.ATLAS_CACHE_PREPARING || eventCount > BridgeWire.MAX_INPUT_EVENTS
                    || releaseCount > BridgeWire.MAX_TERRAIN_RELEASES
                    || size != BridgeWire.INPUT_BASE_SIZE + eventCount * BridgeWire.INPUT_EVENT_SIZE + releaseCount * Long.BYTES
                    || (releasedSlots >>> BridgeWire.UI_SLOTS) != 0
                    || ((viewport == 0) != (viewportGeneration == 0))
                    || (viewport != 0 && !UiCapture.supportsSize(viewport >>> 16, viewport & 0xffff))
                    || !(Math.abs(mouseX) <= BridgeWire.MAX_MOUSE_DELTA && Math.abs(mouseY) <= BridgeWire.MAX_MOUSE_DELTA)
                    || ((lookSerial == 0) != (mouseX == 0 && mouseY == 0))
                    || (capture == 0 && (mouseX != 0 || mouseY != 0 || eventCount != 0))) {
                return false;
            }
            List<InputMailbox.InputEvent> events = eventCount == 0 ? List.of() : new ArrayList<>(eventCount);
            for (int i = 0; i < eventCount; i++) {
                int action = Byte.toUnsignedInt(incoming.get());
                int value = incoming.getInt();
                int flags = Byte.toUnsignedInt(incoming.get());
                if (!validInputEvent(action, value, flags)) {
                    return false;
                }
                events.add(new InputMailbox.InputEvent(action, value, flags));
            }
            for (int i = 0; i < releaseCount; i++) {
                if (!connection.terrainShm.release(incoming.getLong())) {
                    return false;
                }
            }
            Viewport previousViewport = connection.viewport;
            if (viewport != previousViewport.packedSize() || viewportGeneration != previousViewport.generation()) {
                connection.viewport = new Viewport(viewport, viewportGeneration);
            }
            if (presentingWindow != 0 && connection.pendingGrant != null) connection.pendingGrant = null;
            connection.presentingWindow = presentingWindow;
            connection.readyScene = readyScene;
            connection.atlasReply = (Integer.toUnsignedLong(atlasScene) << 8) | atlasStatus;
            connection.availableUiSlots.getAndAccumulate(releasedSlots, (current, released) -> current | released);
            if (!connection.input.update(debugScene, capture, mouseX, mouseY, lookSerial, events)) {
                return false;
            }
            long receivedAt = System.nanoTime();
            var previous = connection.presentationSample;
            long candidateAt = presentingWindow == 0 ? 0
                    : presentingWindow == previous.window() ? previous.candidateReceivedAt() : receivedAt;
            connection.presentationSample = new RenderHandoff.PresentationSample(
                    previous.sequence() + 1, receivedAt, candidateAt, readyScene, debugScene,
                    viewportGeneration, presentingWindow);
            if (Float.isFinite(frameMs) && frameMs >= 0 && loadedSections >= 0 && pendingSections >= 0
                    && viewDistance <= BridgeWire.MAX_VIEW_DISTANCE && vsync <= 1) {
                connection.debugStats = new WorldBridge.DebugStats(debugScene, frameMs, loadedSections,
                        pendingSections, receivedColumns, viewDistance, fpsLimit, vsync == 1,
                        debugPanelBottom, receivedAt);
            }
        }
        incoming.compact();
        return true;
    }

    private static boolean readFileDrop(ByteBuffer frame, Connection connection) {
        if (frame.remaining() < Integer.BYTES + 1) {
            return false;
        }
        int scene = frame.getInt();
        int count = Byte.toUnsignedInt(frame.get());
        if (count == 0 || count > BridgeWire.MAX_DROPPED_FILES) {
            return false;
        }
        List<Path> paths = new ArrayList<>(count);
        var decoder = StandardCharsets.UTF_8.newDecoder();
        for (int i = 0; i < count; i++) {
            if (frame.remaining() < Short.BYTES) {
                return false;
            }
            int length = Short.toUnsignedInt(frame.getShort());
            if (length == 0 || length > BridgeWire.MAX_FILE_PATH_BYTES || frame.remaining() < length) {
                return false;
            }
            try {
                Path path = Path.of(decoder.decode(frame.slice(frame.position(), length)).toString());
                if (!path.isAbsolute()) {
                    return false;
                }
                paths.add(path);
                frame.position(frame.position() + length);
            } catch (CharacterCodingException | InvalidPathException invalid) {
                return false;
            }
        }
        return !frame.hasRemaining() && connection.acceptFileDrop(scene, paths);
    }

    record DroppedFiles(int scene, List<Path> paths) {}

    record Viewport(int packedSize, int generation) {
        boolean matches(int width, int height) {
            return generation != 0 && width == packedSize >>> 16 && height == (packedSize & 0xffff);
        }
    }

    private static final class FrameTransfer {
        private final List<ByteBuffer> frames;
        private int next; // Owned by the socket thread once published.

        private FrameTransfer(List<ByteBuffer> frames) {
            this.frames = List.copyOf(frames);
        }

        private ByteBuffer nextFrame() {
            return frames.get(next++);
        }

        private boolean hasMore() {
            return next < frames.size();
        }
    }

    private static boolean validInputEvent(int action, int value, int flags) {
        return switch (action) {
            case 0, 1, 2 -> flags <= 0x3F && value >= 0 && value < BridgeWire.SCAN_CODES;
            case BridgeWire.CHARACTER -> flags == 0 && Character.isValidCodePoint(value)
                    && !Character.isISOControl(value) && !(value >= 0xD800 && value <= 0xDFFF);
            case BridgeWire.POINTER_MOVE -> flags == 0;
            case BridgeWire.POINTER_DOWN, BridgeWire.POINTER_UP, BridgeWire.GAMEPLAY_DOWN, BridgeWire.GAMEPLAY_UP ->
                    flags <= 0x3F && value >= 0 && value < BridgeWire.MOUSE_BUTTONS;
            case BridgeWire.SCROLL -> flags <= (BridgeWire.SCROLL_HORIZONTAL | BridgeWire.SCROLL_SCREEN)
                    && Math.abs(Float.intBitsToFloat(value)) <= BridgeWire.MAX_WHEEL_DELTA;
            default -> false;
        };
    }

    static final class Connection {
        private final Selector selector;
        private final long nonce;
        final ControlSharedMemory controlShm;
        // Client thread only. Zero disables profiling, not the negotiated world motion clock.
        int timingRequest;
        private final TerrainSharedMemory terrainShm;
        private VisualEffectsSharedMemory visualEffectsShm;
        private volatile ExternalLodStream externalLod;
        private boolean visualEffectsClosed;
        private boolean ready; // Published to the client only after renderer acknowledgement.
        private final ArrayBlockingQueue<ByteBuffer> presentation = new ArrayBlockingQueue<>(4);
        private final ArrayBlockingQueue<ByteBuffer> control = new ArrayBlockingQueue<>(64);
        private static final int TERRAIN_QUEUE_BUDGET_BYTES = 8 * 1024 * 1024;
        private final AtomicLong terrainBytes = new AtomicLong();
        private final ArrayBlockingQueue<FrameTransfer> terrain = new ArrayBlockingQueue<>(256);
        private final AtomicReferenceArray<FrameTransfer> dynamic =
                new AtomicReferenceArray<>(BridgeWire.DYNAMIC_TRANSFER_COUNT);
        private final AtomicReference<ByteBuffer> environment = new AtomicReference<>();
        private final ArrayBlockingQueue<ByteBuffer> ui = new ArrayBlockingQueue<>(BridgeWire.UI_SLOTS);
        private final AtomicInteger availableUiSlots = new AtomicInteger((1 << BridgeWire.UI_SLOTS) - 1);
        final InputMailbox input = new InputMailbox();
        final ArrayBlockingQueue<DroppedFiles> fileDrops = new ArrayBlockingQueue<>(4);
        private final ArrayBlockingQueue<BridgeWire.ClipmapMaterialQuery> materialQueries = new ArrayBlockingQueue<>(16);
        private final ArrayBlockingQueue<BridgeWire.PerfCaptureResult> perfCaptureResults = new ArrayBlockingQueue<>(16);
        private int appliedLookSerial;
        private int appliedLookCapture;
        private long terrainQueued; // Published by the client thread.
        private volatile long terrainSent; // Advanced after a complete socket write.
        private volatile boolean valid = true;
        volatile Viewport viewport = new Viewport(0, 0);
        volatile long presentingWindow;
        volatile RenderHandoff.PresentationSample presentationSample = RenderHandoff.PresentationSample.EMPTY;
        volatile RenderHandoff.Release presentationReleased = RenderHandoff.Release.NONE;
        volatile int readyScene;
        private volatile long sceneDeadline = System.nanoTime();
        private volatile RenderHandoff.Grant pendingGrant;
        volatile long atlasReply;
        volatile WorldBridge.DebugStats debugStats;

        private volatile boolean inputAllowed;

        private Connection(Selector selector, long nonce, ControlSharedMemory controlShm, TerrainSharedMemory terrainShm,
                           boolean managed) {
            this.selector = selector;
            this.nonce = nonce;
            this.controlShm = controlShm;
            this.terrainShm = terrainShm;
            setManagedInputAllowed(!managed);
        }

        synchronized void setManagedInputAllowed(boolean allowed) {
            inputAllowed = allowed;
            input.setAllowed(allowed);
            if (!allowed) fileDrops.clear();
        }

        synchronized boolean acceptFileDrop(int scene, List<Path> paths) {
            return !inputAllowed || fileDrops.offer(new DroppedFiles(scene, List.copyOf(paths)));
        }

        BridgeWire.ClipmapMaterialQuery pollClipmapMaterialQuery() {
            return materialQueries.poll();
        }

        BridgeWire.PerfCaptureResult pollPerfCaptureResult() {
            return perfCaptureResults.poll();
        }

        boolean sendControl(ByteBuffer frame) {
            if (!valid || !control.offer(frame)) {
                valid = false;
            }
            selector.wakeup();
            return valid;
        }

        private boolean awaitingWorldFrame(long now) {
            var grant = pendingGrant;
            return grant != null && grant.awaitingWorldFrame(now);
        }

        boolean sendGrant(RenderHandoff.Grant grant) {
            pendingGrant = grant;
            return sendPresentation(BridgeWire.PRESENTATION_GRANT, grant.transition());
        }

        boolean sendPresentation(int command, int transition) {
            if (command != BridgeWire.PRESENTATION_GRANT) pendingGrant = null;
            if (!valid || !presentation.offer(BridgeWire.frame(BridgeWire.RUNTIME_PRESENTATION,
                    BridgeWire.RUNTIME_PRESENTATION_BYTES).put((byte) command).putInt(transition).flip())) {
                pendingGrant = null;
                return false;
            }
            selector.wakeup();
            return true;
        }

        boolean sendTerrain(ByteBuffer frame) {
            return sendTerrain(List.of(frame));
        }

        boolean sendTerrain(List<ByteBuffer> frames) {
            int bytes = frames.stream().mapToInt(ByteBuffer::remaining).sum();
            terrainBytes.addAndGet(bytes);
            if (!valid || !terrain.offer(new FrameTransfer(frames))) {
                terrainBytes.addAndGet(-bytes);
                // Reconnect and send fresh snapshots rather than losing a terrain delta.
                valid = false;
            } else {
                terrainQueued++;
            }
            SessionPerf.counter("terrain", bytes, terrainBytes.get(), terrainQueued - terrainSent);
            selector.wakeup();
            return valid;
        }

        // Optional terrain never invalidates a healthy connection on backpressure.
        // Same reliable FIFO as the accepted base, and no queue if baseline is busy.
        boolean sendOptionalTerrain(ByteBuffer frame) {
            int bytes = frame.remaining();
            if (!terrainDrained() || !canQueueTerrain()
                    || terrainBytes.get() + bytes > TERRAIN_QUEUE_BUDGET_BYTES) return false;
            terrainBytes.addAndGet(bytes);
            if (!valid || !terrain.offer(new FrameTransfer(List.of(frame)))) {
                terrainBytes.addAndGet(-bytes);
                return false;
            }
            terrainQueued++;
            selector.wakeup();
            return true;
        }

        long sendSection(int scene, boolean urgent, long batch, ByteBuffer mesh, ByteBuffer lights, List<ByteBuffer> glass, FrameStamp stamp) {
            if (!canQueueSection(urgent)) {
                return 0;
            }
            ByteBuffer descriptor = terrainShm.publish(scene, urgent, batch, mesh, lights, stamp);
            if (descriptor == null) {
                return 0;
            }
            long token = descriptor.getLong(9);
            BridgeLatencyCapture.shmPublished(this, scene, token, stamp);
            if (glass.isEmpty()) {
                return sendTerrain(descriptor) ? token : 0;
            }
            // One FIFO item keeps all glass parts and the matching terrain descriptor together.
            var frames = new ArrayList<ByteBuffer>(glass.size() + 1);
            for (var part : glass) {
                frames.add(part.duplicate());
            }
            frames.add(descriptor);
            return sendTerrain(frames) ? token : 0;
        }

        boolean canQueueSection(boolean urgent) {
            return urgent ? valid && terrain.size() < 32 : canQueueTerrain();
        }

        boolean canQueueTerrain() {
            return valid && terrain.size() < 24 && terrainBytes.get() < TERRAIN_QUEUE_BUDGET_BYTES;
        }

        boolean terrainDrained() {
            return valid && terrainSent == terrainQueued;
        }

        boolean canQueueDynamic(int slot) {
            return valid && dynamic.get(slot) == null;
        }

        boolean sendDynamic(int slot, List<ByteBuffer> frames) {
            if (!valid || !dynamic.compareAndSet(slot, null, new FrameTransfer(frames))) {
                return false;
            }
            selector.wakeup();
            return true;
        }

        void invalidate() {
            valid = false;
            selector.wakeup();
        }

        void sendEnvironment(ByteBuffer frame) {
            environment.set(frame);
            selector.wakeup();
        }

        void changeInputScene(int scene) {
            // UE can acknowledge the scene before Metal finishes its first frame.
            // Keep the shared mappings alive for a bounded interval from the scene change.
            if (MAC_VIEWER) {
                sceneDeadline = System.nanoTime() + RendererProcess.STARTUP_TIMEOUT.toNanos();
            }
            input.changeScene(scene);
            appliedLookSerial = 0;
            appliedLookCapture = 0;
            environment.set(null);
        }

        int appliedLookCapture() { return appliedLookCapture; }

        int appliedLookSerial() { return appliedLookSerial; }

        long timingSession() { return nonce; }

        void recordAppliedLook(int capture, int serial) {
            if (appliedLookSerial != serial || appliedLookCapture != capture) {
                BridgeLatencyCapture.lookConsumed(this, capture, serial);
            }
            appliedLookSerial = serial;
            appliedLookCapture = capture;
        }

        boolean hasFreeUiSlot() {
            return availableUiSlots.get() != 0;
        }

        int reserveUiSlot() {
            int old = availableUiSlots.getAndUpdate(slots -> slots & (slots - 1));
            return old == 0 ? -1 : Integer.numberOfTrailingZeros(old);
        }

        void sendUi(ByteBuffer frame) {
            if (!ui.offer(frame)) {
                invalidate();
            }
            selector.wakeup();
        }

        synchronized VisualEffectsSharedMemory visualEffectsShm() {
            return visualEffectsClosed ? null : visualEffectsShm;
        }

        ExternalLodStream externalLod() {
            return externalLod;
        }

        boolean externalLodOpen() {
            return valid;
        }

        synchronized ExternalLodStream startExternalLod() {
            if (!valid || !ready || !controlShm.supports(ControlSharedMemory.CAP_EXTERNAL_LOD_SHM)
                    || !controlShm.supports(ControlSharedMemory.CAP_CLIPMAP_MATERIAL_LOOKUP)) return null;
            if (externalLod == null) {
                externalLod = new ExternalLodStream(this, nonce);
                externalLod.start();
            }
            return externalLod;
        }

        synchronized void stopExternalLod() {
            if (externalLod == null) return;
            externalLod.stop();
            externalLod = null;
        }

        synchronized VisualEffectsSharedMemory ensureVisualEffectsShm() {
            if (visualEffectsClosed || !valid || !ready
                    || !controlShm.supports(ControlSharedMemory.CAP_VISUAL_EFFECTS_SHM)) {
                return null;
            }
            if (visualEffectsShm != null) {
                return visualEffectsShm;
            }
            VisualEffectsSharedMemory shm = new VisualEffectsSharedMemory(nonce);
            UUID id = shm.id();
            ByteBuffer frame = BridgeWire.frame(BridgeWire.VISUAL_EFFECTS_SHM, BridgeWire.VISUAL_EFFECTS_SHM_BYTES)
                    .putLong(id.getMostSignificantBits())
                    .putLong(id.getLeastSignificantBits())
                    .putLong(VisualEffectsSharedMemory.TOTAL_BYTES)
                    .flip();
            if (!sendControl(frame)) {
                shm.close();
                return null;
            }
            visualEffectsShm = shm;
            return shm;
        }

        synchronized void closeVisualEffectsShm() {
            visualEffectsClosed = true;
            if (visualEffectsShm != null) {
                visualEffectsShm.close();
                visualEffectsShm = null;
            }
        }
    }
}
