// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.TestSockets;
import java.nio.ByteBuffer;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Comparator;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.BooleanSupplier;
import java.util.stream.Collectors;
import java.util.stream.Stream;

public final class ClientInputTests {
    static boolean modernInput;

    public static void main(String[] arguments) throws Exception {
        Path directory = TestSockets.createDirectory("missing.sock");
        Path socket = directory.resolve("agent.sock");

        byte[] fingerprint = new byte[32];
        byte[] secret = new byte[16];
        Arrays.fill(fingerprint, (byte)0x31);
        Arrays.fill(secret, (byte)0x72);

        byte[] token = MessageDigest.getInstance("SHA-256").digest(secret);

        AtomicBoolean enabled = new AtomicBoolean(false);
        AtomicLong revision = new AtomicLong(0);
        AtomicLong readyReports = new AtomicLong();
        AtomicLong maximumDropped = new AtomicLong();
        AtomicLong acknowledgedRevision = new AtomicLong();
        AtomicLong acknowledgedRequest = new AtomicLong();

        AtomicBoolean saturating = new AtomicBoolean();

        CountDownLatch blocked = new CountDownLatch(1);
        CountDownLatch unblock = new CountDownLatch(1);

        AtomicBoolean running = new AtomicBoolean(true);
        CopyOnWriteArrayList<byte[]> events = new CopyOnWriteArrayList<byte[]>();
        CopyOnWriteArrayList<Long> responses = new CopyOnWriteArrayList<Long>();

        try (ServerSocketChannel server = TestSockets.open()) {
            TestSockets.bind(server, socket);

            Thread worker = new Thread(() -> {
                while (running.get()) {
                    try (SocketChannel channel = server.accept()) {
                        ByteBuffer message = ByteBuffer.allocate(196);

                        if (!TestSockets.readInput(channel, message, flags -> flags != 127 || readyReports.incrementAndGet() > 1)) {
                            continue;
                        }

                        require(!message.hasRemaining(), "Input messages must be complete.");

                        byte[] data = message.array();
                        require(Arrays.equals(Arrays.copyOfRange(data, 4, 36), fingerprint), "Input must retain its exact login fingerprint.");
                        require(Arrays.equals(Arrays.copyOfRange(data, 36, 68), token), "Input must authenticate using the login token.");

                        maximumDropped.accumulateAndGet(message.getLong(188), Math::max);
                        acknowledgedRevision.set(message.getLong(172));
                        acknowledgedRequest.set(message.getLong(180));

                        if (message.getLong(76) != 0) {
                            events.add(data);
                        }

                        long request = enabled.get() ? 7 : 0;
                        ByteBuffer reply = ByteBuffer.allocate(16).putLong(revision.get()).putLong(request);
                        reply.flip();

                        while (reply.hasRemaining()) {
                            channel.write(reply);
                        }

                        responses.add(request);

                        if (saturating.get() && acknowledgedRevision.get() == 1 && acknowledgedRequest.get() == 7) {
                            blocked.countDown();
                            require(unblock.await(80, TimeUnit.MILLISECONDS), "Queue saturation must finish within the live capture lease.");
                        }
                    } catch (Exception failure) {
                        if (running.get()) {
                            throw new RuntimeException(failure);
                        }
                    }
                }
            }, "input-test-server");

            worker.setDaemon(true);
            worker.start();

            Listener listener = new Listener();
            Mouse mouse = new Mouse();
            mouse.client.renderer.camera.level = mouse.client.level;

            mouse.turn(0);
            mouse.press(42, 0, 1, 0);

            require(mouse.gameplayPresses == 1, "A mouse class loaded before mapping provisioning must preserve normal gameplay.");

            login(fingerprint, secret, socket);
            ClientInputTestAgent.releaseDownload.countDown();
            mouse.turn(0);
            mouse.press(42, 0, 1, 0);

            require(mouse.gameplayPresses == 2, "Disarmed Minecraft input must retain its original behavior.");

            await(() -> {
                mouse.turn(0);
                return responses.contains(0L);
            }, "The real agent worker must contact the local channel.");

            await(() -> {
                mouse.turn(0);
                return readyReports.get() >= 2;
            }, "A rejected readiness report must retry even when the hooks have not changed.");

            revision.set(1);
            enabled.set(true);

            await(() -> {
                mouse.turn(0);
                return acknowledgedRevision.get() == 1 && acknowledgedRequest.get() == 7;
            }, "Capture must confirm the explicit arm revision after late hook installation and gameplay context discovery.");

            mouse.press(42, 0, 1, 0);
            mouse.press(42, 1, 1, 0);

            await(() -> events.size() == 2, "Repeated actual instrumented method calls must emit distinct click observations without rearming.");

            require(mouse.gameplayPresses == 2, "Armed left/right presses must skip gameplay dispatch.");

            ByteBuffer first = ByteBuffer.wrap(events.get(0));
            ByteBuffer second = ByteBuffer.wrap(events.get(1));

            require(first.getLong(68) == 7 && second.getLong(76) > first.getLong(76), "Clicks must carry request identity and increasing input sequence.");
            require(
                first.getDouble(92) == 10.5 &&
                first.getDouble(100) == 70.25 &&
                first.getDouble(116) == 1,
                "Clicks must contain the rendered camera position and direction."
            );

            mouse.client.screen = new Object();
            mouse.press(42, 0, 1, 0);

            mouse.client.screen = null;

            mouse.client.overlay = new Object();
            mouse.press(42, 1, 1, 0);
            mouse.client.overlay = null;

            mouse.grabbed = false;
            mouse.press(42, 0, 1, 0);
            mouse.grabbed = true;

            mouse.client.focused = false;
            mouse.press(42, 0, 1, 0);
            mouse.client.focused = true;

            mouse.press(99, 0, 1, 0);
            mouse.press(42, 2, 1, 0);

            require(mouse.gameplayPresses == 8, "GUI, overlay, ungrabbed, unfocused, other-window and unrelated button actions must pass through.");

            saturating.set(true);

            require(blocked.await(1, TimeUnit.SECONDS), "The worker must be paused while the input queue is saturated.");

            for (int click = 0; click < 256; ++click) {
                mouse.press(42, 0, 1, 0);
            }

            require(mouse.gameplayPresses == 8, "A saturated bounded input queue must never leak an armed press into gameplay.");

            saturating.set(false);
            unblock.countDown();

            await(() -> maximumDropped.get() > 0, "Dropped observations must be explicitly reported while capture remains armed.");

            revision.set(2);
            enabled.set(false);
            await(() -> acknowledgedRevision.get() == 2 && acknowledgedRequest.get() == 0, "Disabling must be acknowledged by the client before normal gameplay is confirmed.");

            mouse.press(42, 0, 1, 0);

            require(mouse.gameplayPresses == 9, "Disabling must restore gameplay and stop input observations.");

            await(() -> {
                mouse.turn(0);
                return readyReports.get() >= 2;
            }, "A rejected readiness report must retry even when the hooks have not changed.");

            revision.set(1);
            enabled.set(true);

            int staleReplies = responses.size();
            await(() -> responses.size() > staleReplies, "The old arm command must reach the client.");

            Thread.sleep(25);
            mouse.press(42, 0, 1, 0);

            require(mouse.gameplayPresses == 10, "An obsolete arm revision must not reactivate an acknowledged disabled request.");

            revision.set(3);
            await(() -> responses.get(responses.size() - 1) == 7, "A newer explicit request may rearm selection.");

            Thread.sleep(25);

            mouse.client.listener = new Object();

            mouse.turn(0);
            mouse.press(42, 0, 1, 0);

            require(mouse.gameplayPresses == 11, "A replaced client connection must not inherit the old session's capture ownership.");

            listener.disconnect(new Object());
            mouse.press(42, 1, 1, 0);

            require(mouse.gameplayPresses == 12, "Disconnect must immediately restore normal input.");

            login(fingerprint, secret, directory.resolve("missing.sock"));
            mouse.turn(0);
            Thread.sleep(200);
            mouse.press(42, 0, 1, 0);

            require(mouse.gameplayPresses == 13, "Unavailable local communication must fail open for gameplay.");

            running.set(false);
            disconnect();
            server.close();
            worker.join(1000);
        } finally {
            running.set(false);
            disconnect();

            Files.deleteIfExists(socket);
            Files.delete(directory);

            if (ClientInputTestAgent.cache != null) {
                try (Stream<Path> files = Files.walk(ClientInputTestAgent.cache)) {
                    for (Path path : files.sorted(Comparator.reverseOrder()).collect(Collectors.toList())) {
                        Files.delete(path);
                    }
                }
            }
        }

        System.out.println("Synthetic mapped Minecraft input tests passed (no real client mouse verification).");
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    private static void await(BooleanSupplier condition, String message) throws Exception {
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(3);

        while (!condition.getAsBoolean() && System.nanoTime() < deadline) {
            Thread.sleep(5);
        }

        require(condition.getAsBoolean(), message);
    }

    private static void login(byte[] fingerprint, byte[] secret, Path socket) throws Exception {
        ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
            .getMethod("login", byte[].class, byte[].class, Path.class).invoke(null, fingerprint, secret, socket);
    }

    private static void disconnect() throws Exception {
        ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
            .getMethod("disconnect").invoke(null);
    }

    public static final class Button {
        private final int button;
        public Button(int button) {
            this.button = button;
        }

        public int button() {
            return button;
        }
    }

    public static final class Gui {
        private final Client client;
        Gui(Client client) {
            this.client = client;
        }

        public Object screen() {
            return client.screen;
        }

        public Object overlay() {
            return client.overlay;
        }
    }
    public static final class Window {
        public long handle() {
            return 42;
        }
    }
    public static final class Position {
        public double x = 10.5;
        public double y = 70.25;
        public double z = -80.5;
    }
    public static final class Direction {
        public float x() {
            return 1;
        }

        public float y() {
            return 0;
        }

        public float z() {
            return 0;
        }
    }
    public static final class Camera {
        public Object level;
        public Position position() {
            return new Position();
        }

        public Direction direction() {
            return new Direction();
        }
    }
    public static final class Renderer {
        public final Camera camera = new Camera();
        public Camera camera() {
            return camera;
        }
    }
    public static final class Client {
        public final Gui gui = new Gui(this);
        public Object screen;
        public Object overlay;
        public Object level = new Object();
        public Object player = new Object();
        public Object listener = new Object();
        public boolean focused = true;
        public Renderer renderer = new Renderer();
        public Object connection() {
            return listener;
        }

        public boolean focused() {
            return focused;
        }

        public Window window() {
            return new Window();
        }
    }
    public static final class Mouse {
        public Client client = new Client();
        public boolean grabbed = true;
        public int gameplayPresses;
        public boolean grabbed() {
            return grabbed;
        }

        public void turn(double time) {
            turn();
        }

        public void turn() {
        }
        public void press(long window, int button, int action, int modifiers) {
            if (modernInput) {
                button(window, new Button(button), action);
            } else {
                ++gameplayPresses;
            }
        }

        public void button(long window, Button button, int action) {
            ++gameplayPresses;
        }
    }
    public static final class Listener {
        public void disconnect(Object reason) {
        }
    }
}
