// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.SocketChannel;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

public final class ClientInputCapture {
    private static final String MINECRAFT = "net.minecraft.client.Minecraft";
    private static final String MOUSE = "net.minecraft.client.MouseHandler";
    private static final String CAMERA = "net.minecraft.client.Camera";
    private static final String RENDERER = "net.minecraft.client.renderer.GameRenderer";
    private static final String VECTOR = "net.minecraft.world.phys.Vec3";
    private static final String WINDOW = "com.mojang.blaze3d.platform.Window";
    private static final int INPUT_BYTES = 4 + 32 + 32 + Long.BYTES * 6 + Double.BYTES * 6 + 32;
    static final long TARGET_FRAME_NANOS = TimeUnit.MILLISECONDS.toNanos(150);
    private static final long LEASE_NANOS = TimeUnit.MILLISECONDS.toNanos(150);
    private static final ArrayBlockingQueue<Click> clicks = new ArrayBlockingQueue<>(64);
    private static volatile Credentials credentials;
    private static volatile Context context;
    private static volatile Object loginConnection;
    private static volatile boolean accessFailed;
    private static volatile boolean mouseHook;
    private static volatile boolean disconnectHook;
    private static volatile boolean targetHook;
    private static volatile Grant grant;
    private static volatile ClassLoader clientLoader;
    private static final AtomicReference<Armed> armed = new AtomicReference<>();
    private static volatile Access access;
    private static volatile ClientMappings mappings;
    private static volatile String release;
    private static long sequence;
    private static final AtomicBoolean workerStarted = new AtomicBoolean();
    private static final AtomicLong statusSequence = new AtomicLong();
    private static volatile long failureCode;
    private static Credentials reportedCredentials;
    private static long reportedFlags = -1;
    private static long reportedFailure = -1;

    private static final class Credentials {
        final byte[] fingerprint;
        final byte[] token;
        final Path socket;

        Credentials(byte[] fingerprint, byte[] token, Path socket) {
            this.fingerprint = fingerprint;
            this.token = token;
            this.socket = socket;
        }
    }

    static final class Context {
        final Object mouse;
        final Object connection;
        final Object level;
        final Object player;

        Context(Object mouse, Object connection, Object level, Object player) {
            this.mouse = mouse;
            this.connection = connection;
            this.level = level;
            this.player = player;
        }
    }

    private static final class Armed {
        final Credentials credentials;
        final Context context;
        final long revision;
        final long request;
        final long expires;
        final AtomicLong dropped;
        final boolean revoked;

        Armed(Credentials credentials, Context context, long revision, long request, long expires, AtomicLong dropped, boolean revoked) {
            this.credentials = credentials;
            this.context = context;
            this.revision = revision;
            this.request = request;
            this.expires = expires;
            this.dropped = dropped;
            this.revoked = revoked;
        }
    }

    private static final class Click {
        final Armed armed;
        final long sequence;
        final long timestamp;
        final double[] origin;
        final double[] direction;
        final LegacyView view;
        final Grant grant;

        Click(Armed armed, long sequence, long timestamp, double[] origin, double[] direction, LegacyView view, Grant grant) {
            this.armed = armed;
            this.sequence = sequence;
            this.timestamp = timestamp;
            this.origin = origin;
            this.direction = direction;
            this.view = view;
            this.grant = grant;
        }
    }

    interface Access {
        Context context(Object input) throws Exception;
        boolean gameplay(Object input, long window) throws Exception;
        double[][] camera(Object input) throws Exception;
        default int button(Object value) throws Exception { return -1; }
        default LegacyView view() { return null; }
        default void clear() {}
    }

    static final class LegacyView {
        final Context context;
        final double[][] ray;
        final int dimension;
        final int playerId;
        final int kind;
        final int[] target;
        final double[] point;
        final long entityToken;
        final ClientEntityBindings.Binding entityBinding;
        final long captured;

        LegacyView(Context context, double[][] ray, int dimension, int playerId, int kind, int[] target,
                double[] point, ClientEntityBindings.Binding entityBinding) {
            this.context = context;
            this.ray = ray;
            this.dimension = dimension;
            this.playerId = playerId;
            this.kind = kind;
            this.target = target;
            this.point = point;
            this.entityBinding = entityBinding;
            this.entityToken = entityBinding == null ? 0 : entityBinding.token;
            this.captured = System.nanoTime();
        }
    }

