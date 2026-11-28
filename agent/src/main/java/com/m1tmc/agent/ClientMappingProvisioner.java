// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.JarURLConnection;
import java.net.URI;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.AclEntry;
import java.nio.file.attribute.AclEntryFlag;
import java.nio.file.attribute.AclEntryPermission;
import java.nio.file.attribute.AclEntryType;
import java.nio.file.attribute.AclFileAttributeView;
import java.nio.file.attribute.PosixFilePermissions;
import java.nio.file.attribute.UserPrincipal;
import java.security.MessageDigest;
import java.util.Collections;
import java.util.EnumSet;

final class ClientMappingProvisioner {
    static final URI MANIFEST = URI.create("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
    private static final int JSON_LIMIT = 8 * 1024 * 1024;
    private static final int MAPPINGS_LIMIT = 32 * 1024 * 1024;
    @FunctionalInterface
    interface Fetcher {
        byte[] fetch(URI uri, int limit) throws IOException;
    }
    static final class Resolved {
        private final String release;
        private final ClientMappings mappings;

        Resolved(String release, ClientMappings mappings) {
            this.release = release;
            this.mappings = mappings;
        }

        String release() { return release; }
        ClientMappings mappings() { return mappings; }
    }
    private final Path cache;
    private final Fetcher fetcher;

    ClientMappingProvisioner(Path cache, Fetcher fetcher) {
        this.cache = cache;
        this.fetcher = fetcher;
    }

    static ClientMappingProvisioner system() {
        return new ClientMappingProvisioner(cacheDirectory(), ClientMappingProvisioner::download);
    }

    static Path cacheDirectory() {
        String base = System.getProperty("os.name", "").startsWith("Windows")
            ? System.getenv("LOCALAPPDATA") : System.getenv("XDG_CACHE_HOME");
        Path configured = base == null || AgentRuntime.isBlank(base) ? null : Paths.get(base);
        Path root = configured != null && configured.isAbsolute() ? configured : Paths.get(System.getProperty("user.home"), ".cache");
        return root.resolve("m1tmc/agent/client-mappings");
    }

    static String detectRelease(ClassLoader loader) throws IOException {
        try (InputStream input = loader.getResourceAsStream("version.json")) {
            if (input == null) {
                try {
                    String release = FabricRuntime.release(loader);
                    if (release != null && !validRelease(release)) {
                        throw new IOException("Invalid Fabric Minecraft release identity");
                    }
                    return release;
                } catch (ReflectiveOperationException failure) {
                    throw new IOException("Fabric Minecraft release identity is unavailable", failure);
                }
            }
            String release = json(AgentRuntime.read(input, 65536)).get("id").getAsString();
            if (!validRelease(release)) {
                try {
                    String fabricRelease = FabricRuntime.release(loader);
                    if (fabricRelease != null) {
                        if (!validRelease(fabricRelease)) {
                            throw new UnsupportedOperationException("Invalid Fabric Minecraft release identity");
                        }
                        return fabricRelease;
                    }
                    JsonObject verified = verifiedDefinition(loader);
                    if (verified != null) {
                        return verified.get("id").getAsString();
                    }
                } catch (Exception failure) {
                    throw new IOException("Client build identity does not belong to a verified Minecraft release", failure);
                }
                throw new IOException("Invalid Minecraft client release identity");
            }
            return release;
        } catch (RuntimeException failure) {
            throw new IOException("Invalid Minecraft version.json", failure);
        }
    }

    private static boolean validRelease(String release) {
        return release != null && release.length() < 32 && release.matches("[A-Za-z0-9._+-]+");
    }

    Resolved resolve(ClassLoader loader) throws Exception {
        String release = detectRelease(loader);
        if (release == null) {
            return resolveLegacy(loader);
        }
        JsonObject pinned = bundledDefinition(release);
        FabricRuntime fabric = FabricRuntime.detect(loader, release);
        if (fabric != null && pinned != null && pinned.get("protocol").getAsInt() <= 404) {
            JsonObject configuration = pinned.getAsJsonObject("legacy_fabric_selection");
            if (configuration == null) {
                JsonObject unavailable = pinned.getAsJsonObject("legacy_fabric_selection_unavailable");
                String reason = unavailable == null ? "No verified Legacy Fabric configuration" : unavailable.get("reason").getAsString();
                throw new UnsupportedOperationException(reason + " (Minecraft " + release + ")");
            }
            fabric.verifyConfiguration(loader, configuration);
            try (URLClassLoader original = new URLClassLoader(new URL[] {FabricRuntime.originalClient(loader).toUri().toURL()},
                    ClassLoader.getSystemClassLoader().getParent())) {
                verifyExpectedClient(original, release);
            }
            ClientMappings historical = ClientMappings.legacy(pinned.getAsJsonObject("selection")).remap(fabric, loader);
            if (!historical.clientTargets()) {
                throw new UnsupportedOperationException("Legacy Fabric client target accessors could not be verified");
            }
            System.err.println("[m1tmc-agent] Verified Legacy Fabric mappings for " + release + " (" + fabric.namespace + ").");
            return new Resolved(release, historical);
        }
        privateDirectory(cache);
        Path entryPath = cache.resolve(release + ".json");
        JsonObject entry = null;
        if (Files.isRegularFile(entryPath, LinkOption.NOFOLLOW_LINKS)) {
            try {
                entry = json(readFile(entryPath, JSON_LIMIT));
                if (!release.equals(entry.get("id").getAsString())) {
                    entry = null;
                }
            } catch (IOException | RuntimeException failure) {
                entry = null;
            }
        }
        if (entry == null) {
            JsonObject manifest = json(fetcher.fetch(MANIFEST, JSON_LIMIT));
            for (com.google.gson.JsonElement candidate : manifest.getAsJsonArray("versions")) {
                JsonObject version = candidate.getAsJsonObject();
                if (release.equals(version.get("id").getAsString())) {
                    entry = version;
                    break;
                }
            }
        }
        if (entry == null) {
            throw new IOException("No official metadata for Minecraft " + release);
        }
        byte[] metadata = acquire(entry, ".json", JSON_LIMIT, false);
        JsonObject version = json(metadata);
        if (!release.equals(version.get("id").getAsString())) {
            throw new IOException("Official Minecraft metadata has a different release identity");
        }
        JsonObject downloads = version.getAsJsonObject("downloads");
        if (downloads == null) {
            throw new UnsupportedOperationException("This release does not publish client artifacts");
        }
        ClientMappings resolved;
        boolean vanilla = fabric == null;
        if (vanilla && pinned == null && loader.getResource("net/minecraft/client/main/Main.class") != null) {
            throw new UnsupportedOperationException("No verified selection adapter for Minecraft " + release);
        }
        if (vanilla && pinned != null && (pinned.has("selection") || pinned.has("client_targets"))) {
            verifyExpectedClient(loader, release);
        }
        if (pinned != null && pinned.has("official_selection_bridge")) {
            resolved = bridgedSelection(release, pinned);
        } else if (pinned != null && pinned.has("selection") && !downloads.has("client_mappings")) {
            resolved = ClientMappings.legacy(pinned.getAsJsonObject("selection"));
        } else if (downloads.has("client_mappings")) {
            JsonObject artifact = downloads.getAsJsonObject("client_mappings");
            byte[] mappings = acquire(artifact, ".txt", MAPPINGS_LIMIT, true);
            resolved = ClientMappings.read(new String(mappings, StandardCharsets.UTF_8));
        } else {
            verifyNamedClient(loader, downloads.getAsJsonObject("client"));
            resolved = ClientMappings.named(loader);
        }
        if (pinned != null && pinned.has("client_targets") && pinned.get("client_targets").getAsBoolean()) {
            if (vanilla) {
                resolved.verifySources(loader);
            }
            resolved.enableClientTargets();
        }
        if (fabric != null) {
            resolved = resolved.remap(fabric, loader);
            System.err.println("[m1tmc-agent] Resolved Fabric mouse mappings for " + release + " (" + fabric.namespace +
                "; client targets " + (resolved.clientTargets() ? "verified" : "unavailable") + ").");
        }
        atomicWrite(entryPath, entry.toString().getBytes(StandardCharsets.UTF_8));
        return new Resolved(release, resolved);
    }

    private static JsonObject bundledDefinition(String release) throws IOException {
        try (InputStream input = ClientMappingProvisioner.class.getResourceAsStream("/META-INF/m1tmc/LegacyGeometryMappings.json")) {
            if (input == null) {
                throw new IOException("Packaged historical mapping pins are unavailable");
            }
            return json(AgentRuntime.read(input, JSON_LIMIT)).getAsJsonObject("releases").getAsJsonObject(release);
        }
    }

    private Resolved resolveLegacy(ClassLoader loader) throws Exception {
        JsonObject definition = verifiedDefinition(loader);
        if (definition == null) {
            return null;
        }
        String release = definition.get("id").getAsString();
        if (definition.has("official_selection_bridge")) {
            privateDirectory(cache);
            ClientMappings mappings = bridgedSelection(release, definition);
            mappings.verifySources(loader);
            return new Resolved(release, mappings);
        }
        if (!definition.has("selection")) {
            String reason = definition.has("selection_unavailable") ? definition.get("selection_unavailable").getAsString()
                : "No verified selection adapter";
            throw new UnsupportedOperationException(reason + " (Minecraft " + release + ")");
        }
        return new Resolved(release, ClientMappings.legacy(definition.getAsJsonObject("selection")));
    }

    private ClientMappings bridgedSelection(String release, JsonObject definition) throws Exception {
        String expected = definition.get("selection_sha256").getAsString();
        Path output = cache.resolve("glfw-selection-" + release + "-" + expected + ".json");
        byte[] cached = readVerified(output, JSON_LIMIT, expected, "SHA-256");
        if (cached != null) {
            return ClientMappings.legacy(json(cached));
        }
        String baselineRelease = EntityMappingBridge.baseline(definition);
        JsonObject baseline = bundledDefinition(baselineRelease);
        byte[] official = bridgeSource(baselineRelease, baseline, "client.txt");
        byte[] canonical = bridgeSource(baselineRelease, baseline, "intermediary.jar");
        byte[] target = bridgeSource(release, definition, "intermediary.jar");
        byte[] generated = EntityMappingBridge.generateGlfwSelection(release, official, canonical, target, MAPPINGS_LIMIT);
        if (!expected.equals(digest(generated, "SHA-256"))) {
            throw new IOException("Generated GLFW selection checksum mismatch for Minecraft " + release);
        }
        atomicWrite(output, generated);
        return ClientMappings.legacy(json(generated));
    }

    private byte[] bridgeSource(String release, JsonObject definition, String filename) throws Exception {
        for (JsonElement value : definition.getAsJsonArray("sources")) {
            JsonObject source = value.getAsJsonObject();
            if (filename.equals(mappingFilename(source))) {
                return acquirePinnedMapping(source, release + "/" + filename);
            }
        }
        throw new IOException("Missing pinned mapping source: " + release + "/" + filename);
    }

    static String mappingFilename(JsonObject source) {
        if (source.has("file")) {
            return source.get("file").getAsString();
        }
        return source.get("source").getAsString().contains("/yarn/") ? "yarn.jar" : "intermediary.jar";
    }

    byte[] acquirePinnedMapping(JsonObject source, String label) throws Exception {
        String sha256 = source.get("source_sha256").getAsString();
        if (!sha256.matches("[a-f0-9]{64}")) {
            throw new IOException("Invalid pinned historical mapping SHA-256: " + label);
        }
        Path path = cache.resolve(sha256 + ".mapping");
        byte[] bytes = readVerified(path, MAPPINGS_LIMIT, sha256, "SHA-256");
        boolean downloaded = bytes == null;
        if (downloaded) {
            try {
                bytes = fetcher.fetch(URI.create(source.get("source").getAsString()), MAPPINGS_LIMIT);
            } catch (IOException failure) {
                throw new IOException("Could not acquire pinned mapping " + label + ": " + failure.getMessage(), failure);
            }
        }
        if (bytes.length > MAPPINGS_LIMIT || (downloaded && !sha256.equals(digest(bytes, "SHA-256"))) ||
                (source.has("source_sha1") && !source.get("source_sha1").getAsString().equals(digest(bytes)))) {
            throw new IOException("Pinned historical mapping source checksum mismatch: " + label);
        }
        if (downloaded) {
            atomicWrite(path, bytes);
        }
        return bytes;
    }

    private static byte[] readVerified(Path path, int limit, String expected, String algorithm) throws Exception {
        if (Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS)) {
            try {
                byte[] bytes = readFile(path, limit);
                if (expected.equals(digest(bytes, algorithm))) {
                    return bytes;
                }
            } catch (IOException failure) {
                return null;
            }
        }
        return null;
    }

