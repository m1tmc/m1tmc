// SPDX-License-Identifier: MPL-2.0

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HexFormat;
import java.util.List;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipFile;

public class GeometrySetup {
    public static void main(String[] args) {
        Path temporary = null;
        int exitCode = 0;
        boolean staged = args.length >= 2 && args[0].equals("--stage");

        try {
            if (staged) {
                temporary = Path.of(args[1]).toAbsolutePath();
                args = Arrays.copyOfRange(args, 2, args.length);
            }

            if (args.length != 9 && args.length != 11) {
                throw new IllegalArgumentException("Usage: java GeometrySetup.java <server.jar> <m1tmc-geometry> <ExtractGeometry.java> <mappings-or-adapter> <release> <protocol> <server-sha1> <mappings-sha1> <metadata-sha1> [<client.jar> <client-sha1>]. Asset hashes must come from official metadata; a historical adapter must match the bundled checksum. Requires JDK 17+ or the release Java requirement, whichever is newer.");
            }

            Path server = Path.of(args[0]).toAbsolutePath();
            Path validator = Path.of(args[1]).toAbsolutePath();
            Path extractor = Path.of(args[2]).toAbsolutePath();
            Path mappings = Path.of(args[3]).toAbsolutePath();
            String release = args[4];
            int protocol = Integer.parseInt(args[5]);

            if (!release.matches("[A-Za-z0-9._+-]{1,80}") ||
                protocol < 0 ||
                !args[6].matches("[0-9a-f]{40}") ||
                !args[7].matches("[0-9a-f]{40}") ||
                !args[8].matches("[0-9a-f]{40}")) {
                throw new IllegalArgumentException("Invalid release or official provenance");
            }

            if (Runtime.version().feature() < 17 ||
                !Files.isRegularFile(server) ||
                Files.size(server) > 128 * 1024 * 1024 ||
                !digest(server, "SHA-1").equals(args[6]) ||
                !digest(mappings, "SHA-1").equals(args[7])) {
                throw new IllegalArgumentException("Server or official mappings checksum mismatch, or incompatible Java runtime.");
            }

            if (staged) {
                if (!Files.isDirectory(temporary, LinkOption.NOFOLLOW_LINKS)) {
                    throw new IllegalArgumentException("The geometry workspace is unavailable.");
                }

                try (var entries = Files.list(temporary)) {
                    if (entries.findAny().isPresent()) {
                        throw new IllegalArgumentException("The geometry workspace must be empty.");
                    }
                }
            } else {
                temporary = Files.createTempDirectory(geometryDirectory(validator), "setup-");
            }

            boolean historical = args.length == 11;
            Path bundleCopy = temporary.resolve("server.jar");
            Files.copy(server, bundleCopy);

            if (!digest(bundleCopy, "SHA-1").equals(args[6])) {
                throw new IllegalArgumentException("The server bundle changed during setup.");
            }

            List<String> classpath = new ArrayList<>();

            if (historical) {
                Path client = Path.of(args[9]).toAbsolutePath();

                if (!args[10].matches("[0-9a-f]{40}") ||
                    !Files.isRegularFile(client) ||
                    Files.size(client) > 128 * 1024 * 1024 ||
                    !digest(client, "SHA-1").equals(args[10])) {
                    throw new IllegalArgumentException("Official client checksum mismatch");
                }

                Path copy = temporary.resolve("client.jar");
                Files.copy(client, copy);

                if (!digest(copy, "SHA-1").equals(args[10])) {
                    throw new IllegalArgumentException("Client changed during setup");
                }

                classpath.add(copy.toString());
            }

            try (ZipFile bundle = new ZipFile(bundleCopy.toFile())) {
                if (bundle.getEntry("META-INF/versions.list") == null) {
                    classpath.add(bundleCopy.toString());
                } else {
                    for (String kind : List.of("versions", "libraries")) {
                        String index;

                        try (var input = bundle.getInputStream(bundle.getEntry("META-INF/" + kind + ".list"))) {
                            index = new String(input.readAllBytes(), StandardCharsets.UTF_8);
                        }

                        for (String line : index.lines().toList()) {
                            String[] fields = line.split("\t");

                            if (fields.length != 3) {
                                throw new IllegalArgumentException("Invalid server bundle index.");
                            }

                            Path target = temporary.resolve("runtime-" + classpath.size() + ".jar");

                            try (var input = bundle.getInputStream(bundle.getEntry("META-INF/" + kind + "/" + fields[2]))) {
                                Files.copy(input, target);
                            }

                            if (!digest(target, "SHA-256").equals(fields[0])) {
                                throw new IllegalArgumentException("Server runtime dependency checksum mismatch.");
                            }

                            classpath.add(target.toString());
                        }
                    }
                }
            }

            String java = Path.of(System.getProperty("java.home"), "bin", "java").toString();

            if (!historical && Files.size(mappings) == 0) {
                try (ZipFile runtime = new ZipFile(classpath.get(0))) {
                    if (runtime.getEntry("net/minecraft/world/level/block/Block.class") == null) {
                        throw new IllegalArgumentException("This release has no official runtime mappings. Its obfuscated runtime is not supported by the geometry extractor; approximate terrain remains available.");
                    }
                }
            }

            String provenance = "{\"release\":\"" + release + "\",\"protocol\":" + protocol + ",\"server_sha1\":\"" + args[6] + "\",\"mappings_sha1\":\"" + args[7] +
                "\",\"metadata_sha1\":\"" + args[8] + "\",\"runtime_sha256\":\"" + digest(Path.of(classpath.get(0)), "SHA-256") + "\"" +
                (historical ? ",\"client_sha1\":\"" + args[10] + "\"" : "") + "}";

            Path provenancePath = temporary.resolve("provenance.json");
            Files.writeString(provenancePath, provenance);

            System.out.println("Generating Minecraft " + release + " geometry locally…");

            Path source = temporary.resolve("com/m1tmc/geometry/ExtractGeometry.java");
            Files.createDirectories(source.getParent());
            Files.copy(extractor, source);

            List<String> extraction = new ArrayList<>(List.of(
                java,
                "-Xmx512m",
                "-cp",
                String.join(File.pathSeparator, classpath),
                source.toString(),
                release,
                Integer.toString(protocol),
                mappings.toString(),
                provenancePath.toString(),
                temporary.resolve("WorldGeometry.json.gz").toString()
            ));

            if (historical) {
                Path request = temporary.resolve("request.json");
                run(List.of(validator.toString(), "describe", Integer.toString(protocol), release), temporary, request);

                if (Files.size(request) > 2 * 1024 * 1024) {
                    throw new IllegalArgumentException("Historical registry description exceeds the limit");
                }

                extraction.add(request.toString());
            }

            run(extraction, temporary, null);
            if (!staged) {
                run(List.of(validator.toString(), "import", temporary.toString()), temporary, null);
                System.out.println("Generation succeeded. Validated geometry is installed for this user. Restart running applications or refresh geometry in Pro.");
            }
        } catch (Exception error) {
            System.err.println(error.getMessage());
            exitCode = 1;
        } finally {
            if (!staged && temporary != null) {
                try (var files = Files.walk(temporary)) {
                    for (Path file : files.sorted(Comparator.reverseOrder()).toList()) {
                        Files.deleteIfExists(file);
                    }
                } catch (Exception error) {
                    System.err.println("Could not remove temporary setup files: " + temporary);
                }
            }
        }

        System.exit(exitCode);
    }