    private static final class Grant {
        final Credentials credentials;
        final LegacyView view;
        final long world;
        final long entity;
        final long entityToken;
        final int entityId;
        final boolean worldRevoked;

        Grant(Credentials credentials, LegacyView view, long world, long entity, Grant previous) {
            this.credentials = credentials;
            this.view = view;
            boolean sameOwner = previous != null && previous.credentials == credentials && sameContext(previous.view.context, view.context);
            worldRevoked = sameOwner && (previous.worldRevoked || (previous.world != 0 && previous.world != world));
            this.world = worldRevoked ? 0 : world;
            if (view.kind == 2) {
                entityToken = view.entityToken;
                entityId = view.target[0];
                view.entityBinding.acknowledge(entity);
                this.entity = view.entityBinding.confirmedLifetime();
            } else {
                entityToken = sameOwner ? previous.entityToken : 0;
                entityId = sameOwner ? previous.entityId : 0;
                this.entity = sameOwner ? previous.entity : 0;
            }
        }
    }

    static boolean sameContext(Context first, Context second) {
        return first != null && second != null && first.connection == second.connection &&
            first.level == second.level && first.player == second.player;
    }

    static void targetHookInstalled() { targetHook = true; }

    private static boolean hooksReady() {
        return mouseHook && disconnectHook && (mappings == null || (!mappings.legacy() && !mappings.preCamera()) || targetHook);
    }

    public static void legacyFrame(Object renderer, float partialTick) {
        try {
            if (access == null) {
                clientLoader = renderer.getClass().getClassLoader();
            } else if (access instanceof LegacyAccess) {
                Object client = ((LegacyAccess)access).update(renderer, partialTick);
                frame(client);
            } else if (access instanceof ModernAccess && mappings.preCamera()) {
                Object mouse = ((ModernAccess)access).targetingFrame(renderer, partialTick);
                access.camera(mouse);
                frame(mouse);
            }
        } catch (Throwable failure) {
            if (access != null) {
                access.clear();
            }
            invalidateContext();
        }
    }

    public static boolean legacyMouse(Object client) {
        if (!(access instanceof LegacyAccess)) {
            return false;
        }
        try {
            LegacyAccess current = (LegacyAccess)access;
            if (current.context(client) == null) {
                return false;
            }
            int button = current.eventButton();
            boolean pressed = current.eventPressed();
            boolean fresh = current.transition(button, pressed);
            return capture(client, 0, button, pressed ? 1 : 0, fresh);
        } catch (Throwable failure) {
            hookFailed();
            System.err.println("[m1tmc-agent] Legacy mouse capture stopped: " + failure);
            return false;
        }
    }

    private ClientInputCapture() {}

    static void configure(ClientMappings next, String version) {
        release = version;
        accessFailed = false;
        failureCode = 0;
        mappings = next;
        startWorker();
    }

    private static void startWorker() {
        if (workerStarted.compareAndSet(false, true)) {
            Thread worker = new Thread(ClientInputCapture::run, "m1tmc-block-selection");
            worker.setDaemon(true);
            worker.start();
        }
    }

    static void mappingFailed() {
        hookFailed();
        failureCode = 1;
    }

    static void hookInstalled(boolean mouse) {
        if (mouse) {
            mouseHook = true;
        } else {
            disconnectHook = true;
        }
    }

    static void hookFailed() {
        failureCode = 2;
        accessFailed = true;
        if (access != null) {
            access.clear();
        }
        expireCapture(true);
        context = null;
    }

    public static void login(byte[] fingerprint, byte[] secret, Path socket) throws Exception {
        Credentials login = new Credentials(fingerprint.clone(), MessageDigest.getInstance("SHA-256").digest(secret), socket);
        context = null;
        clicks.clear();
        grant = null;
        loginConnection = null;
        credentials = login;
        armed.set(new Armed(login, null, 0, 0, 0, new AtomicLong(), false));
        startWorker();
    }

