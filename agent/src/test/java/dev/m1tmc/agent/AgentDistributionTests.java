// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.DataInputStream;
import java.util.jar.JarFile;

public final class AgentDistributionTests {
    public static void main(String[] arguments) throws Exception {
        try (JarFile jar = new JarFile(arguments[0])) {
            var attributes = jar.getManifest().getMainAttributes();
            String bootstrap = "dev.m1tmc.agent.AgentBootstrap";
            if (!bootstrap.equals(attributes.getValue("Premain-Class")) || !bootstrap.equals(attributes.getValue("Agent-Class"))) {
                throw new AssertionError("Both agent entry points must use the safe bootstrap");
            }
            for (var entries = jar.entries(); entries.hasMoreElements();) {
                var entry = entries.nextElement();
                if (!entry.getName().endsWith(".class") || entry.getName().startsWith("META-INF/versions/")) {
                    continue;
                }
                try (var input = new DataInputStream(jar.getInputStream(entry))) {
                    if (input.readInt() != 0xcafebabe) {
                        throw new AssertionError("Invalid class file: " + entry.getName());
                    }
                    input.readUnsignedShort();
                    int major = input.readUnsignedShort();
                    int maximum = entry.getName().equals(bootstrap.replace('.', '/') + ".class") ? 52 : 61;
                    if (major > maximum) {
                        throw new AssertionError("Class exceeds its supported JVM: " + entry.getName() + " (" + major + ")");
                    }
                }
            }
        }
        System.out.println("Packaged agent entry points, Java 8 bootstrap and Java 17 base classes/dependencies verified.");
    }
}
