// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.nio.file.Files;
import java.util.concurrent.TimeUnit;

public final class ClientInputFailureTests {
    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    public static void main(String[] arguments) throws Exception {
        var listener = new ClientInputTests.Listener();
        var mouse = new ClientInputTests.Mouse();
        var failed = ClientInputCapture.class.getDeclaredField("accessFailed");
        failed.setAccessible(true);
        try {
            mouse.press(42, 0, 1, 0);
            ClientInputTestAgent.releaseDownload.countDown();
            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(3);
            while (!failed.getBoolean(null) && System.nanoTime() < deadline) {
                Thread.sleep(5);
            }
            require(failed.getBoolean(null), "An incompatible real transformation must mark capture unavailable.");
            mouse.turn(0);
            mouse.press(42, 0, 1, 0);
            mouse.press(42, 1, 1, 0);
            listener.disconnect(new Object());
            require(mouse.gameplayPresses == 3, "Failed mouse transformation must preserve ordinary gameplay input.");
            var access = ClientInputCapture.class.getDeclaredField("access");
            access.setAccessible(true);
            require(access.get(null) == null, "Partial hook installation must never advertise initialized camera capture.");
        } finally {
            ClientInputCapture.disconnect();
            try (var files = Files.walk(ClientInputTestAgent.cache)) {
                for (var path : files.sorted(java.util.Comparator.reverseOrder()).toList()) {
                    Files.delete(path);
                }
            }
        }
        System.out.println("Incompatible mouse transformation preserves gameplay and withholds capture availability.");
    }
}
