// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.URI;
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
import java.util.stream.Stream;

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
        request = ClientMappingProvisioner.json(ClientMappingProvisioner.readFile(workspace.resolve("request.json"), JSON_BYTES));
        release = request.get("release").getAsString();
        if (!release.matches("[0-9]+(?:\\.[0-9]+){1,2}")) {
            throw new IOException("Invalid exact release identity");
        }
        pin = request.getAsJsonObject("pin");
        officialCache = ClientMappingProvisioner.cacheDirectory();
        artifactCache = geometry.getParent().resolve("entity-reference-artifacts");
        final Path home = Paths.get(System.getProperty("user.home"));
        if (WINDOWS) {
            Path roaming = environmentPath("APPDATA", home.resolve("AppData/Roaming"));
            launchers = Arrays.asList(roaming.resolve(".minecraft"), roaming.resolve("PrismLauncher"),
                environmentPath("LOCALAPPDATA", home.resolve("AppData/Local")).resolve("PrismLauncher"));
        } else if (MAC) {
            launchers = Arrays.asList(home.resolve("Library/Application Support/minecraft"),
                home.resolve("Library/Application Support/PrismLauncher"));
        } else {
            launchers = Arrays.asList(home.resolve(".minecraft"),
                environmentPath("XDG_DATA_HOME", home.resolve(".local/share")).resolve("PrismLauncher"),
                home.resolve(".local/share/PrismLauncher"),
                home.resolve(".var/app/org.prismlauncher.PrismLauncher/data/PrismLauncher"));
        }
    }

    private static Path environmentPath(String name, Path fallback) {
        String value = System.getenv(name);
        if (value == null || value.isEmpty()) {
            return fallback;
        }
        Path path = Paths.get(value);
        return path.isAbsolute() ? path : fallback;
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

    private static JsonObject descriptor(String name, String checksum, String url) {
        JsonObject value = new JsonObject();
        value.addProperty(name, checksum);
        value.addProperty("url", url);
        return value;
    }

    private static boolean checksum(Path file, String algorithm, String expected, long size) throws Exception {
        return Files.isRegularFile(file) && Files.size(file) == size && expected.equals(sha(file, algorithm, size));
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
                byte[] bytes = ClientMappingProvisioner.readFile(candidate, JSON_BYTES);
                if (pin.getAsJsonArray("metadata_sha1").contains(new com.google.gson.JsonPrimitive(sha(bytes, "SHA-1")))) {
                    return bytes;
                }
            }
        }
        ClientMappingProvisioner.privateDirectory(officialCache);
        Exception failure = null;
        for (JsonElement hash : pin.getAsJsonArray("metadata_sha1")) {
            String checksum = hash.getAsString();
            JsonObject descriptor = descriptor("sha1", checksum, "https://piston-meta.mojang.com/v1/packages/" + checksum + "/" + release + ".json");
            try {
                return ClientMappingProvisioner.system().acquire(descriptor, ".json", JSON_BYTES, false);
            } catch (Exception error) {
                failure = error;
            }
        }
        throw new IOException("Pinned Minecraft release metadata is unavailable: " + (failure == null ? release : failure.getMessage()), failure);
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
        ClientMappingProvisioner provisioner = new ClientMappingProvisioner(artifactCache, ClientMappingProvisioner::download);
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

    private Path client(JsonObject artifact) throws Exception {
        List<Path> candidates = new ArrayList<>();
        candidates.add(geometry.resolve("artifacts").resolve(release).resolve("client.jar"));
        for (Path launcher : launchers) {
            candidates.add(launcher.resolve("versions").resolve(release).resolve(release + ".jar"));
            candidates.add(launcher.resolve("libraries/com/mojang/minecraft").resolve(release).resolve("minecraft-" + release + "-client.jar"));
        }
        return jar(artifact, candidates, pin.get("runtime_sha256").getAsString(), "Minecraft " + release + " client");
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
            if (!value.has("features") && (platform == null || (!platform.has("arch") ||
                    System.getProperty("os.arch").matches(platform.get("arch").getAsString())) &&
                    (!platform.has("name") || os.equals(platform.get("name").getAsString())) &&
                    (!platform.has("version") || System.getProperty("os.version").matches(platform.get("version").getAsString())))) {
                allowed = "allow".equals(value.get("action").getAsString());
            }
        }
        return allowed;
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

    private static Path resource(Path destination, String name) throws IOException {
        try (InputStream source = EntityReferenceSetup.class.getResourceAsStream(RESOURCES + name)) {
            if (source == null) {
                throw new IOException("Missing packaged entity reference resource " + name);
            }
            Files.copy(source, destination);
        }
        return destination;
    }

    private void bridgeSources(JsonObject definitions, String version, Path root, LinkedHashSet<String> visited) throws Exception {
        if (!visited.add(version)) {
            return;
        }
        JsonObject entry = definitions.getAsJsonObject(version);
        Path folder = Files.createDirectories(root.resolve(version));
        for (JsonElement value : entry.getAsJsonArray("sources")) {
            JsonObject source = value.getAsJsonObject();
            String url = source.get("source").getAsString();
            String filename = source.has("file") ? source.get("file").getAsString() : url.contains("/yarn/") ? "yarn.jar" : "intermediary.jar";
            String hash = source.get("source_sha256").getAsString();
            Path cached = artifactCache.resolve(hash + ".mapping");
            byte[] bytes = Files.isRegularFile(cached) && Files.size(cached) <= MAPPING_BYTES
                ? ClientMappingProvisioner.readFile(cached, MAPPING_BYTES) : new byte[0];
            if (!hash.equals(sha(bytes, "SHA-256"))) {
                try {
                    bytes = ClientMappingProvisioner.download(URI.create(url), MAPPING_BYTES);
                } catch (IOException unavailable) {
                    throw new IOException("Could not acquire pinned mapping " + version + "/" + filename + ": " +
                        unavailable.getMessage(), unavailable);
                }
                if (!hash.equals(sha(bytes, "SHA-256"))) {
                    throw new IOException("Pinned historical mapping source checksum mismatch: " + version + "/" + filename);
                }
                ClientMappingProvisioner.atomicWrite(cached, bytes);
            }
            Files.write(folder.resolve(filename), bytes);
        }
        for (String bridge : Arrays.asList("selection_bridge", "official_selection_bridge")) {
            if (entry.has(bridge)) {
                bridgeSources(definitions, entry.get(bridge).getAsString(), root, visited);
            }
        }
    }

    private Path bridgePython() throws IOException, InterruptedException {
        List<Path> candidates = new ArrayList<>();
        candidates.add(installed.resolve(WINDOWS ? "geometry/python/python.exe" : "geometry/python/bin/python3"));
        for (String directory : System.getenv().getOrDefault("PATH", "").split(File.pathSeparator)) {
            if (directory.isEmpty()) {
                continue;
            }
            Path bin = Paths.get(directory);
            // The Windows Store aliases and macOS developer-tools stub can prompt for installation.
            if (!bin.isAbsolute() || (WINDOWS && bin.endsWith(Paths.get("Microsoft", "WindowsApps"))) ||
                    (MAC && bin.equals(Paths.get("/usr/bin")))) {
                continue;
            }
            if (WINDOWS) {
                candidates.add(bin.resolve("python3.exe"));
                candidates.add(bin.resolve("python.exe"));
            } else {
                candidates.add(bin.resolve("python3"));
            }
        }
        if (MAC) {
            candidates.add(Paths.get("/opt/homebrew/bin/python3"));
            candidates.add(Paths.get("/usr/local/bin/python3"));
        }
        for (Path candidate : candidates) {
            if (!Files.isRegularFile(candidate)) {
                continue;
            }
            List<String> probe = Arrays.asList(candidate.toString(), "-I", "-B", "-c",
                "import sys; sys.exit(0 if sys.version_info >= (3, 8) else 1)");
            Process process;
            try {
                process = new ProcessBuilder(probe).directory(workspace.toFile()).inheritIO().start();
            } catch (IOException unsupported) {
                continue;
            }
            if (process.waitFor(3, TimeUnit.SECONDS)) {
                if (process.exitValue() == 0) {
                    return candidate;
                }
            } else {
                process.destroyForcibly().waitFor();
            }
        }
        throw new IOException("The historical mapping bridge for Minecraft " + release + " requires Python 3.8 or newer. " +
            "No compatible interpreter is available in the application or environment.");
    }

    private Path mapping(JsonObject metadata, Path metadataFile, JsonObject definitions, int protocol) throws Exception {
        Path result = workspace.resolve("mappings");
        JsonObject entry = definitions.getAsJsonObject(release);
        if ((protocol < 477 && !entry.has("classes")) || entry.has("official_selection_bridge")) {
            Path python = bridgePython();
            Path artifacts = Files.createDirectory(workspace.resolve("bridge-sources"));
            bridgeSources(definitions, release, artifacts, new LinkedHashSet<>());
            if (protocol < 477 && !entry.has("selection_bridge")) {
                bridgeSources(definitions, protocol < 47 ? "1.7.10" : "1.8.9", artifacts, new LinkedHashSet<>());
            }
            Path adapter = resource(workspace.resolve("LegacyGeometryMappings.json"), "LegacyGeometryMappings.json");
            Path generator = resource(workspace.resolve("GenerateEntityReferences.py"), "GenerateEntityReferences.py");
            resource(workspace.resolve("GenerateLegacyMappings.py"), "GenerateLegacyMappings.py");
            run(Arrays.asList(python.toString(), "-E", "-s", "-B", "-X", "utf8", generator.toString(), "--resolve-bridge", result.toString(),
                "--legacy-pins", adapter.toString(), "--version-metadata", metadataFile.toString(), "--artifacts", artifacts.toString(), release),
                "Historical mapping bridge", 45);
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
                ClientMappingProvisioner.privateDirectory(officialCache);
                byte[] bytes = ClientMappingProvisioner.system().acquire(artifact, ".txt", MAPPING_BYTES, true);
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
        byte[] bytes = ClientMappingProvisioner.readFile(result, MAPPING_BYTES);
        if (!pin.get("mappings_sha1").getAsString().equals(sha(bytes, "SHA-1"))) {
            throw new IOException("Effective entity reference mapping checksum mismatch");
        }
        return result;
    }

    private Path java(int required) throws IOException {
        LinkedHashSet<Path> candidates = new LinkedHashSet<>();
        candidates.add(Paths.get(System.getProperty("java.home")));
        candidates.add(environmentPath("JAVA_HOME", Paths.get(System.getProperty("java.home"))));
        candidates.add(installed.resolve("geometry/java"));
        candidates.add(geometry.resolve("java-" + required));
        for (String directory : System.getenv().getOrDefault("PATH", "").split(File.pathSeparator)) {
            if (!directory.isEmpty()) {
                Path bin = Paths.get(directory);
                Path launcher = bin.resolve(WINDOWS ? "java.exe" : "java");
                if (launcher.isAbsolute() && Files.isRegularFile(launcher)) {
                    Path runtime = launcher.toRealPath().getParent().getParent();
                    candidates.add(runtime);
                }
            }
        }
        for (Path launcher : launchers) {
            for (String folder : Arrays.asList("java", "runtime")) {
                Path runtimes = launcher.resolve(folder);
                if (Files.isDirectory(runtimes)) {
                    try (Stream<Path> paths = Files.find(runtimes, 6, (path, attributes) ->
                            attributes.isRegularFile() && path.getFileName().toString().equals("release"))) {
                        paths.limit(64).map(Path::getParent).forEach(candidates::add);
                    }
                }
            }
        }
        if (MAC) {
            for (Path directory : Arrays.asList(Paths.get("/Library/Java/JavaVirtualMachines"),
                    Paths.get(System.getProperty("user.home"), "Library/Java/JavaVirtualMachines"))) {
                if (Files.isDirectory(directory)) {
                    try (Stream<Path> jdks = Files.list(directory)) {
                        jdks.limit(64).forEach(candidates::add);
                    }
                }
            }
        }
        if (!WINDOWS && !MAC && Files.isDirectory(Paths.get("/usr/lib/jvm"))) {
            try (java.nio.file.DirectoryStream<Path> installedJdks = Files.newDirectoryStream(Paths.get("/usr/lib/jvm"))) {
                for (Path jdk : installedJdks) {
                    candidates.add(jdk);
                }
            }
        }
        Path best = null;
        int bestVersion = Integer.MAX_VALUE;
        for (Path candidate : candidates) {
            Path home = Files.isRegularFile(candidate.resolve("release")) ? candidate : candidate.resolve("Contents/Home");
            Path launcher = home.resolve(WINDOWS ? "bin/java.exe" : "bin/java");
            if (!Files.isRegularFile(home.resolve("release")) || !Files.isRegularFile(launcher)) {
                continue;
            }
            for (String property : Files.readAllLines(home.resolve("release"))) {
                if (property.startsWith("JAVA_VERSION=\"")) {
                    String version = property.substring("JAVA_VERSION=\"".length()).split("[.\"+-]")[0];
                    int major = Integer.parseInt(version);
                    if (major >= required && major < bestVersion) {
                        best = launcher;
                        bestVersion = major;
                    }
                }
            }
        }
        if (best != null) {
            return best;
        }
        throw new IOException("A local Java runtime " + required + " or newer is required to extract Minecraft " + release + " entity references");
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

    private void prepare() throws Exception {
        ClientMappingProvisioner.privateDirectory(artifactCache);
        byte[] metadataBytes = metadata();
        JsonObject metadata = ClientMappingProvisioner.json(metadataBytes);
        JsonObject downloads = metadata.getAsJsonObject("downloads");
        JsonObject artifact = downloads.getAsJsonObject("client");
        if (!release.equals(metadata.get("id").getAsString()) || !pin.get("client_sha1").equals(artifact.get("sha1")) ||
                !pin.get("server_sha1").equals(downloads.getAsJsonObject("server").get("sha1"))) {
            throw new IOException("Exact release metadata and runtime identities disagree");
        }
        Path metadataFile = workspace.resolve("metadata.json");
        Files.write(metadataFile, metadataBytes);
        int protocol = request.get("protocol").getAsInt();
        JsonObject requirement = metadata.getAsJsonObject("javaVersion");
        Path java = java(Math.max(17, requirement == null ? 8 : requirement.get("majorVersion").getAsInt()));
        try (InputStream source = EntityReferenceSetup.class.getResourceAsStream(RESOURCES + "ExtractGeometry.java")) {
            if (!request.get("java_source_sha256").getAsString().equals(sha(AgentRuntime.read(source, JSON_BYTES), "SHA-256"))) {
                throw new IOException("Installed entity extractor does not match this m1tmc build");
            }
        }
        try (InputStream resource = EntityReferenceSetup.class.getResourceAsStream(RESOURCES + "LegacyGeometryMappings.json")) {
            JsonObject definitions = ClientMappingProvisioner.json(AgentRuntime.read(resource, JSON_BYTES)).getAsJsonObject("releases");
            Path mapping = mapping(metadata, metadataFile, definitions, protocol);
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
            List<String> command = new ArrayList<>(Arrays.asList(java.toString(), "-Djava.awt.headless=true", "-Xmx512m",
                "-cp", String.join(File.pathSeparator, paths), "dev.m1tmc.geometry.ExtractGeometry", release, Integer.toString(protocol),
                mapping.toString(), provenanceFile.toString(), workspace.resolve("EntityGeometry.json").toString()));
            if (protocol < 477) {
                command.add(workspace.resolve("request.json").toString());
            }
            command.add("--entities");
            run(command, "Minecraft entity extraction", 90);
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
}
