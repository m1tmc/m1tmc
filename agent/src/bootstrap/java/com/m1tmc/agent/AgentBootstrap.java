// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import java.lang.instrument.Instrumentation;
import java.lang.reflect.Method;

public final class AgentBootstrap {
    private AgentBootstrap() {
    }

    public static void premain(String arguments, Instrumentation instrumentation) {
        install("premain", arguments, instrumentation);
    }

    public static void agentmain(String arguments, Instrumentation instrumentation) {
        install("agentmain", arguments, instrumentation);
    }

    private static void install(String entry, String arguments, Instrumentation instrumentation) {
        try {
            String version = System.getProperty("java.specification.version", "0");
            int major = Integer.parseInt(version.startsWith("1.") ? version.substring(2) : version);

            if (major < 8) {
                System.err.println("[m1tmc-agent] Disabled: Java 8 or newer is required. Minecraft startup will continue.");
                return;
            }

            Class<?> agent = Class.forName("com.m1tmc.agent.M1tmcAgent");
            Method entryPoint = agent.getMethod(entry, String.class, Instrumentation.class);
            entryPoint.invoke(null, arguments, instrumentation);
        } catch (Throwable failure) {
            System.err.println("[m1tmc-agent] Disabled: agent installation failed: " + failure);
        }
    }
}
