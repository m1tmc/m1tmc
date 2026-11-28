// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.reference;

import static com.m1tmc.agent.reference.JavaRuntimeDiscovery.environmentPath;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonPrimitive;
import com.m1tmc.agent.AgentRuntime;
import com.m1tmc.agent.artifact.ArtifactCache;
import com.m1tmc.agent.client.EntityMappingBridge;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.concurrent.TimeUnit;

public final class EntityReferenceSetup {
    private static final int JSON_BYTES = 2 * 1024 * 1024;
    private static final int MAPPING_BYTES = 32 * 1024 * 1024;
    private static final int JAR_BYTES = 128 * 1024 * 1024;
    private static final String RESOURCES = "/META-INF/m1tmc/";
    private static final boolean WINDOWS = System.getProperty("os.name").startsWith("Windows");
    private static final boolean MAC = System.getProperty("os.name").startsWith("Mac");

    private final Path workspace;
    private final Path geometry;
    private final Path installed;
    private final String release;
    private final JsonObject request;
    private final JsonObject pin;
    private final Path officialCache;
    private final Path artifactCache;
    private final List<Path> launchers;

    private EntityReferenceSetup(Path workspace, Path geometry, Path installed) throws IOException {
        this.workspace = workspace;
        this.geometry = geometry;
        this.installed = installed;

        request = ArtifactCache.json(ArtifactCache.readFile(workspace.resolve("request.json"), JSON_BYTES));

        release = request.get("release").getAsString();

        if (!release.matches("[0-9]+(?:\\.[0-9]+){1,2}")) {
            throw new IOException("Invalid exact release identity");
        }

        pin = request.getAsJsonObject("pin");
        officialCache = ArtifactCache.cacheDirectory();
        artifactCache = geometry.getParent().resolve("entity-reference-artifacts");

        final Path home = Paths.get(System.getProperty("user.home"));

        if (WINDOWS) {
            Path roaming = environmentPath("APPDATA", home.resolve("AppData/Roaming"));
            launchers = Arrays.asList(
                roaming.resolve(".minecraft"),
                roaming.resolve("PrismLauncher"),
                environmentPath("LOCALAPPDATA", home.resolve("AppData/Local")).resolve("PrismLauncher")
            );
        } else if (MAC) {
            launchers = Arrays.asList(
                home.resolve("Library/Application Support/minecraft"),
                home.resolve("Library/Application Support/PrismLauncher")
            );
        } else {
            launchers = Arrays.asList(
                home.resolve(".minecraft"),
                environmentPath("XDG_DATA_HOME", home.resolve(".local/share")).resolve("PrismLauncher"),
                home.resolve(".local/share/PrismLauncher"),
                home.resolve(".var/app/org.prismlauncher.PrismLauncher/data/PrismLauncher")
            );
        }
    }

    public static void main(String[] arguments) {
        try {
            if (arguments.length != 3) {
                throw new IOException("Expected entity reference working directory and installed geometry resources");
            }

            new EntityReferenceSetup(Paths.get(arguments[0]), Paths.get(arguments[1]), Paths.get(arguments[2])).prepare();
        } catch (Exception failure) {
            System.err.println(failure.getMessage());
            System.exit(1);
        }
    }

