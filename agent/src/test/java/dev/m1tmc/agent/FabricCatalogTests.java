// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

public final class FabricCatalogTests {
    static JsonObject releases() throws Exception {
        try (InputStream input = ClientMappingProvisioner.class.getResourceAsStream("/META-INF/m1tmc/LegacyGeometryMappings.json")) {
            if (input == null) {
                throw new AssertionError("Packaged selection mappings are unavailable");
            }
            return JsonParser.parseReader(new InputStreamReader(input, StandardCharsets.UTF_8))
                .getAsJsonObject().getAsJsonObject("releases");
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    public static void main(String[] arguments) throws Exception {
        int count = 0;
        Set<Integer> protocols = new HashSet<>();
        for (Map.Entry<String, JsonElement> entry : releases().entrySet()) {
            JsonObject release = entry.getValue().getAsJsonObject();
            int protocol = release.get("protocol").getAsInt();
            if (protocol < 477 || protocol > 765) {
                continue;
            }
            String name = entry.getKey();
            JsonObject fabric = release.getAsJsonObject("fabric_selection");
            require(fabric != null, "Missing exact Fabric configuration: " + name);
            require(release.get("client_targets").getAsBoolean(), "Fabric requires verified client target declarations: " + name);
            require(fabric.get("runtime_namespace").getAsString().equals("intermediary"), "Unexpected verified runtime namespace: " + name);
            JsonObject loader = fabric.getAsJsonObject("loader");
            JsonObject intermediary = fabric.getAsJsonObject("intermediary");
            String loaderVersion = loader.get("source_revision").getAsString();
            require(intermediary.get("source_revision").getAsString().equals(name), "Intermediary must belong to the exact Minecraft release: " + name);
            require(fabric.get("metadata_source").getAsString().equals("https://meta.fabricmc.net/v2/versions/loader/" + name + "/" + loaderVersion),
                "Compatibility metadata must identify the exact game and Loader pair: " + name);
            require(fabric.get("metadata_sha256").getAsString().matches("[a-f0-9]{64}"), "Missing metadata identity: " + name);
            for (JsonObject artifact : new JsonObject[] {loader, intermediary}) {
                require(artifact.get("source_sha1").getAsString().matches("[a-f0-9]{40}") &&
                    artifact.get("source_sha256").getAsString().matches("[a-f0-9]{64}"), "Missing Fabric artifact identity: " + name);
                require(artifact.get("source").getAsString().startsWith("https://maven.fabricmc.net/net/fabricmc/") &&
                    !artifact.get("attribution").getAsString().isEmpty() && !artifact.get("license_source").getAsString().isEmpty(),
                    "Fabric artifact provenance must retain its source and attribution: " + name);
            }
            ++count;
            protocols.add(protocol);
        }
        require(count == 29 && protocols.size() == 24, "Fabric coverage must include all 29 exact releases across 24 protocols");
        System.out.println("Exact Fabric selection configuration pins: 29 releases / 24 protocols. Artifact and gameplay acceptance require separate checks.");
    }
}
