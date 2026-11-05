// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.net.StandardProtocolFamily;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.BooleanSupplier;

public final class ClientInputTests {
    public static final class Window {
        public long handle() { return 42; }
    }
    public static final class Position {
        public double x = 10.5;
        public double y = 70.25;
        public double z = -80.5;
    }
    public static final class Direction {
        public float x() { return 1; }
        public float y() { return 0; }
        public float z() { return 0; }
    }
    public static final class Camera {
        public Object level;
        public Position position() { return new Position(); }
        public Direction direction() { return new Direction(); }
    }
    public static final class Renderer {
        public final Camera camera = new Camera();
        public Camera camera() { return camera; }
    }
    public static final class Client {
        public Object screen;
        public Object overlay;
        public Object level = new Object();
        public Object player = new Object();
        public Object listener = new Object();
        public boolean focused = true;
        public Renderer renderer = new Renderer();
        public Object connection() { return listener; }
        public boolean focused() { return focused; }
        public Window window() { return new Window(); }
    }
    public static final class Mouse {
        public Client client = new Client();
        public boolean grabbed = true;
        public int gameplayPresses;
        public boolean grabbed() { return grabbed; }
        public void turn(double time) {}
        public void press(long window, int button, int action, int modifiers) { ++gameplayPresses; }
    }
    public static final class Listener {
        public void disconnect(Object reason) {}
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

    public static void main(String[] arguments) throws Exception {
        var directory = Files.createTempDirectory("m1tmc-input-");
        var socket = directory.resolve("agent.sock");
        byte[] fingerprint = new byte[32];
        byte[] secret = new byte[16];
        Arrays.fill(fingerprint, (byte)0x31);
        Arrays.fill(secret, (byte)0x72);
        byte[] token = MessageDigest.getInstance("SHA-256").digest(secret);
        AtomicBoolean enabled = new AtomicBoolean(false);
        AtomicBoolean running = new AtomicBoolean(true);
        var events = new CopyOnWriteArrayList<byte[]>();
        var responses = new CopyOnWriteArrayList<Long>();
        try (var server = ServerSocketChannel.open(StandardProtocolFamily.UNIX)) {
            server.bind(UnixDomainSocketAddress.of(socket));
            Thread worker = new Thread(() -> {
                while (running.get()) {
                    try (SocketChannel channel = server.accept()) {
                        ByteBuffer message = ByteBuffer.allocate(172);
                        while (message.hasRemaining() && channel.read(message) >= 0) {}
                        require(!message.hasRemaining(), "Input messages must be complete.");
                        byte[] data = message.array();
                        require(Arrays.equals(Arrays.copyOfRange(data, 4, 36), fingerprint), "Input must retain its exact login fingerprint.");
                        require(Arrays.equals(Arrays.copyOfRange(data, 36, 68), token), "Input must authenticate using the login token.");
                        if (message.getLong(76) != 0) {
                            events.add(data);
                        }
                        long request = enabled.get() ? 7 : 0;
                        ByteBuffer reply = ByteBuffer.allocate(8).putLong(request).flip();
                        while (reply.hasRemaining()) {
                            channel.write(reply);
                        }
                        responses.add(request);
                    } catch (Exception failure) {
                        if (running.get()) {
                            throw new RuntimeException(failure);
                        }
                    }
                }
            }, "input-test-server");
            worker.setDaemon(true);
            worker.start();
            Mouse mouse = new Mouse();
            mouse.client.renderer.camera.level = mouse.client.level;
            mouse.turn(0);
            ClientInputCapture.login(fingerprint, secret, socket);
            mouse.turn(0);
            mouse.press(42, 0, 1, 0);
            require(mouse.gameplayPresses == 1, "Disarmed Minecraft input must retain its original behavior.");
            await(() -> {
                mouse.turn(0);
                return responses.contains(0L);
            }, "The real agent worker must contact the local channel.");
            enabled.set(true);
            await(() -> responses.contains(7L), "Capture must receive an explicit arm acknowledgement.");
            Thread.sleep(30);
            mouse.press(42, 0, 1, 0);
            mouse.press(42, 1, 1, 0);
            await(() -> events.size() == 2, "Repeated actual instrumented method calls must emit distinct click observations without rearming.");
            require(mouse.gameplayPresses == 1, "Armed left/right presses must skip gameplay dispatch.");
            ByteBuffer first = ByteBuffer.wrap(events.get(0));
            ByteBuffer second = ByteBuffer.wrap(events.get(1));
            require(first.getLong(68) == 7 && second.getLong(76) > first.getLong(76), "Clicks must carry request identity and increasing input sequence.");
            require(first.getDouble(92) == 10.5 && first.getDouble(100) == 70.25 && first.getDouble(116) == 1,
                "Clicks must contain the rendered camera position and direction.");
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
            require(mouse.gameplayPresses == 7, "GUI, overlay, ungrabbed, unfocused, other-window and unrelated button actions must pass through.");
            int replies = responses.size();
            enabled.set(false);
            await(() -> responses.size() > replies && responses.get(responses.size() - 1) == 0, "Disabling must revoke the agent's arm acknowledgement.");
            Thread.sleep(25);
            mouse.press(42, 0, 1, 0);
            require(mouse.gameplayPresses == 8 && events.size() == 2, "Disabling must restore gameplay and stop input observations.");
            enabled.set(true);
            await(() -> responses.get(responses.size() - 1) == 7, "Selection must be explicitly rearmed.");
            Thread.sleep(25);
            mouse.client.listener = new Object();
            mouse.turn(0);
            mouse.press(42, 0, 1, 0);
            require(mouse.gameplayPresses == 9, "A replaced client connection must not inherit the old session's capture ownership.");
            new Listener().disconnect(new Object());
            mouse.press(42, 1, 1, 0);
            require(mouse.gameplayPresses == 10, "Disconnect must immediately restore normal input.");
            ClientInputCapture.login(fingerprint, secret, directory.resolve("missing.sock"));
            mouse.turn(0);
            Thread.sleep(200);
            mouse.press(42, 0, 1, 0);
            require(mouse.gameplayPresses == 11, "Unavailable local communication must fail open for gameplay.");
            running.set(false);
            ClientInputCapture.disconnect();
            server.close();
            worker.join(1000);
        } finally {
            running.set(false);
            ClientInputCapture.disconnect();
            Files.deleteIfExists(socket);
            Files.delete(directory);
        }
        System.out.println("Synthetic mapped Minecraft input tests passed (no real client mouse verification).");
    }
}