    private void prepare() throws Exception {
        ArtifactCache.privateDirectory(artifactCache);

        byte[] metadataBytes = metadata();
        JsonObject metadata = ArtifactCache.json(metadataBytes);
        JsonObject downloads = metadata.getAsJsonObject("downloads");
        JsonObject artifact = downloads.getAsJsonObject("client");

        if (
            !release.equals(metadata.get("id").getAsString()) ||
            !pin.get("client_sha1").equals(artifact.get("sha1")) ||
            !pin.get("server_sha1").equals(downloads.getAsJsonObject("server").get("sha1"))
        ) {
            throw new IOException("Exact release metadata and runtime identities disagree");
        }

        int protocol = request.get("protocol").getAsInt();
        JsonObject requirement = metadata.getAsJsonObject("javaVersion");

        int requiredJava = Math.max(17, requirement == null ? 8 : requirement.get("majorVersion").getAsInt());
        Path java = JavaRuntimeDiscovery.find(requiredJava, installed, geometry, launchers, release);

        try (InputStream source = EntityReferenceSetup.class.getResourceAsStream(RESOURCES + "ExtractGeometry.java")) {
            if (!request.get("java_source_sha256").getAsString().equals(sha(AgentRuntime.read(source, JSON_BYTES), "SHA-256"))) {
                throw new IOException("Installed entity extractor does not match this m1tmc build");
            }
        }

        try (InputStream resource = EntityReferenceSetup.class.getResourceAsStream(RESOURCES + "LegacyGeometryMappings.json")) {
            JsonObject definitions = ArtifactCache.json(AgentRuntime.read(resource, JSON_BYTES)).getAsJsonObject("releases");
            Path mapping = mapping(metadata, definitions, protocol);
            Path client = client(artifact);
            List<Path> classpath = new ArrayList<>();

            Path staged = Files.copy(client, workspace.resolve("client.jar"));

            if (!checksum(staged, "SHA-256", pin.get("runtime_sha256").getAsString(), artifact.get("size").getAsLong())) {
                throw new IOException("Minecraft client changed while preparing the extractor");
            }

            classpath.add(staged);

            for (Path library : libraries(metadata)) {
                classpath.add(library);
            }

            classpath.add(Paths.get(EntityReferenceSetup.class.getProtectionDomain().getCodeSource().getLocation().toURI()));

            List<String> paths = new ArrayList<>();

            for (Path path : classpath) {
                paths.add(path.toString());
            }

            JsonObject provenance = new JsonObject();

            for (String field : Arrays.asList("client_sha1", "runtime_sha256", "server_sha1", "mappings_sha1")) {
                provenance.add(field, pin.get(field));
            }

            provenance.addProperty("metadata_sha1", sha(metadataBytes, "SHA-1"));
            provenance.addProperty("release", release);
            provenance.addProperty("protocol", protocol);

            Path provenanceFile = workspace.resolve("provenance.json");
            Files.write(provenanceFile, provenance.toString().getBytes(StandardCharsets.UTF_8));

            List<String> command = new ArrayList<>(Arrays.asList(
                java.toString(),
                "-Djava.awt.headless=true",
                "-Xmx512m",
                "-cp",
                String.join(File.pathSeparator, paths),
                "com.m1tmc.geometry.ExtractGeometry",
                release,
                Integer.toString(protocol),
                mapping.toString(),
                provenanceFile.toString(),
                workspace.resolve("EntityGeometry.json").toString()
            ));

            if (protocol < 477) {
                command.add(workspace.resolve("request.json").toString());
            }

            command.add("--entities");
            run(command, "Minecraft entity extraction", 90);
        }
    }

    private byte[] metadata() throws Exception {
        List<Path> candidates = new ArrayList<>();
        candidates.add(geometry.resolve("artifacts").resolve(release).resolve("version.json"));

        for (Path launcher : launchers) {
            candidates.add(launcher.resolve("versions").resolve(release).resolve(release + ".json"));
        }

        for (JsonElement hash : pin.getAsJsonArray("metadata_sha1")) {
            candidates.add(officialCache.resolve(hash.getAsString() + ".json"));
        }

        for (Path candidate : candidates) {
            if (Files.isRegularFile(candidate) && Files.size(candidate) <= JSON_BYTES) {
                byte[] bytes = ArtifactCache.readFile(candidate, JSON_BYTES);

                if (pin.getAsJsonArray("metadata_sha1").contains(new JsonPrimitive(sha(bytes, "SHA-1")))) {
                    return bytes;
                }
            }
        }

        ArtifactCache.privateDirectory(officialCache);

        Exception failure = null;

        for (JsonElement hash : pin.getAsJsonArray("metadata_sha1")) {
            String checksum = hash.getAsString();
            JsonObject descriptor = descriptor("sha1", checksum, "https://piston-meta.mojang.com/v1/packages/" + checksum + "/" + release + ".json");

            try {
                return new ArtifactCache(officialCache, ArtifactCache::download).acquire(descriptor, ".json", JSON_BYTES, false);
            } catch (Exception error) {
                failure = error;
            }
        }

        throw new IOException("Pinned Minecraft release metadata is unavailable: " + (failure == null ? release : failure.getMessage()), failure);
    }

    private Path client(JsonObject artifact) throws Exception {
        List<Path> candidates = new ArrayList<>();
        candidates.add(geometry.resolve("artifacts").resolve(release).resolve("client.jar"));

        for (Path launcher : launchers) {
            candidates.add(launcher.resolve("versions").resolve(release).resolve(release + ".jar"));
            candidates.add(launcher.resolve("libraries/com/mojang/minecraft").resolve(release).resolve("minecraft-" + release + "-client.jar"));
        }

        return jar(artifact, candidates, pin.get("runtime_sha256").getAsString(), "Minecraft " + release + " client");
    }

