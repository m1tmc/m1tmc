// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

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
    public static void main(String[] arguments) throws Exception {
        int legacyCount = 0;
        int unavailableCount = 0;
        int incompatibleCount = 0;
        Set<Integer> legacyProtocols = new HashSet<>();
        Set<Integer> allLegacyProtocols = new HashSet<>();
        int historicalCount = 0;
        int modernCount = 0;
        Set<Integer> historicalProtocols = new HashSet<>();
        Set<Integer> modernProtocols = new HashSet<>();

        for (Map.Entry<String, JsonElement> entry : releases().entrySet()) {
            JsonObject release = entry.getValue().getAsJsonObject();
            int protocol = release.get("protocol").getAsInt();
            String name = entry.getKey();
            boolean legacy = protocol <= 404;

            if (legacy) {
                allLegacyProtocols.add(protocol);

                JsonObject unavailable = release.getAsJsonObject("legacy_fabric_selection_unavailable");

                if (unavailable != null) {
                    require(!release.has("legacy_fabric_selection"), "Unsupported Legacy Fabric releases must not also be enabled: " + name);
                    require(
                        !unavailable.get("reason").getAsString().isEmpty() &&
                        unavailable.get("metadata_sha256").getAsString().matches("[a-f0-9]{64}"),
                        "Unavailable Legacy Fabric configurations require exact published evidence: " + name
                    );

                    if (unavailable.get("metadata_status").getAsInt() == 400) {
                        require(
                            unavailable.get("catalog_source").getAsString().equals("https://meta.legacyfabric.net/v2/versions/game") &&
                            unavailable.get("catalog_sha256").getAsString().matches("[a-f0-9]{64}"),
                            "Missing Legacy catalog identity: " + name
                        );

                        ++unavailableCount;
                    } else {
                        require(
                            name.equals("1.7.9") &&
                            unavailable.get("metadata_status").getAsInt() == 200 &&
                            unavailable.get("reason").getAsString().contains("Unfixable conflicts") &&
                            unavailable.getAsJsonObject("loader").get("source_sha256").getAsString().matches("[a-f0-9]{64}") &&
                            unavailable.getAsJsonObject("intermediary").get("source_revision").getAsString().equals(name) &&
                            unavailable.getAsJsonObject("alternate_loader").get("source_revision").getAsString().equals("0.19.5") &&
                            unavailable.get("alternate_metadata_sha256").getAsString().matches("[a-f0-9]{64}"),
                            "Incompatible published Legacy configuration must retain the exact runtime failure and attempted artifacts: " + name
                        );

                        ++incompatibleCount;
                    }

                    continue;
                }
            } else if (protocol < 477 || protocol > 777) {
                continue;
            }

            JsonObject fabric = release.getAsJsonObject(legacy ? "legacy_fabric_selection" : "fabric_selection");
            require(fabric != null, "Missing exact Fabric configuration: " + name);
            require(legacy ? release.has("selection") : release.get("client_targets").getAsBoolean(), "Fabric requires verified client target declarations: " + name);

            boolean unobfuscated = protocol >= 775;
            String namespace = unobfuscated ? "official" : "intermediary";
            require(fabric.get("runtime_namespace").getAsString().equals(namespace), "Unexpected verified runtime namespace: " + name);

            JsonObject loader = fabric.getAsJsonObject("loader");
            JsonObject intermediary = fabric.getAsJsonObject("intermediary");
            String loaderVersion = loader.get("source_revision").getAsString();

            require(intermediary.get("source_revision").getAsString().equals(unobfuscated ? "0.0.0" : name), "Obfuscated clients require exact intermediary mappings; unobfuscated clients use the published empty placeholder: " + name);
            require(fabric.get("metadata_source").getAsString().equals((legacy ? "https://meta.legacyfabric.net" : "https://meta.fabricmc.net") + "/v2/versions/loader/" + name + "/" + loaderVersion), "Compatibility metadata must identify the exact game and Loader pair: " + name);
            require(fabric.get("metadata_sha256").getAsString().matches("[a-f0-9]{64}"), "Missing metadata identity: " + name);

            for (JsonObject artifact : new JsonObject[] {loader, intermediary}) {
                require(
                    artifact.get("source_sha1").getAsString().matches("[a-f0-9]{40}") &&
                    artifact.get("source_sha256").getAsString().matches("[a-f0-9]{64}"),
                    "Missing Fabric artifact identity: " + name
                );

                String source = legacy && artifact == intermediary ? "https://maven.legacyfabric.net/net/legacyfabric/" : "https://maven.fabricmc.net/net/fabricmc/";
                require(
                    artifact.get("source").getAsString().startsWith(source) &&
                    !artifact.get("attribution").getAsString().isEmpty() &&
                    !artifact.get("license_source").getAsString().isEmpty(),
                    "Fabric artifact provenance must retain its source and attribution: " + name
                );
            }

            if (legacy) {
                require(
                    fabric.get("profile_source").getAsString().equals(fabric.get("metadata_source").getAsString() + "/profile/json") &&
                    fabric.get("profile_sha256").getAsString().matches("[a-f0-9]{64}"),
                    "Legacy dependency profiles require exact provenance: " + name
                );

                ++legacyCount;
                legacyProtocols.add(protocol);
            } else if (protocol <= 765) {
                ++historicalCount;
                historicalProtocols.add(protocol);
            } else {
                ++modernCount;
                modernProtocols.add(protocol);
            }
        }

        require(
            legacyCount == 23 &&
            legacyProtocols.size() == 8 &&
            unavailableCount == 12 &&
            incompatibleCount == 1 &&
            allLegacyProtocols.size() == 16,
            "Legacy Fabric must classify all 36 releases across 16 protocols, with 23 verified configurations across eight protocols"
        );
        require(historicalCount == 29 && historicalProtocols.size() == 24, "Historical Fabric coverage must retain all 29 exact releases across 24 protocols");
        require(modernCount == 19 && modernProtocols.size() == 12, "Modern Fabric coverage must include all 19 exact releases across protocols 766–777");

        System.out.println("Exact Fabric configuration pins: 48 Official and 23 Legacy releases; 12 Legacy releases lack published configurations and 1.7.9 has conflicting published mappings. Artifact and gameplay acceptance require separate checks.");
    }

    static JsonObject releases() throws Exception {
        try (InputStream input = ClientMappingProvisioner.class.getResourceAsStream("/META-INF/m1tmc/LegacyGeometryMappings.json")) {
            if (input == null) {
                throw new AssertionError("Packaged selection mappings are unavailable");
            }

            return new JsonParser().parse(new InputStreamReader(input, StandardCharsets.UTF_8))
                .getAsJsonObject().getAsJsonObject("releases");
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }
}