    static void verifyExpectedClient(ClassLoader loader, String release) throws Exception {
        JsonObject verified = verifiedDefinition(loader);
        if (verified == null || !release.equals(verified.get("id").getAsString())) {
            throw new UnsupportedOperationException("Client release identity and official artifact do not match");
        }
    }

    private static JsonObject verifiedDefinition(ClassLoader loader) throws Exception {
        URL main = loader.getResource("net/minecraft/client/main/Main.class");
        if (main == null || !main.getProtocol().equals("jar")) {
            return null;
        }
        URL jar = ((JarURLConnection)main.openConnection()).getJarFileURL();
        if (!jar.getProtocol().equals("file")) {
            throw new UnsupportedOperationException("Legacy selection requires the exact official local client JAR");
        }
        Path path = Paths.get(jar.toURI());
        if (Files.size(path) > 256 * 1024 * 1024) {
            throw new IOException("Client JAR exceeds the identity size limit");
        }
        MessageDigest sha1 = MessageDigest.getInstance("SHA-1");
        MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
        try (InputStream input = Files.newInputStream(path)) {
            byte[] buffer = new byte[65536];
            int count;
            while ((count = input.read(buffer)) >= 0) {
                sha1.update(buffer, 0, count);
                sha256.update(buffer, 0, count);
            }
        }
        String identity = AgentRuntime.hex(sha1.digest());
        String strongIdentity = AgentRuntime.hex(sha256.digest());
        try (InputStream input = ClientMappingProvisioner.class.getResourceAsStream("/META-INF/m1tmc/LegacyGeometryMappings.json")) {
            if (input == null) {
                throw new IOException("Packaged historical mapping pins are unavailable");
            }
            JsonObject releases = json(AgentRuntime.read(input, JSON_LIMIT)).getAsJsonObject("releases");
            for (java.util.Map.Entry<String, com.google.gson.JsonElement> entry : releases.entrySet()) {
                JsonObject definition = entry.getValue().getAsJsonObject();
                if (identity.equals(definition.get("client_sha1").getAsString()) &&
                        strongIdentity.equals(definition.get("client_sha256").getAsString())) {
                    JsonObject selection = definition.getAsJsonObject("selection");
                    if (selection != null) {
                        for (java.util.Map.Entry<String, com.google.gson.JsonElement> type : selection.getAsJsonObject("classes").entrySet()) {
                            URL resource = loader.getResource(type.getValue().getAsString().replace('.', '/') + ".class");
                            if (resource == null || !resource.getProtocol().equals("jar") ||
                                    !((JarURLConnection)resource.openConnection()).getJarFileURL().equals(jar)) {
                                throw new UnsupportedOperationException("Legacy client classes do not belong to the verified official JAR");
                            }
                        }
                    }
                    definition.addProperty("id", entry.getKey());
                    return definition;
                }
            }
        }
        throw new UnsupportedOperationException("Unrecognized or modified legacy client JAR; selection unavailable");
    }