    private List<Path> libraries(JsonObject metadata) throws Exception {
        List<Path> result = new ArrayList<>();

        for (JsonElement value : metadata.getAsJsonArray("libraries")) {
            JsonObject library = value.getAsJsonObject();
            JsonObject downloads = library.getAsJsonObject("downloads");
            JsonObject artifact = downloads == null ? null : downloads.getAsJsonObject("artifact");

            if (artifact == null || !allowedLibrary(library)) {
                continue;
            }

            String path = artifact.get("path").getAsString();

            if (path.contains("-natives-")) {
                continue;
            }

            List<Path> candidates = new ArrayList<>();

            for (Path launcher : launchers) {
                candidates.add(launcher.resolve("libraries").resolve(path));
            }

            Path libraryFile = jar(artifact, candidates, null, "Java library " + path);
            Path staged = Files.copy(libraryFile, workspace.resolve("library-" + result.size() + ".jar"));

            if (!checksum(staged, "SHA-1", artifact.get("sha1").getAsString(), artifact.get("size").getAsLong())) {
                throw new IOException("Java library changed while preparing the extractor: " + path);
            }

            result.add(staged);
        }

        return result;
    }

    private static boolean allowedLibrary(JsonObject library) {
        if (!library.has("rules")) {
            return true;
        }

        String os = WINDOWS ? "windows" : MAC ? "osx" : "linux";
        boolean allowed = false;

        for (JsonElement rule : library.getAsJsonArray("rules")) {
            JsonObject value = rule.getAsJsonObject();
            JsonObject platform = value.getAsJsonObject("os");

            if (value.has("features")) {
                continue;
            }

            boolean matchesPlatform = platform == null || (
                (!platform.has("arch") || System.getProperty("os.arch").matches(platform.get("arch").getAsString())) &&
                (!platform.has("name") || os.equals(platform.get("name").getAsString())) &&
                (!platform.has("version") || System.getProperty("os.version").matches(platform.get("version").getAsString()))
            );

            if (matchesPlatform) {
                allowed = "allow".equals(value.get("action").getAsString());
            }
        }

        return allowed;
    }

    private Path jar(JsonObject artifact, List<Path> candidates, String strongHash, String name) throws Exception {
        String hash = artifact.get("sha1").getAsString();
        long size = artifact.get("size").getAsLong();

        if (!hash.matches("[0-9a-f]{40}") || size <= 0 || size > JAR_BYTES) {
            throw new IOException("Invalid metadata for " + name);
        }

        for (Path candidate : candidates) {
            if (checksum(candidate, "SHA-1", hash, size) &&
                    (strongHash == null || checksum(candidate, "SHA-256", strongHash, size))) {
                return candidate;
            }
        }

        ArtifactCache provisioner = new ArtifactCache(artifactCache, ArtifactCache::download);
        Path acquired = artifactCache.resolve(hash + ".jar");

        try {
            byte[] bytes = provisioner.acquire(artifact, ".jar", JAR_BYTES, true);

            if (strongHash != null && !strongHash.equals(sha(bytes, "SHA-256"))) {
                throw new IOException("Exact client SHA-256 mismatch");
            }

            return acquired;
        } catch (Exception failure) {
            throw new IOException("Could not acquire " + name + ": " + failure.getMessage(), failure);
        }
    }