    public static void disconnect() {
        credentials = null;
        grant = null;
        if (access != null) {
            access.clear();
        }
        loginConnection = null;
        armed.set(null);
        context = null;
        clicks.clear();
    }

    public static void frame(Object mouse) {
        if (accessFailed || !hooksReady()) {
            return;
        }
        try {
            Access current = access;
            if (current == null) {
                clientLoader = mouse.getClass().getClassLoader();
                return;
            }
            Context next = current.context(mouse);
            if (next != null && !mappings.legacy() && !mappings.preCamera()) {
                current.camera(mouse);
            }
            if (next != null && credentials != null) {
                if (loginConnection != null && loginConnection != next.connection) {
                    disconnect();
                    return;
                }
                loginConnection = next.connection;
            }
            if (next == null) {
                invalidateContext();
                return;
            }
            Armed selection = armed.get();
            Context previous = context != null ? context : selection == null ? null : selection.context;
            if (previous != null && !sameContext(next, previous)) {
                expireCapture(true);
            }
            context = next;
        } catch (Throwable failure) {
            if (access == null) {
                accessFailed = true;
                System.err.println("[m1tmc-agent] Mouse capture unavailable for this client: " + failure);
            }
            invalidateContext();
        }
    }

    private static void invalidateContext() {
        expireCapture(false);
        grant = null;
        clicks.clear();
        context = null;
    }

    private static boolean active(Armed state) {
        return state != null && state.request != 0 && !state.revoked && state.credentials == credentials && System.nanoTime() < state.expires;
    }

    private static void expireCapture(boolean revoke) {
        armed.updateAndGet(state -> state == null ? null : new Armed(state.credentials, revoke ? null : state.context, state.revision,
            state.request, 0, state.dropped, state.revoked || revoke));
        if (revoke) {
            grant = null;
            clicks.clear();
        }
    }

    public static boolean mouse(Object mouse, long window, int button, int action) {
        Access current = access;
        boolean fresh = !(current instanceof ModernAccess) || !mappings.clientTargets() ||
            ((ModernAccess)current).transition(button, action);
        return capture(mouse, window, button, action, fresh);
    }

    private static boolean capture(Object mouse, long window, int button, int action, boolean fresh) {
        if (action != 1 || (button != 0 && button != 1)) {
            return false;
        }
        Armed selection = armed.get();
        Access current = access;
        if (!active(selection) || current == null) {
            return false;
        }
        try {
            Context actual = current.context(mouse);
            if (!sameContext(actual, selection.context) ||
                    !current.gameplay(mouse, window)) {
                return false;
            }
        } catch (Throwable failure) {
            return false;
        }
        Armed latest = armed.get();
        if (!active(latest) || latest.revision != selection.revision || latest.request != selection.request) {
            return false;
        }
        try {
            double[][] camera = current.camera(mouse);
            if (!fresh) {
                return true;
            }
            LegacyView view = current.view();
            Grant confirmed = grant;
            if (view != null && (confirmed == null || confirmed.credentials != credentials ||
                    !sameContext(confirmed.view.context, view.context) || confirmed.world == 0)) {
                return false;
            }
            Click click = new Click(selection, ++sequence, System.currentTimeMillis(), camera[0], camera[1], view, confirmed);
            if (!clicks.offer(click)) {
                selection.dropped.incrementAndGet();
            }
        } catch (Throwable failure) {
            selection.dropped.incrementAndGet();
        }
        return true;
    }

    public static boolean button(Object mouse, long window, Object button, int action) {
        Access current = access;
        if (current == null) {
            return false;
        }
        try {
            return mouse(mouse, window, current.button(button), action);
        } catch (Throwable failure) {
            return false;
        }
    }

