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
            if (jar.getJarEntry("META-INF/m1tmc/LegacyGeometryMappings.json") == null) {
                throw new AssertionError("The single agent JAR must include its exact legacy client identities and mapping provenance");
            }
            for (String name : new String[] {"LICENSE", "NOTICE", "UPSTREAM"}) {
                if (jar.getJarEntry("META-INF/m1tmc/junixsocket/" + name) == null) {
                    throw new AssertionError("Missing bundled transport notice: " + name);
                }
            }
            if (jar.getJarEntry("lib/amd64-Linux-clang/jni/libjunixsocket-native-2.11.1.so") == null ||
                    jar.getJarEntry("lib/amd64-Windows10-clang/jni/junixsocket-native-2.11.1.dll") == null) {
                throw new AssertionError("The Java 8 transport must include native libraries for the release platforms");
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
                    if (major > 52) {
                        throw new AssertionError("Class exceeds its supported JVM: " + entry.getName() + " (" + major + ")");
                    }
                }
            }
        }
        System.out.println("Packaged agent entry points and Java 8 base classes/dependencies verified.");
    }
}
