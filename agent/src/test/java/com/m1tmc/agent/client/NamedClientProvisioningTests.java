// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.net.URI;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.Map;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.description.modifier.Visibility;
import net.bytebuddy.implementation.StubMethod;

public final class NamedClientProvisioningTests {
    public static void main(String[] arguments) throws Exception {
        Path root = Files.createTempDirectory("m1tmc-named-client-");

        try {
            var metadata = URI.create("https://piston-meta.mojang.com/fixture/named.json");
            var clientUrl = URI.create("https://piston-data.mojang.com/fixture/client.jar");

            byte[] original = client("turnPlayer");

            JsonObject downloads = new JsonObject();
            downloads.add("client", ClientProvisioningTests.artifact(clientUrl, original));

            JsonObject version = new JsonObject();
            version.addProperty("id", "named-fixture");
            version.add("downloads", downloads);

            byte[] versionBytes = ClientProvisioningTests.bytes(version);
            JsonObject entry = ClientProvisioningTests.artifact(metadata, versionBytes);
            entry.addProperty("id", "named-fixture");

            JsonArray versions = new JsonArray();
            versions.add(entry);

            JsonObject manifest = new JsonObject();
            manifest.add("versions", versions);
            Map<URI, byte[]> artifacts = Map.of(ClientMappingProvisioner.MANIFEST,
                ClientProvisioningTests.bytes(manifest), metadata, versionBytes);

            var provisioner = new ClientMappingProvisioner(root.resolve("cache"), (uri, limit) -> {
                byte[] value = artifacts.get(uri);

                if (value == null || value.length > limit) {
                    throw new IOException("Unexpected artifact request");
                }

                return value;
            });

            Path official = root.resolve("official.jar");
            Files.write(official, original);

            try (var loader = new URLClassLoader(new URL[] {official.toUri().toURL()}, ClassLoader.getPlatformClassLoader())) {
                var resolved = provisioner.resolve(loader);

                ClientProvisioningTests.require(
                    resolved.release().equals("named-fixture") &&
                    resolved.mappings().member(ClientHooks.MOUSE, "turnPlayer()").equals("turnPlayer") &&
                    resolved.mappings().descriptor(ClientHooks.MOUSE, "turnPlayer()").equals("()V"),
                    "A verified named artifact must resolve exact bytecode declarations without a mapping download"
                );
            }

            Path modified = root.resolve("modified.jar");
            Files.write(modified, client("burnPlayer"));

            try (var loader = new URLClassLoader(new URL[] {modified.toUri().toURL()}, ClassLoader.getPlatformClassLoader())) {
                try {
                    provisioner.resolve(loader);
                    throw new AssertionError("A modified JAR sharing version.json must not acquire official identity mappings");
                } catch (UnsupportedOperationException expected) {
                    ClientProvisioningTests.require(expected.getMessage().contains("official artifact"), "Identity rejection must explain the mismatched client");
                }
            }

            System.out.println("Named client bytecode resolution and modified-client identity rejection passed.");
        } finally {
            try (var paths = Files.walk(root)) {
                for (Path path : paths.sorted(Comparator.reverseOrder()).toList()) {
                    Files.delete(path);
                }
            }
        }
    }

    static byte[] client(String method) throws Exception {
        byte[] mouse = new ByteBuddy().subclass(Object.class).name(ClientHooks.MOUSE)
            .defineMethod(method, void.class, Visibility.PUBLIC).intercept(StubMethod.INSTANCE).make().getBytes();

        var output = new ByteArrayOutputStream();

        try (var jar = new JarOutputStream(output)) {
            jar.putNextEntry(new JarEntry("version.json"));
            jar.write("{\"id\":\"named-fixture\"}".getBytes(StandardCharsets.UTF_8));
            jar.closeEntry();

            jar.putNextEntry(new JarEntry("net/minecraft/client/MouseHandler.class"));
            jar.write(mouse);
            jar.closeEntry();
        }

        return output.toByteArray();
    }
}
