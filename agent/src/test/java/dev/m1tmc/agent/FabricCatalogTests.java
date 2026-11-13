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
        int historicalCount = 0;
        int modernCount = 0;
        Set<Integer> historicalProtocols = new HashSet<>();
        Set<Integer> modernProtocols = new HashSet<>();
        for (Map.Entry<String, JsonElement> entry : releases().entrySet()) {
            JsonObject release = entry.getValue().getAsJsonObject();
            int protocol = release.get("protocol").getAsInt();
            if (protocol < 477 || protocol > 777) {
                continue;
            }
            String name = entry.getKey();
            JsonObject fabric = release.getAsJsonObject("fabric_selection");
            require(fabric != null, "Missing exact Fabric configuration: " + name);
            require(release.get("client_targets").getAsBoolean(), "Fabric requires verified client target declarations: " + name);
            boolean unobfuscated = protocol >= 775;
            String namespace = unobfuscated ? "official" : "intermediary";
            require(fabric.get("runtime_namespace").getAsString().equals(namespace), "Unexpected verified runtime namespace: " + name);
            JsonObject loader = fabric.getAsJsonObject("loader");
            JsonObject intermediary = fabric.getAsJsonObject("intermediary");
            String loaderVersion = loader.get("source_revision").getAsString();
            require(intermediary.get("source_revision").getAsString().equals(unobfuscated ? "0.0.0" : name),
                "Obfuscated clients require exact intermediary mappings; unobfuscated clients use the published empty placeholder: " + name);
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
            if (protocol <= 765) {
                ++historicalCount;
                historicalProtocols.add(protocol);
            } else {
                ++modernCount;
                modernProtocols.add(protocol);
            }
        }
        require(historicalCount == 29 && historicalProtocols.size() == 24, "Historical Fabric coverage must retain all 29 exact releases across 24 protocols");
        require(modernCount == 19 && modernProtocols.size() == 12, "Modern Fabric coverage must include all 19 exact releases across protocols 766–777");
        System.out.println("Exact Fabric selection configuration pins: 48 releases / 36 protocols. Artifact and gameplay acceptance require separate checks.");
    }
}
