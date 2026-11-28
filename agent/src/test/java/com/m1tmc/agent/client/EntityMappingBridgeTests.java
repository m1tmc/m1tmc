// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.artifact.ArtifactCache;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

public final class EntityMappingBridgeTests {
    private static final int LIMIT = 4096;

    public static void main(String[] arguments) throws Exception {
        Path root = Files.createTempDirectory("m1tmc-entity-bridge-");

        try {
            var definitions = ArtifactCache.json("""
                {
                  "1.8.8": {"protocol": 47, "note": "<fixture> é"},
                  "1.8.9": {
                    "protocol": 47,
                    "classes": {"entity": "a"},
                    "methods": {"bootstrap": ["a", "b", "()V"]},
                    "fields": {"width": ["a", "c"]}
                  }
                }
                """.getBytes(StandardCharsets.UTF_8));

            tinyJar(root, "1.8.9", """
                tiny\t2\t0\tofficial\tintermediary
                c\ta\tentity
                \tm\t()V\tb\tbootstrap
                \tf\tF\tc\twidth
                """);

            String target = """
                v1\tofficial\tintermediary
                METHOD\tx\t()V\ty\tbootstrap
                CLASS\tx\tentity
                FIELD\tx\tF\tz\twidth
                """;

            tinyJar(root, "1.8.8", target);

            String report = new String(EntityMappingBridge.generate(root, definitions, "1.8.8", "fixture", LIMIT), StandardCharsets.UTF_8);

            String expected = "{\"releases\": {\"1.8.8\": {\"protocol\": 47, \"note\": \"<fixture> \\u00e9\", " +
                "\"server_sha1\": \"fixture\", \"classes\": {\"entity\": \"x\"}, \"methods\": {\"bootstrap\": [\"x\", \"y\", \"()V\"]}, " +
                "\"fields\": {\"width\": [\"x\", \"z\"]}}}}";

            if (!expected.equals(report)) {
                throw new AssertionError("Tiny namespaces and pinned adapter serialization must resolve exactly: " + report);
            }

            tinyJar(root, "1.8.8", target + "METHOD\tx\t()V\tw\tbootstrap\n");

            try {
                EntityMappingBridge.generate(root, definitions, "1.8.8", "fixture", LIMIT);
                throw new AssertionError("An ambiguous required bridge member must be rejected");
            } catch (IOException expectedFailure) {
                if (!expectedFailure.getMessage().contains("ambiguous") || !expectedFailure.getMessage().contains("1.8.8")) {
                    throw expectedFailure;
                }
            }
        } finally {
            try (var paths = Files.walk(root)) {
                for (Path path : paths.sorted(Comparator.reverseOrder()).toList()) {
                    Files.deleteIfExists(path);
                }
            }
        }

        System.out.println("Tiny v1/v2 alignment, adapter serialization and ambiguous member rejection passed.");
    }

    private static void tinyJar(Path root, String release, String mapping) throws IOException {
        Path destination = Files.createDirectories(root.resolve(release)).resolve("intermediary.jar");

        try (var jar = new ZipOutputStream(Files.newOutputStream(destination))) {
            jar.putNextEntry(new ZipEntry("mappings/mappings.tiny"));
            jar.write(mapping.getBytes(StandardCharsets.UTF_8));
            jar.closeEntry();
        }
    }
}