    private static Path geometryDirectory(Path validator) throws Exception {
        Process location = new ProcessBuilder(validator.toString(), "directory").redirectError(ProcessBuilder.Redirect.INHERIT).start();

        if (!location.waitFor(10, TimeUnit.SECONDS)) {
            location.destroyForcibly().waitFor();
            throw new IllegalStateException("Could not determine the per-user geometry directory.");
        }

        String output = new String(location.getInputStream().readNBytes(16384), StandardCharsets.UTF_8).strip();

        if (location.exitValue() != 0 || output.isEmpty()) {
            throw new IllegalStateException("No per-user geometry directory is available.");
        }

        Path root = Path.of(output);

        if (!root.isAbsolute()) {
            throw new IllegalStateException("Geometry requires an absolute per-user directory.");
        }

        return root;
    }

    private static String digest(Path file, String algorithm) throws Exception {
        MessageDigest digest = MessageDigest.getInstance(algorithm);

        try (var input = Files.newInputStream(file)) {
            byte[] buffer = new byte[65536];
            int count;

            while ((count = input.read(buffer)) != -1) {
                digest.update(buffer, 0, count);
            }
        }

        return HexFormat.of().formatHex(digest.digest());
    }

    private static void run(List<String> command, Path directory, Path output) throws Exception {
        var builder = new ProcessBuilder(command).directory(directory.toFile()).inheritIO();

        if (output != null) {
            builder.redirectOutput(output.toFile());
        }

        Process process = builder.start();

        if (!process.waitFor(120, TimeUnit.SECONDS)) {
            process.destroyForcibly().waitFor();
            throw new IllegalStateException("Geometry setup timed out; the previous geometry was kept.");
        }

        if (process.exitValue() != 0) {
            throw new IllegalStateException("Geometry setup failed; the previous geometry was kept.");
        }
    }
}
