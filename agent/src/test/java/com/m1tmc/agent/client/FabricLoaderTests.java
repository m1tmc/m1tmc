// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.m1tmc.agent.AgentProtocolTests;
import com.m1tmc.agent.AgentRuntime;
import com.m1tmc.agent.M1tmcAgent;
import java.io.IOException;
import java.lang.reflect.Field;
import java.net.JarURLConnection;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.security.MessageDigest;
import java.util.Set;
import java.util.concurrent.TimeUnit;

public final class FabricLoaderTests {
    public static void main(String[] arguments) throws Exception {
        if ((arguments.length != 2 && arguments.length != 3) || ClientInputTestAgent.instrumentation == null) {
            throw new IllegalArgumentException("Expected official client JAR and mapping cache, with the artifact test agent and Fabric dependencies on the classpath");
        }

        String expectedRelease;

        try (URLClassLoader official = new URLClassLoader(new URL[] {Paths.get(arguments[0]).toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
            expectedRelease = ClientMappingProvisioner.detectRelease(official);

            if (expectedRelease == null) {
                expectedRelease = new ClientMappingProvisioner(Paths.get(arguments[1]), (uri, limit) -> {
                    throw new IOException("Historical identity must use the pinned local artifact");
                }).resolve(official).release();
            }

            ClientMappingProvisioner.verifyExpectedClient(official, expectedRelease);
        }

        Path directory = Files.createTempDirectory("m1tmc-fabric-loader-");
        System.setProperty("fabric.gameJarPath.client", Paths.get(arguments[0]).toAbsolutePath().toString());
        System.setProperty("fabric.unitTest", "true");

        Class<?> environment = Class.forName("net.fabricmc.api.EnvType");
        Object client = environment.getField("CLIENT").get(null);

        Class<?> knot = Class.forName("net.fabricmc.loader.impl.launch.knot.Knot");
        Object launcher = knot.getConstructor(environment).newInstance(client);

        ClassLoader loader = (ClassLoader)knot.getMethod("init", String[].class).invoke(launcher,
            (Object)new String[] {"--gameDir", directory.toString()});

        Class<?> api = Class.forName("net.fabricmc.loader.api.FabricLoader");
        Object fabric = api.getMethod("getInstance").invoke(null);

        if (api.getMethod("getGameInstance").invoke(fabric) != null) {
            throw new AssertionError("The controlled loader check must not construct a Minecraft client");
        }

        JsonObject definition = FabricCatalogTests.releases().getAsJsonObject(expectedRelease);
        boolean legacyFabric = definition.has("legacy_fabric_selection");
        JsonObject configuration = definition.getAsJsonObject(legacyFabric ? "legacy_fabric_selection" : "fabric_selection");
        String expectedNamespace = configuration.get("runtime_namespace").getAsString();

        String release = ClientMappingProvisioner.detectRelease(loader);

        if (release == null) {
            release = FabricRuntime.release(loader);
        }

        FabricRuntime runtime = FabricRuntime.detect(loader, release);

        if (
            runtime == null ||
            !runtime.namespace.equals(expectedNamespace) ||
            !release.equals(expectedRelease)
        ) {
            throw new AssertionError("The real production Loader must identify the exact " + expectedNamespace + " runtime for " + expectedRelease);
        }

        if (legacyFabric) {
            runtime.verifyConfiguration(loader, configuration);

            for (String kind : new String[] {"loader", "intermediary"}) {
                JsonObject modified = new JsonParser().parse(configuration.toString()).getAsJsonObject();
                modified.getAsJsonObject(kind).addProperty("source_sha256", "0000000000000000000000000000000000000000000000000000000000000000");

                try {
                    runtime.verifyConfiguration(loader, modified);
                    throw new AssertionError("A mismatched Legacy Fabric " + kind + " must be rejected");
                } catch (UnsupportedOperationException expected) {
                    if (!expected.getMessage().contains("verified configuration for this release")) {
                        throw expected;
                    }
                }
            }

            if (!FabricRuntime.originalClient(loader).toRealPath().equals(Paths.get(arguments[0]).toRealPath())) {
                throw new AssertionError("Loader must retain the exact original client before remapping");
            }
        } else {
            verifyConfiguration(loader, release);
        }

        ClientMappingProvisioner provisioner = new ClientMappingProvisioner(Paths.get(arguments[1]), (uri, limit) -> {
            throw new IOException("The controlled Loader test requires previously verified cached artifacts: " + uri);
        });

        M1tmcAgent.install(ClientInputTestAgent.instrumentation, provisioner);
        Class.forName("net.minecraft.client.main.Main", false, loader);

        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10);

        while (
            (!Boolean.TRUE.equals(capture("mouseHook")) || !Boolean.TRUE.equals(capture("disconnectHook"))) &&
            !Boolean.TRUE.equals(capture("accessFailed")) &&
            System.nanoTime() < deadline
        ) {
            Thread.sleep(10);
        }

        ClientMappings mappings = (ClientMappings)capture("mappings");

        if (
            mappings == null ||
            !mappings.clientTargets() ||
            Boolean.TRUE.equals(capture("accessFailed"))
        ) {
            throw new AssertionError("Discovery through Main must verify and install the actual Knot/Mixin client target mappings");
        }

        ClientMappingTests.verifyInstrumentation(loader, mappings, false, false);
        Class<?> mouse = Class.forName(mappings.type(mappings.legacy() ? "net.minecraft.client.Minecraft" : ClientHooks.MOUSE), false, loader);
        Path remapped = Paths.get(mouse.getProtectionDomain().getCodeSource().getLocation().toURI());

        Set<String> encryptionOwners;

        if (mappings.legacy()) {
            LegacyMappingTests.verify(mappings, remapped.toString(), release);
            encryptionOwners = ClientInputBytecodeTests.verifyEncryption(remapped.toString());
        } else if (mappings.preCamera() || definition.has("official_selection_bridge")) {
            encryptionOwners = EarlyGlfwMappingTests.verify(remapped.toString(), release, definition, mappings);
        } else {
            encryptionOwners = ClientInputBytecodeTests.verify(mappings, remapped.toString());
        }

        if (arguments.length == 3) {
            if (!arguments[2].equals("--protocol")) {
                throw new IllegalArgumentException("Unknown Fabric check: " + arguments[2]);
            }

            ClientMappingTests.verifyEncryptionInstrumentation(loader, encryptionOwners);
            AgentProtocolTests.main(new String[0]);
        }

        if (api.getMethod("getGameInstance").invoke(fabric) != null) {
            throw new AssertionError("Mapping verification must not initialize the Minecraft client");
        }

        System.out.println("Actual Fabric Loader initialization, production namespace, automatic classloader discovery, exact release provisioning and Knot/Mixin class ownership passed for " + release + ". Minecraft's entrypoint was not invoked; no live acceptance was tested.");
    }

    private static void verifyConfiguration(ClassLoader loader, String release) throws Exception {
        JsonObject definition = FabricCatalogTests.releases().getAsJsonObject(release);
        if (definition == null || !definition.has("fabric_selection")) {
            return;
        }

        JsonObject pin = definition.getAsJsonObject("fabric_selection");
        Class<?> fabric = Class.forName("net.fabricmc.loader.api.FabricLoader", false, loader);
        Path loaderJar = Paths.get(fabric.getProtectionDomain().getCodeSource().getLocation().toURI());
        URL mappings = Class.forName("net.fabricmc.loader.impl.launch.MappingConfiguration", false, loader)
            .getClassLoader().getResource("mappings/mappings.tiny");

        boolean official = pin.get("runtime_namespace").getAsString().equals("official");

        if (official) {
            Class<?> configuration = Class.forName("net.fabricmc.loader.impl.launch.MappingConfiguration", false, loader);
            Object launcher = Class.forName("net.fabricmc.loader.impl.launch.FabricLauncherBase", false, loader)
                .getMethod("getLauncher").invoke(null);
            Object active = Class.forName("net.fabricmc.loader.impl.launch.FabricLauncher", false, loader)
                .getMethod("getMappingConfiguration").invoke(launcher);
            if ((boolean)configuration.getMethod("hasAnyMappings").invoke(active)) {
                throw new AssertionError("Verified unobfuscated Fabric configuration must not remap game classes");
            }
        }

        if ((!official && mappings == null) || (mappings != null && !mappings.getProtocol().equals("jar"))) {
            throw new AssertionError("Controlled Fabric checks require the pinned intermediary mapping artifact");
        }

        Path intermediaryJar = mappings == null ? null
            : Paths.get(((JarURLConnection)mappings.openConnection()).getJarFileURL().toURI());
        Path[] paths = {loaderJar, intermediaryJar};
        String[] kinds = {"loader", "intermediary"};

        for (int index = 0; index < paths.length; ++index) {
            if (paths[index] == null) {
                continue;
            }

            JsonObject artifact = pin.getAsJsonObject(kinds[index]);
            byte[] bytes = Files.readAllBytes(paths[index]);
            String sha1 = AgentRuntime.hex(MessageDigest.getInstance("SHA-1").digest(bytes));
            String sha256 = AgentRuntime.hex(MessageDigest.getInstance("SHA-256").digest(bytes));

            if (!sha1.equals(artifact.get("source_sha1").getAsString()) || !sha256.equals(artifact.get("source_sha256").getAsString())) {
                throw new AssertionError("Runtime Fabric " + kinds[index] + " differs from the exact configuration pin for " + release);
            }
        }
    }

    private static Object capture(String name) throws Exception {
        Field field = ClientInputCapture.class.getDeclaredField(name);
        field.setAccessible(true);

        return field.get(null);
    }
}
