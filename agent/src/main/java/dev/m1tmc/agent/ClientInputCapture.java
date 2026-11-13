// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.IOException;
import java.io.InputStream;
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
import java.util.concurrent.atomic.AtomicReference;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class ClientInputCapture {
    private static final String MINECRAFT = "net.minecraft.client.Minecraft";
    private static final String MOUSE = "net.minecraft.client.MouseHandler";
    private static final String CAMERA = "net.minecraft.client.Camera";
    private static final String RENDERER = "net.minecraft.client.renderer.GameRenderer";
    private static final String VECTOR = "net.minecraft.world.phys.Vec3";
    private static final String WINDOW = "com.mojang.blaze3d.platform.Window";
    private static final int INPUT_BYTES = 4 + 32 + 32 + Long.BYTES * 6 + Double.BYTES * 6 + 32;
    private static final long LEASE_NANOS = TimeUnit.MILLISECONDS.toNanos(150);
    private static final ArrayBlockingQueue<Click> clicks = new ArrayBlockingQueue<>(64);
    private static volatile Credentials credentials;
    private static volatile Context context;
    private static volatile Object loginConnection;
    private static volatile boolean accessFailed;
    private static volatile boolean mouseHook;
    private static volatile boolean disconnectHook;
    private static volatile ClassLoader clientLoader;
    private static final AtomicReference<Armed> armed = new AtomicReference<>();
    private static volatile Access access;
    private static ClientMappings mappings;
    private static String release;
    private static long sequence;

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

    private static final class Context {
        final Object mouse;
        final Object connection;
        final Object level;

        Context(Object mouse, Object connection, Object level) {
            this.mouse = mouse;
            this.connection = connection;
            this.level = level;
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

        Click(Armed armed, long sequence, long timestamp, double[] origin, double[] direction) {
            this.armed = armed;
            this.sequence = sequence;
            this.timestamp = timestamp;
            this.origin = origin;
            this.direction = direction;
        }
    }

    private ClientInputCapture() {}

    static void configure(ClientMappings next, String version) {
        mappings = next;
        release = version;
        Thread worker = new Thread(ClientInputCapture::run, "m1tmc-block-selection");
        worker.setDaemon(true);
        worker.start();
    }

    static void hookInstalled(boolean mouse) {
        if (mouse) {
            mouseHook = true;
        } else {
            disconnectHook = true;
        }
    }

    static void hookFailed() {
        accessFailed = true;
        expireCapture(true);
        context = null;
    }

    public static void login(byte[] fingerprint, byte[] secret, Path socket) throws Exception {
        Credentials login = new Credentials(fingerprint.clone(), MessageDigest.getInstance("SHA-256").digest(secret), socket);
        context = null;
        clicks.clear();
        loginConnection = null;
        credentials = login;
        armed.set(new Armed(login, null, 0, 0, 0, new AtomicLong(), false));
    }

    public static void disconnect() {
        credentials = null;
        loginConnection = null;
        armed.set(null);
        context = null;
        clicks.clear();
    }

    public static void frame(Object mouse) {
        if (accessFailed || !mouseHook || !disconnectHook) {
            return;
        }
        try {
            Access current = access;
            if (current == null) {
                clientLoader = mouse.getClass().getClassLoader();
                return;
            }
            Context next = current.context(mouse);
            if (next != null) {
                current.camera(mouse);
            }
            if (next != null && credentials != null) {
                if (loginConnection != null && loginConnection != next.connection) {
                    disconnect();
                    return;
                }
                loginConnection = next.connection;
            }
            Context previous = context;
            if (next == null || previous == null || next.connection != previous.connection || next.level != previous.level) {
                expireCapture(true);
            }
            context = next;
        } catch (Throwable failure) {
            if (access == null) {
                accessFailed = true;
                System.err.println("[m1tmc-agent] Mouse capture unavailable for this client: " + failure);
            }
            expireCapture(true);
            context = null;
        }
    }

    private static boolean active(Armed state) {
        return state != null && state.request != 0 && !state.revoked && state.credentials == credentials && System.nanoTime() < state.expires;
    }

    private static void expireCapture(boolean revoke) {
        armed.updateAndGet(state -> state == null ? null : new Armed(state.credentials, state.context, state.revision,
            state.request, 0, state.dropped, state.revoked || revoke));
    }

    public static boolean mouse(Object mouse, long window, int button, int action) {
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
            if (actual == null || actual.connection != selection.context.connection || actual.level != selection.context.level ||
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
            Click click = new Click(selection, ++sequence, System.currentTimeMillis(), camera[0], camera[1]);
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
        if (current == null || current.buttonCode == null) {
            return false;
        }
        try {
            return mouse(mouse, window, (int)current.buttonCode.invoke(button), action);
        } catch (Throwable failure) {
            return false;
        }
    }

    private static boolean applyControl(Credentials login, Context game, long revision, long request, long started) {
        if (accessFailed || !mouseHook || !disconnectHook || login == null || login != credentials || revision < 0 || request < 0) {
            return false;
        }
        while (true) {
            Armed previous = armed.get();
            if (previous == null || previous.credentials != login || revision < previous.revision ||
                    (revision == previous.revision && (request != previous.request || previous.revoked))) {
                return false;
            }
            Context current = context;
            if (request != 0 && (game == null || current == null || current.connection != game.connection || current.level != game.level)) {
                return false;
            }
            AtomicLong dropped = request != 0 && revision != previous.revision ? new AtomicLong() : previous.dropped;
            Armed next = new Armed(login, game, revision, request, request == 0 ? 0 : started + LEASE_NANOS, dropped, false);
            if (armed.compareAndSet(previous, next)) {
                return true;
            }
        }
    }

    private static void run() {
        while (true) {
            Credentials login = credentials;
            Context game = context;
            try {
                Click click = clicks.poll(20, TimeUnit.MILLISECONDS);
                if (access == null && clientLoader != null && !accessFailed) {
                    try {
                        access = new Access(clientLoader);
                        System.err.println("[m1tmc-agent] Mapped Minecraft mouse capture ready for " + release + ".");
                    } catch (Throwable failure) {
                        accessFailed = true;
                        System.err.println("[m1tmc-agent] Mouse capture unavailable for this client: " + failure);
                    }
                }
                if (accessFailed || !mouseHook || !disconnectHook || login == null || game == null) {
                    expireCapture(false);
                    continue;
                }
                Armed state = armed.get();
                if (click != null && (state == null || click.armed.credentials != login || click.armed.revision != state.revision ||
                        click.armed.request != state.request || click.armed.context.connection != game.connection || click.armed.context.level != game.level)) {
                    continue;
                }
                long started = System.nanoTime();
                long[] control = exchange(login, click);
                applyControl(login, game, control[0], control[1], started);
            } catch (Throwable failure) {
                expireCapture(false);
            }
        }
    }

    private static long[] exchange(Credentials login, Click click) throws IOException {
        ByteBuffer message = ByteBuffer.allocate(INPUT_BYTES);
        message.put(new byte[] {'M', '1', 'I', '2'}).put(login.fingerprint).put(login.token);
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
        message.flip();
        ByteBuffer response = ByteBuffer.allocate(Long.BYTES * 2);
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
        return new long[] {response.getLong(), response.getLong()};
    }

    private static final class Access {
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

        Access(ClassLoader loader) throws Exception {
            try (InputStream resource = loader.getResourceAsStream("version.json")) {
                if (resource == null) {
                    throw new IOException("Missing client version identity");
                }
                String json = new String(AgentRuntime.read(resource, 65536), java.nio.charset.StandardCharsets.UTF_8);
                Matcher identity = Pattern.compile("\\\"id\\\"\\s*:\\s*\\\"([^\\\"]+)\\\"").matcher(json);
                if (!identity.find() || !release.equals(identity.group(1))) {
                    throw new IOException("Client release does not match the automatically resolved mappings");
                }
            }
            minecraft = mappings.field(loader, MOUSE, "minecraft");
            if (mappings.hasMember(MINECRAFT, "screen") && mappings.hasMember(MINECRAFT, "overlay")) {
                screen = mappings.field(loader, MINECRAFT, "screen");
                overlay = mappings.field(loader, MINECRAFT, "overlay");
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
            cameraLevel = mappings.field(loader, CAMERA, "level");
            x = mappings.field(loader, VECTOR, "x");
            y = mappings.field(loader, VECTOR, "y");
            z = mappings.field(loader, VECTOR, "z");
            connection = mappings.method(loader, MINECRAFT, "getConnection()");
            grabbed = mappings.method(loader, MOUSE, "isMouseGrabbed()");
            focused = mappings.method(loader, MINECRAFT, "isWindowActive()");
            getWindow = mappings.method(loader, MINECRAFT, "getWindow()");
            windowHandle = mappings.method(loader, WINDOW, mappings.firstMember(WINDOW, "getWindow()", "handle()"));
            camera = mappings.method(loader, RENDERER, mappings.firstMember(RENDERER, "getMainCamera()", "mainCamera()"));
            cameraPosition = mappings.method(loader, CAMERA, mappings.firstMember(CAMERA, "getPosition()", "position()"));
            cameraDirection = mappings.method(loader, CAMERA, mappings.firstMember(CAMERA, "getLookVector()", "forwardVector()"));
            Class<?> directionType = cameraDirection.getReturnType();
            String legacyVector = "com.mojang.math.Vector3f";
            if (mappings.hasType(legacyVector) && directionType.getName().equals(mappings.type(legacyVector))) {
                directionAxes = new Method[] {mappings.method(loader, legacyVector, "x()"),
                    mappings.method(loader, legacyVector, "y()"), mappings.method(loader, legacyVector, "z()")};
            } else {
                directionAxes = new Method[] {directionType.getMethod("x"), directionType.getMethod("y"), directionType.getMethod("z")};
            }
            buttonCode = new ClientHooks(mappings).buttonInfo
                ? mappings.method(loader, "net.minecraft.client.input.MouseButtonInfo", "button()") : null;
        }

        Context context(Object mouse) throws Exception {
            Object client = minecraft.get(mouse);
            Object world = level.get(client);
            Object listener = connection.invoke(client);
            return world == null || player.get(client) == null || listener == null ? null : new Context(mouse, listener, world);
        }

        boolean gameplay(Object mouse, long window) throws Exception {
            Object client = minecraft.get(mouse);
            Object currentScreen = screen == null ? screenMethod.invoke(gui.get(client)) : screen.get(client);
            Object currentOverlay = overlay == null ? overlayMethod.invoke(gui.get(client)) : overlay.get(client);
            return currentScreen == null && currentOverlay == null && (boolean)grabbed.invoke(mouse) &&
                (boolean)focused.invoke(client) && window == (long)windowHandle.invoke(getWindow.invoke(client));
        }

        double[][] camera(Object mouse) throws Exception {
            Object client = minecraft.get(mouse);
            Object main = camera.invoke(renderer.get(client));
            if (cameraLevel.get(main) != level.get(client)) {
                throw new IOException("Camera belongs to a different world");
            }
            Object position = cameraPosition.invoke(main);
            Object direction = cameraDirection.invoke(main);
            double[] origin = {x.getDouble(position), y.getDouble(position), z.getDouble(position)};
            double[] vector = new double[3];
            double length = 0;
            for (int axis = 0; axis < 3; ++axis) {
                vector[axis] = ((Number)directionAxes[axis].invoke(direction)).doubleValue();
                length += vector[axis] * vector[axis];
                if (!Double.isFinite(origin[axis]) || !Double.isFinite(vector[axis]) || Math.abs(origin[axis]) > 30000000) {
                    throw new IOException("Invalid camera");
                }
            }
            if (Math.abs(length - 1) > 0.001) {
                throw new IOException("Invalid camera direction");
            }
            return new double[][] {origin, vector};
        }
    }
}
