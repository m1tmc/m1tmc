// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.lang.instrument.Instrumentation;

public final class AgentBootstrap {
    private AgentBootstrap() {}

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
            if (major < 17) {
                System.err.println("[m1tmc-agent] Disabled: Java 17 or newer is required for the local agent socket. Minecraft startup will continue.");
                return;
            }
            Class.forName("dev.m1tmc.agent.M1tmcAgent").getMethod(entry, String.class, Instrumentation.class)
                .invoke(null, arguments, instrumentation);
        } catch (Throwable failure) {
            System.err.println("[m1tmc-agent] Disabled: agent installation failed: " + failure);
        }
    }
}