    private Path mapping(JsonObject metadata, JsonObject definitions, int protocol) throws Exception {
        Path result = workspace.resolve("mappings");

        JsonObject entry = definitions.getAsJsonObject(release);

        if ((protocol < 477 && !entry.has("classes")) || entry.has("official_selection_bridge")) {
            Path artifacts = Files.createDirectory(workspace.resolve("bridge-sources"));
            LinkedHashSet<String> acquired = new LinkedHashSet<>();
            bridgeSources(definitions, release, artifacts, acquired);
            bridgeSources(definitions, EntityMappingBridge.baseline(entry), artifacts, acquired);

            byte[] generated = EntityMappingBridge.generate(artifacts, definitions, release, pin.get("server_sha1").getAsString(), MAPPING_BYTES);
            Files.write(result, generated);
        } else if (protocol < 477) {
            byte[] adapter;
            try (InputStream input = EntityReferenceSetup.class.getResourceAsStream(RESOURCES + "LegacyGeometryMappings.json")) {
                adapter = AgentRuntime.read(input, JSON_BYTES);
            }

            if (!pin.get("mappings_sha1").getAsString().equals(sha(adapter, "SHA-1"))) {
                adapter = new String(adapter, StandardCharsets.UTF_8).replace("\r\n", "\n")
                    .getBytes(StandardCharsets.UTF_8);
            }

            Files.write(result, adapter);
        } else {
            JsonObject artifact = metadata.getAsJsonObject("downloads").getAsJsonObject("client_mappings");

            if (artifact == null) {
                Files.createFile(result);
            } else {
                if (!pin.get("mappings_sha1").getAsString().equals(artifact.get("sha1").getAsString())) {
                    throw new IOException("Official client mapping identity mismatch");
                }

                ArtifactCache.privateDirectory(officialCache);
                byte[] bytes = new ArtifactCache(officialCache, ArtifactCache::download).acquire(artifact, ".txt", MAPPING_BYTES, true);
                JsonObject expected = null;

                for (JsonElement value : entry.getAsJsonArray("sources")) {
                    if (value.getAsJsonObject().has("file") && "client.txt".equals(value.getAsJsonObject().get("file").getAsString())) {
                        expected = value.getAsJsonObject();
                        break;
                    }
                }

                if (expected == null || !expected.get("source_sha256").getAsString().equals(sha(bytes, "SHA-256"))) {
                    throw new IOException("Pinned client mapping SHA-256 mismatch");
                }

                Files.write(result, bytes);
            }
        }

        byte[] bytes = ArtifactCache.readFile(result, MAPPING_BYTES);

        if (!pin.get("mappings_sha1").getAsString().equals(sha(bytes, "SHA-1"))) {
            throw new IOException("Effective entity reference mapping checksum mismatch");
        }

        return result;
    }

    private void bridgeSources(JsonObject definitions, String version, Path root, LinkedHashSet<String> visited) throws Exception {
        if (!visited.add(version)) {
            return;
        }

        JsonObject entry = definitions.getAsJsonObject(version);
        Path folder = Files.createDirectories(root.resolve(version));

        ArtifactCache provisioner = new ArtifactCache(artifactCache, ArtifactCache::download);

        for (JsonElement value : entry.getAsJsonArray("sources")) {
            JsonObject source = value.getAsJsonObject();
            String filename = ArtifactCache.mappingFilename(source);
            Files.write(folder.resolve(filename), provisioner.acquirePinnedMapping(source, version + "/" + filename));
        }

        for (String bridge : Arrays.asList("selection_bridge", "official_selection_bridge")) {
            if (entry.has(bridge)) {
                bridgeSources(definitions, entry.get(bridge).getAsString(), root, visited);
            }
        }
    }

    private void run(List<String> command, String operation, int seconds) throws Exception {
        ProcessBuilder builder = new ProcessBuilder(command).directory(workspace.toFile()).inheritIO();

        for (String variable : Arrays.asList("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "JDK_JAVA_OPTIONS")) {
            builder.environment().remove(variable);
        }

        Process process = builder.start();

        if (!process.waitFor(seconds, TimeUnit.SECONDS)) {
            process.destroyForcibly().waitFor();
            throw new IOException(operation + " timed out");
        }

        if (process.exitValue() != 0) {
            throw new IOException(operation + " failed with exit status " + process.exitValue());
        }
    }

    private static JsonObject descriptor(String name, String checksum, String url) {
        JsonObject value = new JsonObject();
        value.addProperty(name, checksum);
        value.addProperty("url", url);

        return value;
    }

    private static boolean checksum(Path file, String algorithm, String expected, long size) throws Exception {
        return Files.isRegularFile(file) && Files.size(file) == size && expected.equals(sha(file, algorithm, size));
    }

    private static String sha(byte[] bytes, String algorithm) throws Exception {
        return AgentRuntime.hex(MessageDigest.getInstance(algorithm).digest(bytes));
    }

    private static String sha(Path file, String algorithm, long size) throws Exception {
        MessageDigest digest = MessageDigest.getInstance(algorithm);

        try (InputStream input = Files.newInputStream(file)) {
            byte[] buffer = new byte[65536];
            long remaining = size;

            while (remaining != 0) {
                int count = input.read(buffer, 0, (int)Math.min(remaining, buffer.length));

                if (count <= 0) {
                    return "";
                }

                digest.update(buffer, 0, count);
                remaining -= count;
            }

            return input.read() < 0 ? AgentRuntime.hex(digest.digest()) : "";
        }
    }
}
