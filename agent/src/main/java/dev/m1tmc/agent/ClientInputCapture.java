// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.net.StandardProtocolFamily;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.SocketChannel;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class ClientInputCapture {
    private static final String MINECRAFT = "net.minecraft.client.Minecraft";
    private static final String MOUSE = "net.minecraft.client.MouseHandler";
    private static final String CAMERA = "net.minecraft.client.Camera";
    private static final String RENDERER = "net.minecraft.client.renderer.GameRenderer";
    private static final String VECTOR = "net.minecraft.world.phys.Vec3";
    private static final String WINDOW = "com.mojang.blaze3d.platform.Window";
    private static final int INPUT_BYTES = 4 + 32 + 32 + Long.BYTES * 3 + Double.BYTES * 6 + 32;
    private static final long LEASE_NANOS = TimeUnit.MILLISECONDS.toNanos(150);
    private static final ArrayBlockingQueue<Click> clicks = new ArrayBlockingQueue<>(64);
    private static volatile Credentials credentials;
    private static volatile Context context;
    private static volatile Object loginConnection;
    private static volatile boolean accessFailed;
    private static volatile ClassLoader clientLoader;
    private static volatile Armed armed;
    private static volatile Access access;
    private static ClientMappings mappings;
    private static String release;
    private static long sequence;

    private record Credentials(byte[] fingerprint, byte[] token, Path socket) {}
    private record Context(Object mouse, Object connection, Object level) {}
    private record Armed(Credentials credentials, Context context, long request, long expires) {}
    private record Click(Armed armed, long sequence, long timestamp, double[] origin, double[] direction) {}

    private ClientInputCapture() {}

    static void configure(ClientMappings next, String version) {
        mappings = next;
        release = version;
        Thread worker = new Thread(ClientInputCapture::run, "m1tmc-block-selection");
        worker.setDaemon(true);
        worker.start();
    }

    public static void login(byte[] fingerprint, byte[] secret, Path socket) throws Exception {
        if (mappings == null) {
            return;
        }
        armed = null;
        context = null;
        clicks.clear();
        loginConnection = null;
        credentials = new Credentials(fingerprint.clone(), MessageDigest.getInstance("SHA-256").digest(secret), socket);
    }

    public static void disconnect() {
        credentials = null;
        loginConnection = null;
        armed = null;
        context = null;
        clicks.clear();
    }

    public static void frame(Object mouse) {
        if (accessFailed) {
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
                armed = null;
            }
            context = next;
        } catch (Throwable failure) {
            if (access == null) {
                accessFailed = true;
                System.err.println("[m1tmc-agent] Mouse capture unavailable for this client: " + failure);
            }
            armed = null;
            context = null;
        }
    }

    public static boolean mouse(Object mouse, long window, int button, int action) {
        if (action != 1 || (button != 0 && button != 1)) {
            return false;
        }
        Armed selection = armed;
        Access current = access;
        if (selection == null || current == null || selection.credentials != credentials || System.nanoTime() >= selection.expires) {
            return false;
        }
        try {
            Context actual = current.context(mouse);
            if (actual == null || actual.connection != selection.context.connection || actual.level != selection.context.level ||
                    !current.gameplay(mouse, window)) {
                return false;
            }
            double[][] camera = current.camera(mouse);
            Click click = new Click(selection, ++sequence, System.currentTimeMillis(), camera[0], camera[1]);
            return clicks.offer(click);
        } catch (Throwable failure) {
            armed = null;
            return false;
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
                if (login == null || game == null) {
                    armed = null;
                    continue;
                }
                if (click != null && (click.armed.credentials != login || click.armed.context.connection != game.connection ||
                        click.armed.context.level != game.level)) {
                    continue;
                }
                long started = System.nanoTime();
                long request = exchange(login, click);
                if (credentials == login && context != null && context.connection == game.connection && context.level == game.level) {
                    armed = request == 0 ? null : new Armed(login, game, request, started + LEASE_NANOS);
                }
            } catch (Throwable failure) {
                armed = null;
            }
        }
    }

    private static long exchange(Credentials login, Click click) throws IOException {
        ByteBuffer message = ByteBuffer.allocate(INPUT_BYTES);
        message.put(new byte[] {'M', '1', 'I', '1'}).put(login.fingerprint).put(login.token);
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
        message.position(message.capacity());
        message.flip();
        ByteBuffer response = ByteBuffer.allocate(Long.BYTES);
        long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(100);
        try (SocketChannel channel = SocketChannel.open(StandardProtocolFamily.UNIX); Selector selector = Selector.open()) {
            channel.configureBlocking(false);
            boolean connected = channel.connect(UnixDomainSocketAddress.of(login.socket));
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
        return response.flip().getLong();
    }

    private static final class Access {
        final Field minecraft;
        final Field screen;
        final Field overlay;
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

        Access(ClassLoader loader) throws Exception {
            try (var resource = loader.getResourceAsStream("version.json")) {
                if (resource == null) {
                    throw new IOException("Missing client version identity");
                }
                String json = new String(resource.readNBytes(65536), java.nio.charset.StandardCharsets.UTF_8);
                Matcher identity = Pattern.compile("\\\"id\\\"\\s*:\\s*\\\"([^\\\"]+)\\\"").matcher(json);
                if (!identity.find() || !release.equals(identity.group(1))) {
                    throw new IOException("Client release does not match configured mappings");
                }
            }
            minecraft = mappings.field(loader, MOUSE, "minecraft");
            screen = mappings.field(loader, MINECRAFT, "screen");
            overlay = mappings.field(loader, MINECRAFT, "overlay");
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
            windowHandle = mappings.method(loader, WINDOW, "getWindow()");
            camera = mappings.method(loader, RENDERER, "getMainCamera()");
            cameraPosition = mappings.method(loader, CAMERA, "getPosition()");
            cameraDirection = mappings.method(loader, CAMERA, "getLookVector()");
            Class<?> directionType = cameraDirection.getReturnType();
            directionAxes = new Method[] {directionType.getMethod("x"), directionType.getMethod("y"), directionType.getMethod("z")};
        }

        Context context(Object mouse) throws Exception {
            Object client = minecraft.get(mouse);
            Object world = level.get(client);
            Object listener = connection.invoke(client);
            return world == null || player.get(client) == null || listener == null ? null : new Context(mouse, listener, world);
        }

        boolean gameplay(Object mouse, long window) throws Exception {
            Object client = minecraft.get(mouse);
            return screen.get(client) == null && overlay.get(client) == null && (boolean)grabbed.invoke(mouse) &&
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
