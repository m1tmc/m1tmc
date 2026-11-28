// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import java.lang.reflect.Field;

public final class TransportFailureTests {
    public static void main(String[] arguments) throws Exception {
        Field failed = ClientInputCapture.class.getDeclaredField("accessFailed");
        failed.setAccessible(true);

        if (!failed.getBoolean(null)) {
            throw new AssertionError("A failed transport preflight must mark capture unavailable");
        }

        for (String name : new String[] {"mouseHook", "disconnectHook"}) {
            Field hook = ClientInputCapture.class.getDeclaredField(name);
            hook.setAccessible(true);

            if (hook.getBoolean(null)) {
                throw new AssertionError("Failed initialization must not install client hooks");
            }
        }

        if (ClientInputCapture.mouse(new Object(), 42, 0, 1)) {
            throw new AssertionError("Failed initialization must preserve ordinary mouse input");
        }

        System.out.println("Application startup continues after unavailable transport; no active capture or input suppression.");
    }
}
