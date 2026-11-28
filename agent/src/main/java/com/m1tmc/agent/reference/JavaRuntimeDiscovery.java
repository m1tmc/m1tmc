// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.reference;

import java.io.File;
import java.io.IOException;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.stream.Stream;

final class JavaRuntimeDiscovery {
    private static final boolean WINDOWS = System.getProperty("os.name").startsWith("Windows");
    private static final boolean MAC = System.getProperty("os.name").startsWith("Mac");

    private JavaRuntimeDiscovery() {
    }

    static Path find(int required, Path installed, Path geometry, List<Path> launchers, String release) throws IOException {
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
                    try (Stream<Path> paths = Files.find(runtimes, 6, (path, attributes) -> attributes.isRegularFile() && path.getFileName().toString().equals("release"))) {
                        paths.limit(64).map(Path::getParent).forEach(candidates::add);
                    }
                }
            }
        }

        if (MAC) {
            List<Path> installations = Arrays.asList(
                Paths.get("/Library/Java/JavaVirtualMachines"),
                Paths.get(System.getProperty("user.home"), "Library/Java/JavaVirtualMachines")
            );

            for (Path directory : installations) {
                if (Files.isDirectory(directory)) {
                    try (Stream<Path> jdks = Files.list(directory)) {
                        jdks.limit(64).forEach(candidates::add);
                    }
                }
            }
        }

        if (!WINDOWS && !MAC && Files.isDirectory(Paths.get("/usr/lib/jvm"))) {
            try (DirectoryStream<Path> installedJdks = Files.newDirectoryStream(Paths.get("/usr/lib/jvm"))) {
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

    static Path environmentPath(String name, Path fallback) {
        String value = System.getenv(name);

        if (value == null || value.isEmpty()) {
            return fallback;
        }

        Path path = Paths.get(value);

        return path.isAbsolute() ? path : fallback;
    }
}