    private static boolean applyControl(Credentials login, Context game, long revision, long request, long started) {
        if (login == null || login != credentials || revision < 0 || request < 0 ||
                (request != 0 && (accessFailed || !hooksReady()))) {
            return false;
        }
        while (true) {
            Armed previous = armed.get();
            if (previous == null || previous.credentials != login || revision < previous.revision ||
                    (revision == previous.revision && (request != previous.request || previous.revoked))) {
                return false;
            }
            Context current = context;
            if (request != 0 && (!sameContext(current, game))) {
                return false;
            }
            Grant confirmed = grant;
            if (request != 0 && (mappings.legacy() || (access != null && access.view() != null)) && (confirmed == null || confirmed.world == 0 ||
                    confirmed.credentials != login || !sameContext(confirmed.view.context, current))) {
                return false;
            }
            AtomicLong dropped = request != 0 && revision != previous.revision ? new AtomicLong() : previous.dropped;
            Armed next = new Armed(login, game, revision, request, request == 0 ? 0 : started + LEASE_NANOS, dropped, false);
            if (armed.compareAndSet(previous, next)) {
                return true;
            }
        }
    }

    private static long capabilities() {
        if (mappings == null) {
            return 0;
        }
        long flags = 1 | (mouseHook ? 2 : 0) | (disconnectHook ? 4 : 0);
        boolean targetReady = (!mappings.legacy() && !mappings.preCamera()) || targetHook;
        flags |= targetReady ? 8 : 0;
        Access current = access;
        flags |= current != null ? 16 : 0;
        flags |= context != null ? 32 : 0;
        LegacyView view = current == null ? null : current.view();
        if ((view != null && System.nanoTime() - view.captured < TARGET_FRAME_NANOS) ||
                (current != null && !mappings.legacy() && !mappings.clientTargets())) {
            flags |= 64;
        }
        return flags;
    }

    private static void reportStatus(Credentials login, long flags, boolean heartbeat) {
        boolean changed = reportedCredentials != login || reportedFlags != flags || reportedFailure != failureCode;
        if (!changed && !heartbeat) {
            return;
        }
        if (reportedCredentials != login || (reportedFlags & 31) != (flags & 31) || reportedFailure != failureCode) {
            System.err.println("[m1tmc-agent] Input capabilities for " + release + ": flags=" + flags + ", failure=" + failureCode);
        }
        reportedCredentials = login;
        reportedFlags = flags;
        reportedFailure = failureCode;
        ByteBuffer message = ByteBuffer.allocate(124);
        message.put(new byte[]{'M', '1', 'S', '1'}).put(login.fingerprint).put(login.token);
        message.putLong(statusSequence.incrementAndGet()).putLong(flags).putLong(failureCode);
        if (release != null) {
            message.put(release.getBytes(java.nio.charset.StandardCharsets.US_ASCII));
        }
        message.position(124);
        message.flip();
        try {
            transfer(login, message, 1);
        } catch (IOException unavailable) {
            // Older receivers can keep using the unchanged M1I2/M1I3 selection exchange.
        }
    }

    private static void run() {
        while (true) {
            try {
                Click click = clicks.poll(20, TimeUnit.MILLISECONDS);
                if (access == null && mappings != null && clientLoader != null && !accessFailed) {
                    try {
                        access = mappings.legacy() ? new LegacyAccess(clientLoader, mappings) : new ModernAccess(clientLoader);
                        System.err.println("[m1tmc-agent] Mapped Minecraft input access resolved for " + release + "; waiting for hooks and gameplay targeting.");
                    } catch (Throwable failure) {
                        failureCode = 3;
                        accessFailed = true;
                        System.err.println("[m1tmc-agent] Mouse capture unavailable for this client: " + failure);
                    }
                }
                Credentials login = credentials;
                if (login == null) {
                    continue;
                }
                long flags = capabilities();
                boolean ready = !accessFailed && (flags & 127) == 127;
                reportStatus(login, flags, !ready);
                Context game = context;
                if (!ready || game == null) {
                    expireCapture(false);
                    if (mappings != null) {
                        long[] control = exchange(login, null, null);
                        if (control[1] == 0) {
                            applyControl(login, game, control[0], 0, System.nanoTime());
                        }
                    }
                    continue;
                }
                Armed state = armed.get();
                if (login != credentials || !sameContext(game, context) ||
                        (click != null && (state == null || state.revoked || click.armed.credentials != login || click.armed.revision != state.revision ||
                        click.armed.request != state.request || !sameContext(click.armed.context, game)))) {
                    continue;
                }
                long started = System.nanoTime();
                LegacyView view = click != null ? click.view : access.view();
                if ((mappings.legacy() || mappings.clientTargets()) &&
                        (view == null || System.nanoTime() - view.captured >= TARGET_FRAME_NANOS)) {
                    expireCapture(false);
                    continue;
                }
                long[] control = exchange(login, click, view);
                if (view != null && login == credentials && sameContext(view.context, context)) {
                    grant = new Grant(login, view, control[2], control[3], grant);
                }
                applyControl(login, game, control[0], control[1], started);
            } catch (Throwable failure) {
                expireCapture(false);
            }
        }
    }

