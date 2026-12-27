// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import java.io.IOException;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import net.bytebuddy.ByteBuddy;

public final class LegacyProvisioningTests {
    public static void main(String[] arguments) throws Exception {
        Path root = Files.createTempDirectory("m1tmc-unknown-legacy-");
        Path jar = root.resolve("unknown-client.jar");

        byte[] main = new ByteBuddy().subclass(Object.class)
            .name("net.minecraft.client.main.Main").make().getBytes();

        try {
            try (JarOutputStream output = new JarOutputStream(Files.newOutputStream(jar))) {
                output.putNextEntry(new JarEntry("net/minecraft/client/main/Main.class"));
                output.write(main);
                output.closeEntry();
            }

            try (URLClassLoader loader = new URLClassLoader(new URL[] {jar.toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
                ClientMappingProvisioner provisioner = new ClientMappingProvisioner(root.resolve("cache"), (uri, limit) -> {
                    throw new IOException("Unknown legacy clients must not acquire adjacent-release mappings");
                });

                try {
                    provisioner.resolve(loader);
                    throw new AssertionError("An unknown or modified legacy client must not obtain selection mappings");
                } catch (UnsupportedOperationException expected) {
                    if (!expected.getMessage().contains("Legacy client JAR is unrecognized or modified")) {
                        throw expected;
                    }
                }
            }

            System.out.println("Unknown legacy artifact rejected without guessed identity, adjacent mappings or network setup.");

            Path modern = root.resolve("unknown-modern.jar");

            try {
                try (JarOutputStream output = new JarOutputStream(Files.newOutputStream(modern))) {
                    output.putNextEntry(new JarEntry("net/minecraft/client/main/Main.class"));
                    output.write(main);
                    output.closeEntry();

                    output.putNextEntry(new JarEntry("version.json"));
                    output.write("{\"id\":\"input-fixture\"}".getBytes(StandardCharsets.UTF_8));
                    output.closeEntry();
                }

                ClientProvisioningTests.Fixture fixture = new ClientProvisioningTests.Fixture();

                try (URLClassLoader loader = new URLClassLoader(new URL[] {modern.toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
                    try {
                        new ClientMappingProvisioner(root.resolve("cache"), fixture::fetch).resolve(loader);
                        throw new AssertionError("Official metadata alone must not enable an unverified modern client");
                    } catch (UnsupportedOperationException expected) {
                        if (!expected.getMessage().contains("No verified selection adapter")) {
                            throw expected;
                        }
                    }
                }
            } finally {
                Files.deleteIfExists(modern);
            }
        } finally {
            try (Stream<Path> files = Files.walk(root)) {
                for (Path path : files.sorted(Comparator.reverseOrder()).collect(Collectors.toList())) {
                    Files.delete(path);
                }
            }
        }
    }
}
