// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.lang.reflect.Field;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.concurrent.TimeUnit;

public final class FabricLoaderTests {
    public static void main(String[] arguments) throws Exception {
        if (arguments.length != 2 || ClientInputTestAgent.instrumentation == null) {
            throw new IllegalArgumentException("Expected official client JAR and mapping cache, with the artifact test agent and Fabric dependencies on the classpath");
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
        String release = ClientMappingProvisioner.detectRelease(loader);
        FabricRuntime runtime = FabricRuntime.detect(loader, release);
        if (runtime == null || !runtime.namespace.equals("intermediary") || !release.equals("1.21.8")) {
            throw new AssertionError("The real production Loader must identify the exact 1.21.8 intermediary runtime");
        }
        ClientMappingProvisioner provisioner = new ClientMappingProvisioner(Paths.get(arguments[1]), (uri, limit) -> {
            throw new java.io.IOException("The controlled Loader test requires previously verified cached artifacts: " + uri);
        });
        M1tmcAgent.install(ClientInputTestAgent.instrumentation, provisioner);
        Class.forName("net.minecraft.client.main.Main", false, loader);
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10);
        while ((!Boolean.TRUE.equals(capture("mouseHook")) || !Boolean.TRUE.equals(capture("disconnectHook"))) &&
                !Boolean.TRUE.equals(capture("accessFailed")) && System.nanoTime() < deadline) {
            Thread.sleep(10);
        }
        ClientMappings mappings = (ClientMappings)capture("mappings");
        if (mappings == null || !mappings.clientTargets() || Boolean.TRUE.equals(capture("accessFailed"))) {
            throw new AssertionError("Discovery through Main must verify and install the actual Knot/Mixin client target mappings");
        }
        ClientMappingTests.verifyInstrumentation(loader, mappings, false, false);
        if (api.getMethod("getGameInstance").invoke(fabric) != null) {
            throw new AssertionError("Mapping verification must not initialize the Minecraft client");
        }
        System.out.println("Actual Fabric Loader initialization, production namespace, automatic classloader discovery, exact release provisioning and Knot/Mixin class ownership passed. Minecraft's entrypoint was not invoked; no live acceptance was tested.");
    }

    private static Object capture(String name) throws Exception {
        Field field = ClientInputCapture.class.getDeclaredField(name);
        field.setAccessible(true);
        return field.get(null);
    }
}