    private static long[] exchange(Credentials login, Click click, LegacyView view) throws IOException {
        ByteBuffer message = ByteBuffer.allocate(INPUT_BYTES + (view == null ? 0 : 64));
        message.put(new byte[] {'M', '1', 'I', view == null ? (byte)'2' : (byte)'3'}).put(login.fingerprint).put(login.token);
        message.putLong(click == null ? 0 : click.armed.request);
        message.putLong(click == null ? 0 : click.sequence);
        message.putLong(click == null ? 0 : click.timestamp);
        for (double[] vector : click == null ? new double[][] {new double[3], new double[3]} : new double[][] {click.origin, click.direction}) {
            for (double component : vector) {
                message.putDouble(component);
            }
        }
        byte[] version = release.getBytes(java.nio.charset.StandardCharsets.US_ASCII);
        message.put(version);
        message.position(INPUT_BYTES - Long.BYTES * 3);
        Armed state = armed.get();
        boolean current = state != null && state.credentials == login;
        message.putLong(current ? state.revision : 0);
        message.putLong(current && active(state) ? state.request : 0);
        message.putLong(current ? state.dropped.get() : 0);
        if (view != null) {
            Grant confirmed = click == null ? grant : click.grant;
            long world = confirmed != null && confirmed.credentials == login && sameContext(confirmed.view.context, view.context) ? confirmed.world : 0;
            long entity = confirmed != null && confirmed.entityToken == view.entityToken &&
                view.kind == 2 && confirmed.entityId == view.target[0] ? confirmed.entity : 0;
            message.putLong(world).putInt(view.dimension).putInt(view.playerId).putInt(view.kind);
            for (int coordinate : view.target) {
                message.putInt(coordinate);
            }
            for (double coordinate : view.point) {
                message.putDouble(coordinate);
            }
            message.putLong(entity);
        }
        message.flip();
        ByteBuffer response = transfer(login, message, Long.BYTES * (view == null ? 2 : 4));
        return new long[] {response.getLong(), response.getLong(), view == null ? 0 : response.getLong(), view == null ? 0 : response.getLong()};
    }

    private static ByteBuffer transfer(Credentials login, ByteBuffer message, int responseBytes) throws IOException {
        ByteBuffer response = ByteBuffer.allocate(responseBytes);
        long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(100);
        try (SocketChannel channel = LocalSocket.open(); Selector selector = channel.provider().openSelector()) {
            channel.configureBlocking(false);
            boolean connected = channel.connect(LocalSocket.address(login.socket));
            SelectionKey key = channel.register(selector, connected ? SelectionKey.OP_WRITE : SelectionKey.OP_CONNECT);
            while (response.hasRemaining()) {
                if (System.nanoTime() >= deadline) {
                    throw new IOException("Selection channel timed out");
                }
                if (!connected) {
                    connected = channel.finishConnect();
                }
                if (connected) {
                    if (message.hasRemaining()) {
                        channel.write(message);
                    }
                    if (!message.hasRemaining() && channel.read(response) < 0) {
                        throw new IOException("Selection channel closed");
                    }
                }
                if (response.hasRemaining()) {
                    key.interestOps(!connected ? SelectionKey.OP_CONNECT : message.hasRemaining() ? SelectionKey.OP_WRITE : SelectionKey.OP_READ);
                    selector.select(10);
                    selector.selectedKeys().clear();
                }
            }
        }
        response.flip();
        return response;
    }