    private static void verifyNamedClient(ClassLoader loader, JsonObject artifact) throws Exception {
        URL resource = loader.getResource("net/minecraft/client/MouseHandler.class");
        URL identity = loader.getResource("version.json");
        if (artifact == null || resource == null || identity == null || !resource.getProtocol().equals("jar") ||
                !identity.getProtocol().equals("jar")) {
            throw new UnsupportedOperationException("No official mappings or verifiable unobfuscated client JAR; mouse capture unsupported");
        }
        JarURLConnection connection = (JarURLConnection)resource.openConnection();
        JarURLConnection versionConnection = (JarURLConnection)identity.openConnection();
        URL jar = connection.getJarFileURL();
        if (!jar.equals(versionConnection.getJarFileURL()) || !jar.getProtocol().equals("file")) {
            throw new UnsupportedOperationException("Unobfuscated client identity and input classes must come from the same official JAR");
        }
        Path path = Paths.get(jar.toURI());
        long size = artifact.get("size").getAsLong();
        if (size <= 0 || size > 256 * 1024 * 1024 || Files.size(path) != size) {
            throw new UnsupportedOperationException("Unobfuscated client differs from the exact official artifact");
        }
        MessageDigest digest = MessageDigest.getInstance("SHA-1");
        try (InputStream input = Files.newInputStream(path)) {
            byte[] buffer = new byte[65536];
            int count;
            while ((count = input.read(buffer)) >= 0) {
                digest.update(buffer, 0, count);
            }
        }
        if (!AgentRuntime.hex(digest.digest()).equals(artifact.get("sha1").getAsString())) {
            throw new UnsupportedOperationException("Unobfuscated client SHA-1 differs from the exact official artifact");
        }
    }

