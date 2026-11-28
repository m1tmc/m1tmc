// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import net.bytebuddy.asm.Advice;

public final class MouseInputAdvice {
    @Advice.OnMethodEnter(skipOn = Advice.OnNonDefaultValue.class, suppress = Throwable.class)
    public static boolean enter(@Advice.This Object mouse, @Advice.Argument(0) long window, @Advice.Argument(1) int button, @Advice.Argument(2) int action) throws Throwable {
        return (boolean)ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
            .getMethod("mouse", Object.class, long.class, int.class, int.class)
            .invoke(null, mouse, window, button, action);
    }

    public static final class ButtonInfo {
        @Advice.OnMethodEnter(skipOn = Advice.OnNonDefaultValue.class, suppress = Throwable.class)
        public static boolean enter(@Advice.This Object mouse, @Advice.Argument(0) long window, @Advice.Argument(1) Object button, @Advice.Argument(2) int action) throws Throwable {
            return (boolean)ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
                .getMethod("button", Object.class, long.class, Object.class, int.class)
                .invoke(null, mouse, window, button, action);
        }
    }

    public static final class Frame {
        @Advice.OnMethodExit(suppress = Throwable.class)
        public static void exit(@Advice.This Object mouse) throws Throwable {
            ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
                .getMethod("frame", Object.class).invoke(null, mouse);
        }
    }

    public static final class Disconnect {
        @Advice.OnMethodEnter(suppress = Throwable.class)
        public static void enter() throws Throwable {
            ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
                .getMethod("disconnect").invoke(null);
        }
    }
}