    private static final class ModernAccess implements Access {
        final Field minecraft;
        final Field screen;
        final Field overlay;
        final Field gui;
        final Field level;
        final Field player;
        final Field renderer;
        final Field cameraLevel;
        final Field x;
        final Field y;
        final Field z;
        final Method connection;
        final Method grabbed;
        final Method focused;
        final Method getWindow;
        final Method windowHandle;
        final Method camera;
        final Method cameraPosition;
        final Method cameraDirection;
        final Method[] directionAxes;
        final Method screenMethod;
        final Method overlayMethod;
        final Method buttonCode;
        final int primaryButton;
        final int secondaryButton;
        final Field windowField;
        final ClientTargetAccess targets;
        private final boolean[] down = new boolean[2];
        private volatile LegacyView view;
        private Thread clientThread;

        ModernAccess(ClassLoader loader) throws Exception {
            String detected = ClientMappingProvisioner.detectRelease(loader);
            if (detected == null && mappings.preCamera()) {
                ClientMappingProvisioner.verifyExpectedClient(loader, release);
            } else if (!release.equals(detected)) {
                throw new IOException("Client release does not match the automatically resolved mappings");
            }
            minecraft = mappings.field(loader, MOUSE, "minecraft");
            if (mappings.hasMember(MINECRAFT, "screen")) {
                screen = mappings.field(loader, MINECRAFT, "screen");
                overlay = mappings.hasMember(MINECRAFT, "overlay") ? mappings.field(loader, MINECRAFT, "overlay") : null;
                gui = null;
                screenMethod = null;
                overlayMethod = null;
            } else {
                screen = null;
                overlay = null;
                gui = mappings.field(loader, MINECRAFT, "gui");
                screenMethod = mappings.method(loader, "net.minecraft.client.gui.Gui", "screen()");
                overlayMethod = mappings.method(loader, "net.minecraft.client.gui.Gui", "overlay()");
            }
            level = mappings.field(loader, MINECRAFT, "level");
            player = mappings.field(loader, MINECRAFT, "player");
            renderer = mappings.field(loader, MINECRAFT, "gameRenderer");
            cameraLevel = mappings.preCamera() ? null : mappings.field(loader, CAMERA, "level");
            x = mappings.field(loader, VECTOR, "x");
            y = mappings.field(loader, VECTOR, "y");
            z = mappings.field(loader, VECTOR, "z");
            connection = mappings.method(loader, MINECRAFT, "getConnection()");
            grabbed = mappings.method(loader, MOUSE, "isMouseGrabbed()");
            focused = mappings.method(loader, MINECRAFT, "isWindowActive()");
            getWindow = mappings.hasMember(MINECRAFT, "getWindow()") ? mappings.method(loader, MINECRAFT, "getWindow()") : null;
            windowField = getWindow == null ? mappings.field(loader, MINECRAFT, "window") : null;
            windowHandle = mappings.method(loader, WINDOW, mappings.firstMember(WINDOW, "getWindow()", "handle()"));
            camera = mappings.preCamera() ? null : mappings.method(loader, RENDERER, mappings.firstMember(RENDERER, "getMainCamera()", "mainCamera()"));
            cameraPosition = mappings.preCamera() ? null : mappings.method(loader, CAMERA, mappings.firstMember(CAMERA, "getPosition()", "position()"));
            cameraDirection = mappings.preCamera() ? null : mappings.method(loader, CAMERA, mappings.firstMember(CAMERA, "getLookVector()", "forwardVector()"));
            Class<?> directionType = cameraDirection == null ? null : cameraDirection.getReturnType();
            String legacyVector = "com.mojang.math.Vector3f";
            if (directionType == null || directionType.getName().equals(mappings.type(VECTOR))) {
                directionAxes = null;
            } else if (mappings.hasType(legacyVector) && directionType.getName().equals(mappings.type(legacyVector))) {
                directionAxes = new Method[] {mappings.method(loader, legacyVector, "x()"),
                    mappings.method(loader, legacyVector, "y()"), mappings.method(loader, legacyVector, "z()")};
            } else {
                directionAxes = new Method[] {directionType.getMethod("x"), directionType.getMethod("y"), directionType.getMethod("z")};
            }
            buttonCode = new ClientHooks(mappings).buttonInfo
                ? mappings.method(loader, "net.minecraft.client.input.MouseButtonInfo", "button()") : null;
            String inputs = "com.mojang.blaze3d.platform.InputConstants";
            primaryButton = buttonCode != null && mappings.hasType(inputs)
                ? mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_LEFT") : 0;
            secondaryButton = buttonCode != null && mappings.hasType(inputs)
                ? mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_RIGHT") : 1;
            if (primaryButton < 0 || secondaryButton < 0 || primaryButton == secondaryButton) {
                throw new IOException("Invalid client mouse button constants");
            }
            targets = mappings.clientTargets() ? new ClientTargetAccess(loader, mappings) : null;
        }

