// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.AgentLogin;
import com.m1tmc.agent.TestSockets;
import java.awt.Robot;
import java.awt.event.InputEvent;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.lang.reflect.Field;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.util.Arrays;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import javax.crypto.Cipher;

public final class NativeMouseInputTests {
    private static Class<?> display;
    private static Class<?> mouse;

    public static void main(String[] args) throws Exception {
        display = Class.forName("org.lwjgl.opengl.Display");
        mouse = Class.forName("org.lwjgl.input.Mouse");
        display.getMethod("setTitle", String.class).invoke(null, "m1tmc native input fixture");
        display.getMethod("create").invoke(null);

        Process focus = new ProcessBuilder("xdotool", "search", "--name", "^m1tmc native input fixture$", "windowfocus", "--sync").start();

        if (!focus.waitFor(5, TimeUnit.SECONDS) || focus.exitValue() != 0) {
            throw new AssertionError("Native fixture must receive real window focus");
        }

        mouse.getMethod("setGrabbed", boolean.class).invoke(null, true);

        Field thread = LegacyInputTests.class.getDeclaredField("clientThread");
        thread.setAccessible(true);
        thread.set(null, Thread.currentThread());

        LegacyInputTests.Client client = new LegacyInputTests.Client();

        Path directory = TestSockets.createDirectory("agent.sock");
        Path socket = directory.resolve("agent.sock");

        Process server = new ProcessBuilder(args[0], socket.toString(), "--selection").redirectError(ProcessBuilder.Redirect.INHERIT).start();

        try {
            AtomicBoolean ready = new AtomicBoolean();
            AtomicBoolean armed = new AtomicBoolean();
            AtomicInteger clicks = new AtomicInteger();

            Thread reader = new Thread(() -> {
                try (BufferedReader input = new BufferedReader(new InputStreamReader(server.getInputStream()))) {
                    String line;
                    while ((line = input.readLine()) != null) {
                        if (line.equals("READY")) {
                            ready.set(true);
                        }

                        if (line.equals("ARMED")) {
                            armed.set(true);
                        }

                        if (line.startsWith("CLICK")) {
                            clicks.incrementAndGet();
                        }
                    }
                } catch (Exception failure) {
                    throw new AssertionError(failure);
                }
            });

            reader.setDaemon(true);
            reader.start();

            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(15);

            while (!ready.get() && System.nanoTime() < deadline) {
                frame(client);
            }

            if (!ready.get()) {
                throw new AssertionError("Native IPC server did not start");
            }

            System.setProperty("m1tmc.agent.socket", socket.toString());

            byte[] secret = new byte[16];
            Arrays.fill(secret, (byte) 0x72);

            KeyPairGenerator generator = KeyPairGenerator.getInstance("RSA");
            generator.initialize(1024);
            KeyPair key = generator.generateKeyPair();

            Cipher cipher = Cipher.getInstance("RSA/ECB/PKCS1Padding");
            cipher.init(Cipher.ENCRYPT_MODE, key.getPublic());

            AgentLogin.observe(key.getPublic(), secret, cipher.doFinal(secret));

            while (!armed.get() && System.nanoTime() < deadline) {
                frame(client);
            }

            if (!armed.get() || !((Boolean) display.getMethod("isActive").invoke(null))) {
                throw new AssertionError("Selection must arm in a focused gameplay window");
            }

            Robot robot = new Robot();

            for (int click = 0; click < 4; ++click) {
                robot.mousePress(InputEvent.BUTTON1_DOWN_MASK);

                for (int held = 0; held < 10; ++held) {
                    frame(client);
                }

                robot.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);

                for (int released = 0; released < 10; ++released) {
                    frame(client);
                }
            }

            while (clicks.get() < 4 && System.nanoTime() < deadline) {
                frame(client);
            }

            if (clicks.get() != 4 || client.gameplay != 4) {
                throw new AssertionError("Each real native press must reach gameplay and authenticated capture exactly once");
            }

            System.out.println("PASS: real LWJGL polling, consumed native events, frame boundaries and authenticated IPC");
        } finally {
            ClientInputCapture.disconnect();

            server.getOutputStream().write("STOP\n".getBytes("UTF-8"));
            server.getOutputStream().flush();

            if (!server.waitFor(5, TimeUnit.SECONDS)) {
                server.destroyForcibly();
            }

            display.getMethod("destroy").invoke(null);

            Files.deleteIfExists(socket);

            Files.deleteIfExists(directory.resolve("agent.sock.lock"));

            Files.deleteIfExists(directory);
        }
    }

    private static void frame(LegacyInputTests.Client client) throws Exception {
        display.getMethod("processMessages").invoke(null);
        mouse.getMethod("poll").invoke(null);
        client.tick();
        client.renderer.target(0.5f);
        Thread.sleep(5);
    }
}
