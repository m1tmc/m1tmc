// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.m1tmc.agent.AgentRuntime;
import com.m1tmc.agent.artifact.ArtifactCache;
import java.io.IOException;
import java.io.InputStream;
import java.net.URI;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.attribute.AclEntry;
import java.nio.file.attribute.AclEntryFlag;
import java.nio.file.attribute.AclEntryType;
import java.nio.file.attribute.AclFileAttributeView;
import java.nio.file.attribute.GroupPrincipal;
import java.nio.file.attribute.PosixFilePermissions;
import java.nio.file.attribute.UserPrincipal;
import java.security.MessageDigest;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.stream.Collectors;
import java.util.stream.Stream;

public final class ClientProvisioningTests {
    private static boolean constantsInitialized;

    public static void main(String[] arguments) throws Exception {
        ClientMappings constants = ClientMappings.read("com.mojang.blaze3d.platform.InputConstants -> " + InputConstantsFixture.class.getName()
            + ":\n    int MOUSE_BUTTON_LEFT -> LEFT\n    int MOUSE_BUTTON_RIGHT -> RIGHT\n    int DYNAMIC -> DYNAMIC\n");

        String inputs = "com.mojang.blaze3d.platform.InputConstants";

        require(
            constants.integerConstant(ClientProvisioningTests.class.getClassLoader(), inputs, "MOUSE_BUTTON_LEFT") == 1 &&
            constants.integerConstant(ClientProvisioningTests.class.getClassLoader(), inputs, "MOUSE_BUTTON_RIGHT") == 3,
            "Exact button constants must be read without executing client initialization"
        );

        try {
            constants.integerConstant(ClientProvisioningTests.class.getClassLoader(), inputs, "DYNAMIC");
            throw new AssertionError("Dynamic client fields must not be used as verified constant evidence");
        } catch (IOException expected) {
            require(!constantsInitialized, "Constant verification must never initialize Minecraft input classes");
        }

        Path root = Files.createTempDirectory("m1tmc-mappings-test-");

        try (URLClassLoader loader = new URLClassLoader(new URL[] {Paths.get("src/test/resources/minecraft").toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
            Fixture fixture = new Fixture();
            Path cache = root.resolve("cache");
            ClientMappingProvisioner resolver = new ClientMappingProvisioner(cache, fixture::fetch);

            require(ClientMappingProvisioner.detectRelease(loader).equals(fixture.release), "Release detection must use the running client's version.json.");

            ClientMappingProvisioner.Resolved initial = resolver.resolve(loader);

            require(initial.release().equals(fixture.release) && fixture.requests.get() == 3, "A fresh client must automatically resolve manifest, authenticated metadata and matching mappings.");
            require(initial.mappings().member("net.minecraft.client.MouseHandler", "onPress(long,int,int,int)").equals("press"), "Provisioned mappings must initialize the actual mapped input API.");

            ClientMappingProvisioner offline = new ClientMappingProvisioner(cache, (uri, limit) -> {
                throw new IOException("Network is unavailable");
            });

            require(offline.resolve(loader).release().equals(fixture.release), "Verified cached mappings must work without any network or user configuration.");

            String sha = artifact(fixture.mappings, fixture.mappingBytes).get("sha1").getAsString();

            Files.write(cache.resolve(sha + ".txt"), "corrupted".getBytes(StandardCharsets.UTF_8));

            resolver.resolve(loader);

            require(fixture.requests.get() == 4, "Corrupted mappings must be reacquired and hash-verified from the cached official descriptor.");

            Files.delete(cache.resolve(sha + ".txt"));
            fixture.artifacts.put(fixture.mappings, "wrong mapping bytes".getBytes(StandardCharsets.UTF_8));

            boolean rejected = false;

            try {
                resolver.resolve(loader);
            } catch (IOException expected) {
                rejected = true;
            }

            require(rejected && !Files.exists(cache.resolve(sha + ".txt")), "Hash mismatches must never become usable cached mappings.");

            verifyCachePermissions(root, cache);

            require(ClientMappingProvisioner.detectRelease(ClassLoader.getSystemClassLoader().getParent()) == null, "A JVM without Minecraft identity must retain the existing non-input agent behavior.");
        } finally {
            try (Stream<Path> files = Files.walk(root)) {
                for (Path path : files.sorted(Comparator.reverseOrder()).collect(Collectors.toList())) {
                    Files.delete(path);
                }
            }
        }

        System.out.println("Automatic client release, initial provisioning, cached provisioning and integrity tests passed.");
    }

    private static void verifyCachePermissions(Path root, Path cache) throws IOException {
        if (cache.getFileSystem().supportedFileAttributeViews().contains("posix")) {
            require(Files.getPosixFilePermissions(cache).equals(PosixFilePermissions.fromString("rwx------")), "Reusable mapping artifacts must be cached in a private directory.");
            Path link = Files.createSymbolicLink(root.resolve("linked-cache"), cache);

            try {
                ArtifactCache.privateDirectory(link);
                throw new AssertionError("A symbolic link to an owned cache must be rejected.");
            } catch (IOException expected) {
                require(expected.getMessage().contains("symbolic link"), "A linked cache must report the rejected path type.");
            }

            return;
        }

        AclFileAttributeView acl = Files.getFileAttributeView(cache, AclFileAttributeView.class, LinkOption.NOFOLLOW_LINKS);
        UserPrincipal owner = acl.getOwner();
        List<AclEntry> entries = acl.getAcl();

        require(!(owner instanceof GroupPrincipal), "The Windows cache must be owned by an individual account.");
        require(
            entries.size() == 1 &&
            entries.get(0).principal().equals(owner) &&
            entries.get(0).type() == AclEntryType.ALLOW &&
            entries.get(0).flags().contains(AclEntryFlag.FILE_INHERIT) &&
            entries.get(0).flags().contains(AclEntryFlag.DIRECTORY_INHERIT),
            "The Windows cache must grant access only to its owner and pass that policy to new files and directories."
        );
        Path artifact = Files.createTempFile(cache, "acl-", ".tmp");
        AclFileAttributeView artifactAcl = Files.getFileAttributeView(artifact, AclFileAttributeView.class);
        List<AclEntry> inherited = artifactAcl.getAcl();

        require(!inherited.isEmpty() && inherited.stream().allMatch(entry -> entry.principal().equals(owner)), "New cache files must inherit the private Windows ACL.");

        String previous = System.getProperty("user.name");

        try {
            System.setProperty("user.name", "unresolvable-m1tmc-test-account");
            ArtifactCache.privateDirectory(cache);
            require(acl.getOwner().equals(owner), "A JVM account-property override must not change Windows cache identity.");
        } finally {
            System.setProperty("user.name", previous);
        }

        AclFileAttributeView parentAcl = Files.getFileAttributeView(root, AclFileAttributeView.class, LinkOption.NOFOLLOW_LINKS);
        UserPrincipal parentOwner = parentAcl.getOwner();

        if (!parentOwner.equals(owner)) {
            List<AclEntry> previousEntries = parentAcl.getAcl();

            try {
                ArtifactCache.privateDirectory(root);
                throw new AssertionError("An existing temporary directory with a different owner must be rejected.");
            } catch (IOException expected) {
                require(expected.getMessage().contains("is owned by"), "An existing owner mismatch must report the ownership problem.");
                require(parentAcl.getOwner().equals(parentOwner) && parentAcl.getAcl().equals(previousEntries), "Rejecting an existing cache must leave its owner and ACL intact.");
            }
        }
    }

    static JsonObject artifact(URI uri, byte[] bytes) throws Exception {
        JsonObject artifact = new JsonObject();
        artifact.addProperty("url", uri.toString());
        artifact.addProperty("sha1", AgentRuntime.hex(MessageDigest.getInstance("SHA-1").digest(bytes)));
        artifact.addProperty("size", bytes.length);

        return artifact;
    }

    static byte[] bytes(JsonObject object) {
        return object.toString().getBytes(StandardCharsets.UTF_8);
    }

    static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    public static final class InputConstantsFixture {
        public static final int LEFT = 1;
        public static final int RIGHT = 3;
        public static final int DYNAMIC = Integer.parseInt("1");
        static {
            constantsInitialized = true;
        }
    }

    static final class Fixture {
        final Map<URI, byte[]> artifacts = new HashMap<>();
        final AtomicInteger requests = new AtomicInteger();
        final URI metadata = URI.create("https://piston-meta.mojang.com/fixture/version.json");
        final URI mappings = URI.create("https://piston-data.mojang.com/fixture/client.txt");
        final String release = "input-fixture";
        final byte[] mappingBytes;

        Fixture() throws Exception {
            this(false);
        }

        Fixture(boolean incompatibleInput) throws Exception {
            this(incompatibleInput, "baseline");
        }

        Fixture(boolean incompatibleInput, String family) throws Exception {
            try (InputStream resource = ClientProvisioningTests.class.getResourceAsStream("/input-mappings.txt")) {
                String mappings = new String(AgentRuntime.read(resource, 65536), StandardCharsets.UTF_8);

                if (family.equals("historical")) {
                    mappings = mappings.replace("turnPlayer(double) -> turn", "turnPlayer() -> turn")
                        .replace("ClientCommonPacketListenerImpl", "ClientPacketListener")
                        .replace("net.minecraft.network.DisconnectionDetails", "net.minecraft.network.chat.Component")
                        .replace("org.joml.Vector3f", "com.mojang.math.Vector3f");
                    mappings += "com.mojang.math.Vector3f -> com.m1tmc.agent.client.ClientInputTests$Direction:\n"
                        + "    float x() -> x\n    float y() -> y\n    float z() -> z\n";
                } else if (family.equals("modern")) {
                    mappings = mappings.replace("void onPress(long,int,int,int) -> press", "void onButton(long,net.minecraft.client.input.MouseButtonInfo,int) -> button")
                        .replace("turnPlayer(double) -> turn", "handleAccumulatedMovement() -> turn")
                        .replace("    net.minecraft.client.gui.screens.Screen screen -> screen\n", "    net.minecraft.client.gui.Gui gui -> gui\n")
                        .replace("    net.minecraft.client.gui.screens.Overlay overlay -> overlay\n", "")
                        .replace("getLookVector()", "forwardVector()").replace("getPosition()", "position()")
                        .replace("getMainCamera()", "mainCamera()")
                        .replace("long getWindow() -> handle", "long handle() -> handle");
                    mappings += "net.minecraft.client.input.MouseButtonInfo -> com.m1tmc.agent.client.ClientInputTests$Button:\n"
                        + "    int button() -> button\n"
                        + "net.minecraft.client.gui.Gui -> com.m1tmc.agent.client.ClientInputTests$Gui:\n"
                        + "    net.minecraft.client.gui.screens.Screen screen() -> screen\n"
                        + "    net.minecraft.client.gui.screens.Overlay overlay() -> overlay\n";
                }

                mappingBytes = (incompatibleInput ? mappings.replace(" -> press", " -> missingPress") : mappings).getBytes(StandardCharsets.UTF_8);
            }

            JsonObject downloads = new JsonObject();
            downloads.add("client_mappings", artifact(mappings, mappingBytes));

            JsonObject version = new JsonObject();
            version.addProperty("id", release);
            version.add("downloads", downloads);

            byte[] versionBytes = bytes(version);
            JsonObject entry = artifact(metadata, versionBytes);
            entry.addProperty("id", release);

            JsonArray versions = new JsonArray();
            versions.add(entry);

            JsonObject manifest = new JsonObject();
            manifest.add("versions", versions);

            artifacts.put(ClientMappingProvisioner.MANIFEST, bytes(manifest));
            artifacts.put(metadata, versionBytes);
            artifacts.put(mappings, mappingBytes);
        }

        byte[] fetch(URI uri, int limit) throws IOException {
            requests.incrementAndGet();

            byte[] value = artifacts.get(uri);

            if (value == null || value.length > limit) {
                throw new IOException("Unexpected or oversized artifact request: " + uri);
            }

            return value;
        }
    }
}
