// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.AgentProtocolTests;
import java.lang.reflect.Field;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.concurrent.TimeUnit;
import java.util.stream.Collectors;
import java.util.stream.Stream;

public final class ClientInputFailureTests {
    public static void main(String[] arguments) throws Exception {
        ClientInputTests.Listener listener = new ClientInputTests.Listener();
        ClientInputTests.Mouse mouse = new ClientInputTests.Mouse();

        Field failed = ClientInputCapture.class.getDeclaredField("accessFailed");
        failed.setAccessible(true);

        try {
            mouse.press(42, 0, 1, 0);
            ClientInputTestAgent.releaseDownload.countDown();

            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(3);

            while (!failed.getBoolean(null) && System.nanoTime() < deadline) {
                Thread.sleep(5);
            }

            require(failed.getBoolean(null), "An incompatible real transformation must mark capture unavailable.");

            Field hook = ClientInputCapture.class.getDeclaredField("mouseHook");
            hook.setAccessible(true);

            require(!hook.getBoolean(null), "An incompatible mouse method must never be reported as installed.");

            mouse.turn(0);
            mouse.press(42, 0, 1, 0);
            mouse.press(42, 1, 1, 0);
            listener.disconnect(new Object());

            require(mouse.gameplayPresses == 3, "Failed mouse transformation must preserve ordinary gameplay input.");

            Field access = ClientInputCapture.class.getDeclaredField("access");
            access.setAccessible(true);

            require(access.get(null) == null, "Partial hook installation must never advertise initialized camera capture.");

            AgentProtocolTests.main(new String[0]);
        } finally {
            ClientInputCapture.disconnect();

            try (Stream<Path> files = Files.walk(ClientInputTestAgent.cache)) {
                for (Path path : files.sorted(Comparator.reverseOrder()).collect(Collectors.toList())) {
                    Files.delete(path);
                }
            }
        }

        System.out.println("Incompatible mouse transformation preserves gameplay and withholds capture availability.");
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }
}