        public LegacyView view() { return view; }
        public void clear() {
            view = null;
            if (targets != null) {
                targets.clear();
            }
        }

        Object targetingFrame(Object renderer, float partialTick) throws Exception {
            Object mouse = targets.mouse(renderer);
            Context game = context(mouse);
            targets.targetingFrame(minecraft.get(mouse), game, partialTick);
            return mouse;
        }

        boolean transition(int button, int action) {
            if (Thread.currentThread() != clientThread || button < 0 || button >= down.length || (action != 0 && action != 1)) {
                return false;
            }
            boolean fresh = action == 1 && !down[button];
            down[button] = action == 1;
            return fresh;
        }

        public int button(Object value) throws Exception {
            if (buttonCode == null) {
                return -1;
            }
            int code = (int)buttonCode.invoke(value);
            if (code == primaryButton) {
                return 0;
            }
            if (code == secondaryButton) {
                return 1;
            }
            return -1;
        }

        public Context context(Object mouse) throws Exception {
            if (clientThread == null) {
                clientThread = Thread.currentThread();
            }
            if (Thread.currentThread() != clientThread) {
                return null;
            }
            Object client = minecraft.get(mouse);
            Object world = level.get(client);
            Object listener = connection.invoke(client);
            if (world == null || player.get(client) == null || listener == null) {
                clear();
                return null;
            }
            return new Context(mouse, listener, world, player.get(client));
        }

        public boolean gameplay(Object mouse, long window) throws Exception {
            Object client = minecraft.get(mouse);
            Object currentScreen = screen == null ? screenMethod.invoke(gui.get(client)) : screen.get(client);
            Object currentOverlay = overlay != null ? overlay.get(client) : overlayMethod == null ? null : overlayMethod.invoke(gui.get(client));
            return currentScreen == null && currentOverlay == null && (boolean)grabbed.invoke(mouse) &&
                (boolean)focused.invoke(client) && window == (long)windowHandle.invoke(getWindow == null ? windowField.get(client) : getWindow.invoke(client));
        }

        public double[][] camera(Object mouse) throws Exception {
            Object client = minecraft.get(mouse);
            if (camera == null) {
                Context game = context(mouse);
                double[][] ray = targets.ray(game);
                view = targets.snapshot(client, game, ray);
                return ray;
            }
            Object main = camera.invoke(renderer.get(client));
            if (cameraLevel.get(main) != level.get(client)) {
                throw new IOException("Camera belongs to a different world");
            }
            Object position = cameraPosition.invoke(main);
            Object direction = cameraDirection.invoke(main);
            double[] origin = {x.getDouble(position), y.getDouble(position), z.getDouble(position)};
            double[] vector = new double[3];
            double length = 0;
            Field[] positionAxes = {x, y, z};
            for (int axis = 0; axis < 3; ++axis) {
                vector[axis] = directionAxes == null ? positionAxes[axis].getDouble(direction)
                    : ((Number)directionAxes[axis].invoke(direction)).doubleValue();
                length += vector[axis] * vector[axis];
                if (!Double.isFinite(origin[axis]) || !Double.isFinite(vector[axis]) || Math.abs(origin[axis]) > 30000000) {
                    throw new IOException("Invalid camera");
                }
            }
            if (Math.abs(length - 1) > 0.001) {
                throw new IOException("Invalid camera direction");
            }
            double[][] ray = {origin, vector};
            if (targets != null) {
                Context game = context(mouse);
                view = game == null ? null : targets.snapshot(client, game, ray);
            }
            return ray;
        }
    }
}
