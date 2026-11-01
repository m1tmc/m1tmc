import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HexFormat;
import java.util.List;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipFile;

public class GeometrySetup {
    private static final String SERVER_SHA256 = "2349d9a8f0d4be2c40e7692890ef46a4b07015e7955b075460d02793be7fbbe7";

    private static String digest(Path file) throws Exception {
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        try (var input = Files.newInputStream(file)) {
            byte[] buffer = new byte[65536];
            int count;
            while ((count = input.read(buffer)) != -1) {
                digest.update(buffer, 0, count);
            }
        }
        return HexFormat.of().formatHex(digest.digest());
    }

    private static void run(List<String> command, Path directory) throws Exception {
        Process process = new ProcessBuilder(command).directory(directory.toFile()).inheritIO().start();
        if (!process.waitFor(120, TimeUnit.SECONDS)) {
            process.destroyForcibly().waitFor();
            throw new IllegalStateException("Geometry setup timed out; the previous geometry was kept.");
        }
        if (process.exitValue() != 0) {
            throw new IllegalStateException("Geometry setup failed; the previous geometry was kept.");
        }
    }

    public static void main(String[] args) {
        Path temporary = null;
        int exitCode = 0;
        try {
            if (args.length != 3) {
                throw new IllegalArgumentException("Usage: java GeometrySetup.java <official-1.21.8-server.jar> <m1tmc-geometry> <ExtractGeometry.java>. Requires Java 21+; client and modified JARs are unsupported.");
            }
            Path server = Path.of(args[0]).toAbsolutePath();
            Path validator = Path.of(args[1]).toAbsolutePath();
            Path extractor = Path.of(args[2]).toAbsolutePath();
            if (Runtime.version().feature() < 21 || !Files.isRegularFile(server) || Files.size(server) > 128 * 1024 * 1024 ||
                    !digest(server).equals(SERVER_SHA256)) {
                throw new IllegalArgumentException("Select the unmodified official Minecraft 1.21.8 server bundle and use Java 21+. No Minecraft files are downloaded.");
            }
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
            temporary = Files.createTempDirectory(root, "setup-");
            Path bundleCopy = temporary.resolve("server.jar");
            Files.copy(server, bundleCopy);
            if (!digest(bundleCopy).equals(SERVER_SHA256)) {
                throw new IllegalArgumentException("The server bundle changed during setup.");
            }
            List<String> classpath = new ArrayList<>();
            try (ZipFile bundle = new ZipFile(bundleCopy.toFile())) {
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
                        if (!digest(target).equals(fields[0])) {
                            throw new IllegalArgumentException("Server runtime dependency checksum mismatch.");
                        }
                        classpath.add(target.toString());
                    }
                }
            }
            String java = Path.of(System.getProperty("java.home"), "bin", "java").toString();
            System.out.println("Generating optional Minecraft 1.21.8 geometry locally…");
            run(List.of(java, "-Xmx512m", "-cp", String.join(File.pathSeparator, classpath), extractor.toString(), "1.21.8",
                temporary.resolve("WorldGeometry772.json.gz").toString()), temporary);
            run(List.of(validator.toString(), "import", temporary.toString()), temporary);
            System.out.println("Generation succeeded. Validated geometry is installed for this user. Restart running applications or refresh geometry in Pro.");
        } catch (Exception error) {
            System.err.println(error.getMessage());
            exitCode = 1;
        } finally {
            if (temporary != null) {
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
}