    byte[] acquire(JsonObject artifact, String extension, int limit, boolean exact) throws Exception {
        String sha1 = artifact.get("sha1").getAsString();
        URI uri = URI.create(artifact.get("url").getAsString());
        long declaredSize = exact ? artifact.get("size").getAsLong() : limit;
        if (!sha1.matches("[a-f0-9]{40}") || declaredSize <= 0 || declaredSize > limit || !"https".equals(uri.getScheme()) || uri.getUserInfo() != null) {
            throw new IOException("Invalid official Minecraft artifact descriptor");
        }
        int size = (int)declaredSize;
        Path path = cache.resolve(sha1 + extension);
        if (Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS)) {
            try {
                byte[] cached = readFile(path, limit);
                if ((!exact || cached.length == size) && digest(cached).equals(sha1)) {
                    return cached;
                }
            } catch (IOException failure) {
                Files.deleteIfExists(path);
            }
        }
        byte[] bytes = fetcher.fetch(uri, size);
        if (bytes.length > size || (exact && bytes.length != size) || !digest(bytes).equals(sha1)) {
            throw new IOException("Minecraft artifact size or SHA-1 verification failed");
        }
        atomicWrite(path, bytes);
        return bytes;
    }

    private static String digest(byte[] bytes) throws Exception {
        return digest(bytes, "SHA-1");
    }

    private static String digest(byte[] bytes, String algorithm) throws Exception {
        return AgentRuntime.hex(MessageDigest.getInstance(algorithm).digest(bytes));
    }

    static JsonObject json(byte[] bytes) {
        return new JsonParser().parse(new String(bytes, StandardCharsets.UTF_8)).getAsJsonObject();
    }

    static byte[] readFile(Path path, int limit) throws IOException {
        if (Files.size(path) > limit) {
            throw new IOException("Cached Minecraft artifact exceeds its size limit");
        }
        try (InputStream input = Files.newInputStream(path)) {
            return AgentRuntime.read(input, limit);
        }
    }

    static byte[] download(URI uri, int limit) throws IOException {
        long deadline = System.nanoTime() + java.util.concurrent.TimeUnit.SECONDS.toNanos(30);
        for (int redirects = 0; redirects <= 3; ++redirects) {
            if (!"https".equals(uri.getScheme()) || uri.getUserInfo() != null) {
                throw new IOException("Minecraft artifact requires HTTPS");
            }
            HttpURLConnection connection = (HttpURLConnection)uri.toURL().openConnection();
            connection.setConnectTimeout(10000);
            connection.setReadTimeout(10000);
            connection.setInstanceFollowRedirects(false);
            try {
                int status = connection.getResponseCode();
                if (status >= 300 && status < 400) {
                    String location = connection.getHeaderField("Location");
                    if (location == null) {
                        throw new IOException("Minecraft artifact redirect lacks a destination");
                    }
                    uri = uri.resolve(location);
                    continue;
                }
                if (status != 200 || connection.getContentLengthLong() > limit) {
                    throw new IOException("Minecraft artifact request failed: HTTP " + status);
                }
                try (InputStream input = connection.getInputStream()) {
                    ByteArrayOutputStream output = new ByteArrayOutputStream();
                    byte[] buffer = new byte[65536];
                    while (true) {
                        if (System.nanoTime() - deadline >= 0) {
                            throw new IOException("Minecraft artifact download timed out");
                        }
                        int count = input.read(buffer);
                        if (count < 0) {
                            return output.toByteArray();
                        }
                        if (output.size() + count > limit) {
                            throw new IOException("Minecraft artifact exceeds its size limit");
                        }
                        output.write(buffer, 0, count);
                    }
                }
            } finally {
                connection.disconnect();
            }
        }
        throw new IOException("Too many Minecraft artifact redirects");
    }

    static void privateDirectory(Path path) throws IOException {
        if (Files.isSymbolicLink(path)) {
            throw new IOException("Minecraft mapping cache must not be a symbolic link");
        }
        if (path.getFileSystem().supportedFileAttributeViews().contains("posix")) {
            Files.createDirectories(path, PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rwx------")));
            UserPrincipal owner = path.getFileSystem().getUserPrincipalLookupService().lookupPrincipalByName(System.getProperty("user.name"));
            if (!Files.getOwner(path).equals(owner)) {
                throw new IOException("Minecraft mapping cache belongs to another user");
            }
            Files.setPosixFilePermissions(path, PosixFilePermissions.fromString("rwx------"));
        } else {
            Files.createDirectories(path);
            AclFileAttributeView acl = Files.getFileAttributeView(path, AclFileAttributeView.class);
            if (acl == null) {
                throw new IOException("Private Minecraft mapping cache permissions are unavailable");
            }
            UserPrincipal owner = path.getFileSystem().getUserPrincipalLookupService().lookupPrincipalByName(System.getProperty("user.name"));
            if (!acl.getOwner().equals(owner)) {
                throw new IOException("Minecraft mapping cache belongs to another user");
            }
            acl.setAcl(Collections.singletonList(AclEntry.newBuilder().setType(AclEntryType.ALLOW).setPrincipal(owner)
                .setPermissions(EnumSet.allOf(AclEntryPermission.class))
                .setFlags(AclEntryFlag.FILE_INHERIT, AclEntryFlag.DIRECTORY_INHERIT).build()));
        }
    }

    static void atomicWrite(Path target, byte[] bytes) throws IOException {
        Path temporary = Files.createTempFile(target.getParent(), "artifact-", ".tmp");
        try {
            Files.write(temporary, bytes);
            Files.move(temporary, target, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temporary);
        }
    }
}
