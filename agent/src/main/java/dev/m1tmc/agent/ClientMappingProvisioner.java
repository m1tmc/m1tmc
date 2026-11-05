// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.AclEntry;
import java.nio.file.attribute.AclEntryPermission;
import java.nio.file.attribute.AclEntryFlag;
import java.nio.file.attribute.AclEntryType;
import java.nio.file.attribute.AclFileAttributeView;
import java.nio.file.attribute.PosixFilePermissions;
import java.security.MessageDigest;
import java.util.EnumSet;
import java.util.HexFormat;
import java.util.List;

final class ClientMappingProvisioner {
    static final URI MANIFEST = URI.create("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
    private static final int JSON_LIMIT = 8 * 1024 * 1024;
    private static final int MAPPINGS_LIMIT = 32 * 1024 * 1024;
    @FunctionalInterface
    interface Fetcher {
        byte[] fetch(URI uri, int limit) throws IOException;
    }
    record Resolved(String release, ClientMappings mappings) {}
    private final Path cache;
    private final Fetcher fetcher;

    ClientMappingProvisioner(Path cache, Fetcher fetcher) {
        this.cache = cache;
        this.fetcher = fetcher;
    }

    static ClientMappingProvisioner system() {
        String base = System.getProperty("os.name", "").startsWith("Windows")
            ? System.getenv("LOCALAPPDATA") : System.getenv("XDG_CACHE_HOME");
        Path root = base == null || base.isBlank() ? Path.of(System.getProperty("user.home"), ".cache") : Path.of(base);
        return new ClientMappingProvisioner(root.resolve("m1tmc/agent/client-mappings"), ClientMappingProvisioner::download);
    }

    static String detectRelease(ClassLoader loader) throws IOException {
        try (InputStream input = loader.getResourceAsStream("version.json")) {
            if (input == null) {
                return null;
            }
            String release = json(read(input, 65536)).get("id").getAsString();
            if (release.length() >= 32 || !release.matches("[A-Za-z0-9._+-]+")) {
                throw new IOException("Invalid Minecraft client release identity");
            }
            return release;
        } catch (RuntimeException failure) {
            throw new IOException("Invalid Minecraft version.json", failure);
        }
    }

    Resolved resolve(ClassLoader loader) throws Exception {
        String release = detectRelease(loader);
        if (release == null) {
            return null;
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
            for (var candidate : manifest.getAsJsonArray("versions")) {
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
        if (downloads == null || !downloads.has("client_mappings")) {
            throw new UnsupportedOperationException("This release does not publish compatible official client mappings");
        }
        JsonObject artifact = downloads.getAsJsonObject("client_mappings");
        byte[] mappings = acquire(artifact, ".txt", MAPPINGS_LIMIT, true);
        atomicWrite(entryPath, entry.toString().getBytes(StandardCharsets.UTF_8));
        return new Resolved(release, ClientMappings.read(new String(mappings, StandardCharsets.UTF_8)));
    }

    private byte[] acquire(JsonObject artifact, String extension, int limit, boolean exact) throws Exception {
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
        return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-1").digest(bytes));
    }

    private static JsonObject json(byte[] bytes) {
        return JsonParser.parseString(new String(bytes, StandardCharsets.UTF_8)).getAsJsonObject();
    }

    private static byte[] readFile(Path path, int limit) throws IOException {
        if (Files.size(path) > limit) {
            throw new IOException("Cached Minecraft artifact exceeds its size limit");
        }
        try (InputStream input = Files.newInputStream(path)) {
            return read(input, limit);
        }
    }

    private static byte[] read(InputStream input, int limit) throws IOException {
        byte[] bytes = input.readNBytes(limit + 1);
        if (bytes.length > limit) {
            throw new IOException("Minecraft artifact exceeds its size limit");
        }
        return bytes;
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
                    var output = new java.io.ByteArrayOutputStream();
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

    private static void privateDirectory(Path path) throws IOException {
        if (Files.isSymbolicLink(path)) {
            throw new IOException("Minecraft mapping cache must not be a symbolic link");
        }
        if (path.getFileSystem().supportedFileAttributeViews().contains("posix")) {
            Files.createDirectories(path, PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rwx------")));
            var owner = path.getFileSystem().getUserPrincipalLookupService().lookupPrincipalByName(System.getProperty("user.name"));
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
            var owner = path.getFileSystem().getUserPrincipalLookupService().lookupPrincipalByName(System.getProperty("user.name"));
            if (!acl.getOwner().equals(owner)) {
                throw new IOException("Minecraft mapping cache belongs to another user");
            }
            acl.setAcl(List.of(AclEntry.newBuilder().setType(AclEntryType.ALLOW).setPrincipal(owner)
                .setPermissions(EnumSet.allOf(AclEntryPermission.class))
                .setFlags(AclEntryFlag.FILE_INHERIT, AclEntryFlag.DIRECTORY_INHERIT).build()));
        }
    }

    private static void atomicWrite(Path target, byte[] bytes) throws IOException {
        Path temporary = Files.createTempFile(target.getParent(), "artifact-", ".tmp");
        try {
            Files.write(temporary, bytes);
            Files.move(temporary, target, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temporary);
        }
    }
}
