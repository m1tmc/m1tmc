// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import net.bytebuddy.asm.Advice;

public final class LegacyInputAdvice {
    @Advice.OnMethodEnter(suppress = Throwable.class)
    public static void enter(@Advice.This Object client) throws Throwable {
        ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
            .getMethod("frame", Object.class).invoke(null, client);
    }

    public static final class Target {
        @Advice.OnMethodExit(suppress = Throwable.class)
        public static void exit(@Advice.This Object renderer, @Advice.Argument(0) float partialTick) throws Throwable {
            ClassLoader.getSystemClassLoader().loadClass("com.m1tmc.agent.client.ClientInputCapture")
                .getMethod("legacyFrame", Object.class, float.class).invoke(null, renderer, partialTick);
        }
    }
}
