// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.artifact;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.m1tmc.agent.AgentRuntime;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URI;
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
import java.util.concurrent.TimeUnit;

public final class ArtifactCache {
    public static final int MAPPINGS_LIMIT = 32 * 1024 * 1024;
    private final Path cache;
    private final Fetcher fetcher;

    public ArtifactCache(Path cache, Fetcher fetcher) {
        this.cache = cache;
        this.fetcher = fetcher;
    }

    public static Path cacheDirectory() {
        String base = System.getProperty("os.name", "").startsWith("Windows")
            ? System.getenv("LOCALAPPDATA") : System.getenv("XDG_CACHE_HOME");
        Path configured = base == null || AgentRuntime.isBlank(base) ? null : Paths.get(base);
        Path root = configured != null && configured.isAbsolute() ? configured : Paths.get(System.getProperty("user.home"), ".cache");

        return root.resolve("m1tmc/agent/client-mappings");
    }

    public byte[] acquire(JsonObject artifact, String extension, int limit, boolean exact) throws Exception {
        String sha1 = artifact.get("sha1").getAsString();
        URI uri = URI.create(artifact.get("url").getAsString());
        long declaredSize = exact ? artifact.get("size").getAsLong() : limit;

        if (
            !sha1.matches("[a-f0-9]{40}") ||
            declaredSize <= 0 ||
            declaredSize > limit ||
            !"https".equals(uri.getScheme()) ||
            uri.getUserInfo() != null
        ) {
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

    public byte[] acquirePinnedMapping(JsonObject source, String label) throws Exception {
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

        if (
            bytes.length > MAPPINGS_LIMIT ||
            (downloaded && !sha256.equals(digest(bytes, "SHA-256"))) ||
            (source.has("source_sha1") && !source.get("source_sha1").getAsString().equals(digest(bytes)))
        ) {
            throw new IOException("Pinned historical mapping source checksum mismatch: " + label);
        }

        if (downloaded) {
            atomicWrite(path, bytes);
        }

        return bytes;
    }

    public static String mappingFilename(JsonObject source) {
        if (source.has("file")) {
            return source.get("file").getAsString();
        }

        return source.get("source").getAsString().contains("/yarn/") ? "yarn.jar" : "intermediary.jar";
    }

    public static byte[] readVerified(Path path, int limit, String expected, String algorithm) throws Exception {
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

    public static byte[] download(URI uri, int limit) throws IOException {
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(30);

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

    public static void privateDirectory(Path path) throws IOException {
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

    public static void atomicWrite(Path target, byte[] bytes) throws IOException {
        Path temporary = Files.createTempFile(target.getParent(), "artifact-", ".tmp");

        try {
            Files.write(temporary, bytes);
            Files.move(temporary, target, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temporary);
        }
    }

    public static byte[] readFile(Path path, int limit) throws IOException {
        if (Files.size(path) > limit) {
            throw new IOException("Cached Minecraft artifact exceeds its size limit");
        }

        try (InputStream input = Files.newInputStream(path)) {
            return AgentRuntime.read(input, limit);
        }
    }

    public static JsonObject json(byte[] bytes) {
        return new JsonParser().parse(new String(bytes, StandardCharsets.UTF_8)).getAsJsonObject();
    }

    private static String digest(byte[] bytes) throws Exception {
        return digest(bytes, "SHA-1");
    }

    public static String digest(byte[] bytes, String algorithm) throws Exception {
        return AgentRuntime.hex(MessageDigest.getInstance(algorithm).digest(bytes));
    }

    @FunctionalInterface
    public interface Fetcher {
        byte[] fetch(URI uri, int limit) throws IOException;
    }
}
