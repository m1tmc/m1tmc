// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import com.google.gson.JsonObject;
import com.m1tmc.agent.artifact.ArtifactCache;
import java.io.DataInputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.Map;
import java.util.jar.JarFile;

public final class AgentDistributionTests {
    public static void main(String[] arguments) throws Exception {
        try (JarFile jar = new JarFile(arguments[0])) {
            var attributes = jar.getManifest().getMainAttributes();
            String bootstrap = "com.m1tmc.agent.AgentBootstrap";

            if (!bootstrap.equals(attributes.getValue("Premain-Class")) || !bootstrap.equals(attributes.getValue("Agent-Class"))) {
                throw new AssertionError("Both agent entry points must use the safe bootstrap");
            }

            if (jar.getJarEntry("META-INF/m1tmc/LegacyGeometryMappings.json") == null) {
                throw new AssertionError("The single agent JAR must include its exact legacy client identities and mapping provenance");
            }

            if (!"m1tmc Java agent".equals(attributes.getValue("Implementation-Title")) || !arguments[2].equals(attributes.getValue("Implementation-Version"))) {
                throw new AssertionError("The agent must identify its Community version");
            }

            String[] notices = {
                "META-INF/m1tmc/LICENSE",
                "META-INF/LICENSE",
                "META-INF/NOTICE",
                "META-INF/licenses/ASM",
                "META-INF/m1tmc/gson/LICENSE",
                "META-INF/m1tmc/junixsocket/LICENSE",
                "META-INF/m1tmc/junixsocket/NOTICE",
                "META-INF/m1tmc/junixsocket/UPSTREAM"
            };

            for (String name : notices) {
                var entry = jar.getJarEntry(name);

                if (entry == null || entry.getSize() == 0) {
                    throw new AssertionError("Missing or empty bundled license notice: " + name);
                }
            }

            String extractor = "com/m1tmc/geometry/ExtractGeometry.class";
            String[] requiredClasses = {
                extractor,
                "com/m1tmc/agent/reference/EntityReferenceSetup.class",
                "com/m1tmc/agent/reference/JavaRuntimeDiscovery.class",
                "com/m1tmc/agent/artifact/ArtifactCache.class",
                "com/m1tmc/agent/client/EntityMappingBridge.class",
                "com/m1tmc/agent/client/ModernAccess.class"
            };

            for (String required : requiredClasses) {
                if (jar.getJarEntry(required) == null) {
                    throw new AssertionError("Missing packaged entity extraction class: " + required);
                }
            }

            String[] staleClasses = {
                "com/m1tmc/agent/ClientInputCapture.class",
                "com/m1tmc/agent/ClientInputCapture$ModernAccess.class",
                "com/m1tmc/agent/ClientMappingProvisioner.class",
                "com/m1tmc/agent/EntityReferenceSetup.class",
                "com/m1tmc/agent/EntityMappingBridge.class"
            };

            for (String stale : staleClasses) {
                if (jar.getJarEntry(stale) != null) {
                    throw new AssertionError("Obsolete agent class remains packaged: " + stale);
                }
            }

            Path source = Path.of(arguments[1]);

            var resources = Map.of(
                "META-INF/m1tmc/LICENSE", "LICENSE",
                "META-INF/m1tmc/LegacyGeometryMappings.json", "data-generation/LegacyGeometryMappings.json",
                "META-INF/m1tmc/ExtractGeometry.java", "data-generation/ExtractGeometry.java"
            );

            for (var resource : resources.entrySet()) {
                try (var input = jar.getInputStream(jar.getJarEntry(resource.getKey()))) {
                    if (!Arrays.equals(input.readAllBytes(), Files.readAllBytes(source.resolve(resource.getValue())))) {
                        throw new AssertionError("Bundled Community resource differs from source: " + resource.getKey());
                    }
                }
            }

            try (var input = jar.getInputStream(jar.getJarEntry("META-INF/m1tmc/LegacyGeometryMappings.json"))) {
                JsonObject registry = ArtifactCache.json(input.readAllBytes());

                if (registry.has("license") || !"mixed".equals(registry.get("provenance").getAsString())) {
                    throw new AssertionError("The historical registry must declare provenance per source");
                }

                for (var release : registry.getAsJsonObject("releases").entrySet()) {
                    JsonObject definition = release.getValue().getAsJsonObject();

                    if (
                        definition.has("official_selection_bridge") &&
                        (definition.has("selection") ||
                            !definition.has("selection_sha256") ||
                            !definition.get("selection_sha256").getAsString().matches("[a-f0-9]{64}"))
                    ) {
                        throw new AssertionError("Officially bridged selections must be generated locally: " + release.getKey());
                    }
                }
            }

            if (
                jar.getJarEntry("lib/amd64-Linux-clang/jni/libjunixsocket-native-2.11.1.so") == null ||
                jar.getJarEntry("lib/amd64-Windows10-clang/jni/junixsocket-native-2.11.1.dll") == null
            ) {
                throw new AssertionError("The Java 8 transport must include native libraries for the release platforms");
            }

            for (var entries = jar.entries(); entries.hasMoreElements();) {
                var entry = entries.nextElement();

                if (entry.getName().endsWith(".py")) {
                    throw new AssertionError("Runtime bridge generation must use the packaged Java classes: " + entry.getName());
                }

                if (!entry.getName().endsWith(".class") || entry.getName().startsWith("META-INF/versions/")) {
                    continue;
                }

                try (var input = new DataInputStream(jar.getInputStream(entry))) {
                    if (input.readInt() != 0xcafebabe) {
                        throw new AssertionError("Invalid class file: " + entry.getName());
                    }

                    input.readUnsignedShort();
                    int major = input.readUnsignedShort();
                    int maximum = extractor.equals(entry.getName()) ? 61 : 52;

                    if (major > maximum) {
                        throw new AssertionError("Class exceeds its supported JVM: " + entry.getName() + " (" + major + ")");
                    }
                }
            }
        }

        System.out.println("Packaged agent notices, resources, entry points and Java 8 base classes/dependencies verified.");
    }
}
