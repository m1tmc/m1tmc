// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonPrimitive;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.StringReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Predicate;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

final class EntityMappingBridge {
    private static final String REGISTRY = "net.minecraft.core.Registry";
    private static final Pattern SOURCE_LINES = Pattern.compile("^(?:\\d+:\\d+:)+|:\\d+(?::\\d+)?$");

    private static final class Member {
        final String kind;
        final String descriptor;
        final String name;
        final String intermediary;

        Member(String kind, String descriptor, String name, String intermediary) {
            this.kind = kind;
            this.descriptor = descriptor;
            this.name = name;
            this.intermediary = intermediary;
        }

        boolean matches(String kind, String name, String descriptor) {
            return this.kind.equals(kind) && this.name.equals(name) && this.descriptor.equals(descriptor);
        }
    }

    private static final class MappingClass {
        final String name;
        final List<Member> members = new ArrayList<>();

        MappingClass(String name) {
            this.name = name;
        }

        Member unique(Predicate<Member> matches) {
            Member found = null;
            for (Member member : members) {
                if (matches.test(member)) {
                    if (found != null) {
                        return null;
                    }
                    found = member;
                }
            }
            return found;
        }
    }

    private static final class Resolved {
        final String owner;
        final Member member;

        Resolved(String owner, Member member) {
            this.owner = owner;
            this.member = member;
        }

        JsonArray declaration() {
            JsonArray result = new JsonArray();
            result.add(owner);
            result.add(member.name);
            if ("m".equals(member.kind)) {
                result.add(member.descriptor);
            }
            return result;
        }
    }

    private final Map<String, MappingClass> baseline;
    private final Map<String, MappingClass> target;
    private final Map<String, String> baselineIdentity = new LinkedHashMap<>();
    private final String release;

    private EntityMappingBridge(Path root, String release, String baselineRelease, JsonObject entry, int limit) throws IOException {
        this.release = release;
        Map<String, MappingClass> canonical = readTiny(root.resolve(baselineRelease).resolve("intermediary.jar"), limit);
        baseline = byOfficialName(canonical);
        canonical.forEach((identity, entryClass) -> baselineIdentity.put(entryClass.name, identity));
        Path folder = root.resolve(release);
        if (!entry.has("selection_bridge")) {
            target = readTiny(folder.resolve("intermediary.jar"), limit);
        } else {
            target = alignNamespaces(canonical, readTiny(folder.resolve("bridge.tiny"), limit),
                readTiny(folder.resolve("intermediary.tiny"), limit));
        }
    }

    static String baseline(JsonObject entry) {
        for (String key : Arrays.asList("official_selection_bridge", "selection_bridge")) {
            if (entry.has(key)) {
                return entry.get(key).getAsString();
            }
        }
        return entry.get("protocol").getAsInt() < 47 ? "1.7.10" : "1.8.9";
    }

    static byte[] generate(Path root, JsonObject definitions, String release, String serverHash, int limit) throws IOException {
        JsonObject entry = definitions.getAsJsonObject(release);
        String baselineRelease = baseline(entry);
        EntityMappingBridge bridge = new EntityMappingBridge(root, release, baselineRelease, entry, limit);
        String output;
        if (entry.has("official_selection_bridge")) {
            output = bridge.official(root.resolve(baselineRelease).resolve("client.txt"), limit);
        } else {
            output = bridge.adapter(root.resolve(release), definitions.getAsJsonObject(baselineRelease), entry, serverHash, limit);
        }
        return output.getBytes(StandardCharsets.UTF_8);
    }

    private static Map<String, MappingClass> readTiny(Path path, int limit) throws IOException {
        if (!path.getFileName().toString().endsWith(".jar")) {
            return parseTiny(new String(ClientMappingProvisioner.readFile(path, limit), StandardCharsets.UTF_8));
        }
        try (ZipFile jar = new ZipFile(path.toFile())) {
            ZipEntry entry = jar.getEntry("mappings/mappings.tiny");
            if (entry == null || entry.getSize() > limit) {
                throw new IOException("Intermediary JAR lacks bounded Tiny mappings: " + path.getFileName());
            }
            try (java.io.InputStream input = jar.getInputStream(entry)) {
                return parseTiny(new String(AgentRuntime.read(input, limit), StandardCharsets.UTF_8));
            }
        }
    }

    private static Map<String, MappingClass> parseTiny(String text) throws IOException {
        Map<String, MappingClass> classes = new LinkedHashMap<>();
        try (BufferedReader reader = new BufferedReader(new StringReader(text))) {
            String header = reader.readLine();
            boolean v1 = "v1\tofficial\tintermediary".equals(header);
            if (!v1 && !"tiny\t2\t0\tofficial\tintermediary".equals(header)) {
                throw new IOException("Unsupported Tiny intermediary mapping header");
            }
            if (v1) {
                // Tiny v1 members reference the runtime owner directly and can precede its class record.
                Map<String, MappingClass> owners = new LinkedHashMap<>();
                for (String line; (line = reader.readLine()) != null;) {
                    String[] fields = line.split("\t", -1);
                    if ("CLASS".equals(fields[0]) && fields.length == 3) {
                        putClass(classes, fields[2], owners.computeIfAbsent(fields[1], MappingClass::new));
                    } else if (("METHOD".equals(fields[0]) || "FIELD".equals(fields[0])) && fields.length == 5) {
                        owners.computeIfAbsent(fields[1], MappingClass::new).members.add(
                            new Member("METHOD".equals(fields[0]) ? "m" : "f", fields[2], fields[3], fields[4]));
                    }
                }
                if (owners.size() != classes.size()) {
                    throw new IOException("Tiny v1 intermediary classes and owners do not agree");
                }
            } else {
                MappingClass current = null;
                for (String line; (line = reader.readLine()) != null;) {
                    String[] fields = line.split("\t", -1);
                    if ("c".equals(fields[0]) && fields.length == 3) {
                        current = new MappingClass(fields[1]);
                        putClass(classes, fields[2], current);
                    } else if (fields.length == 5 && fields[0].isEmpty() && ("m".equals(fields[1]) || "f".equals(fields[1]))) {
                        if (current == null) {
                            throw new IOException("Tiny v2 member lacks its owning class");
                        }
                        current.members.add(new Member(fields[1], fields[2], fields[3], fields[4]));
                    }
                }
            }
        }
        if (classes.isEmpty()) {
            throw new IOException("Empty Tiny intermediary mappings");
        }
        return classes;
    }

    private static void putClass(Map<String, MappingClass> classes, String name, MappingClass value) throws IOException {
        if (classes.putIfAbsent(name, value) != null) {
            throw new IOException("Duplicate Tiny class identity: " + name);
        }
    }

    private static Map<String, MappingClass> byOfficialName(Map<String, MappingClass> classes) throws IOException {
        Map<String, MappingClass> result = new LinkedHashMap<>();
        for (MappingClass entry : classes.values()) {
            putClass(result, entry.name, entry);
        }
        return result;
    }

    private static Map<String, MappingClass> alignNamespaces(Map<String, MappingClass> canonical,
            Map<String, MappingClass> bridge, Map<String, MappingClass> target) throws IOException {
        Map<String, String> sharedNames = new LinkedHashMap<>();
        for (Map.Entry<String, MappingClass> entry : bridge.entrySet()) {
            if (sharedNames.putIfAbsent(entry.getValue().name, entry.getKey()) != null) {
                throw new IOException("Duplicate shared bridge owner: " + entry.getValue().name);
            }
        }
        Map<String, MappingClass> result = new LinkedHashMap<>();
        for (Map.Entry<String, MappingClass> entry : canonical.entrySet()) {
            MappingClass previous = entry.getValue();
            String sharedName = sharedNames.get(previous.name);
            MappingClass current = target.get(sharedName);
            if (current == null) {
                continue;
            }
            MappingClass aligned = new MappingClass(current.name);
            MappingClass shared = bridge.get(sharedName);
            for (Member member : previous.members) {
                Member sharedMember = shared.unique(value -> value.matches(member.kind, member.name, member.descriptor));
                if (sharedMember == null) {
                    continue;
                }
                for (Member value : current.members) {
                    if (value.kind.equals(member.kind) && value.intermediary.equals(sharedMember.intermediary)) {
                        aligned.members.add(new Member(value.kind, value.descriptor, value.name, member.intermediary));
                    }
                }
            }
            result.put(entry.getKey(), aligned);
        }
        return result;
    }

    private MappingClass targetOwner(String owner) {
        return target.get(baselineIdentity.get(owner));
    }

    private Resolved resolve(String owner, String kind, String name, String descriptor) {
        MappingClass source = baseline.get(owner);
        MappingClass destination = targetOwner(owner);
        if (source == null || destination == null) {
            return null;
        }
        Member match = source.unique(member -> member.kind.equals(kind) && member.name.equals(name) &&
            (descriptor == null || member.descriptor.equals(descriptor) ||
                (descriptor.endsWith(")") && member.descriptor.startsWith(descriptor))));
        if (match == null) {
            return null;
        }
        Member resolved = destination.unique(member -> member.kind.equals(kind) && member.intermediary.equals(match.intermediary));
        return resolved == null ? null : new Resolved(destination.name, resolved);
    }

    private Resolved required(String owner, String kind, String name, String descriptor) throws IOException {
        Resolved value = resolve(owner, kind, name, descriptor);
        if (value == null) {
            throw new IOException("Unresolved or ambiguous bridge member for " + release + ": " + owner + "/" + name);
        }
        return value;
    }

    private String adapter(Path folder, JsonObject previous, JsonObject entry, String serverHash, int limit) throws IOException {
        JsonObject adapter = entry.deepCopy();
        adapter.addProperty("server_sha1", serverHash);
        boolean flattened = previous.get("protocol").getAsInt() >= 393;
        if (flattened) {
            adapter.addProperty("flattened", true);
        }
        JsonObject classes = new JsonObject();
        for (Map.Entry<String, JsonElement> item : previous.getAsJsonObject("classes").entrySet()) {
            String alias = item.getKey();
            MappingClass owner = targetOwner(item.getValue().getAsString());
            if (owner != null && (flattened || "entity".equals(alias))) {
                classes.addProperty(alias, owner.name);
            }
        }
        adapter.add("classes", classes);
        JsonObject methods = new JsonObject();
        List<String> names = flattened ? Arrays.asList("bootstrap", "entity_create", "entity_id") :
            Arrays.asList("bootstrap", "entity_create", "entity_name");
        for (Map.Entry<String, JsonElement> item : previous.getAsJsonObject("methods").entrySet()) {
            JsonArray method = item.getValue().getAsJsonArray();
            String owner = method.get(0).getAsString();
            if (names.contains(item.getKey()) && (!flattened || targetOwner(owner) != null)) {
                methods.add(item.getKey(), required(owner, "m", method.get(1).getAsString(), method.get(2).getAsString()).declaration());
            }
        }
        adapter.add("methods", methods);
        JsonObject fields = new JsonObject();
        for (Map.Entry<String, JsonElement> item : previous.getAsJsonObject("fields").entrySet()) {
            if ("width".equals(item.getKey()) || "height".equals(item.getKey())) {
                JsonArray field = item.getValue().getAsJsonArray();
                fields.add(item.getKey(), required(field.get(0).getAsString(), "f", field.get(1).getAsString(), null).declaration());
            }
        }
        adapter.add("fields", fields);
        if (flattened) {
            JsonObject members = new JsonObject();
            adapter.add("members", members);
            if (classes.has(REGISTRY)) {
                registryMembers(previous, members);
            } else {
                ownedRegistry(folder, previous, fields, methods, limit);
            }
        }
        JsonObject releases = new JsonObject();
        releases.add(release, adapter);
        JsonObject output = new JsonObject();
        output.add("releases", releases);
        StringBuilder text = new StringBuilder();
        appendAdapterJson(output, text);
        return text.toString();
    }

    private void registryMembers(JsonObject previous, JsonObject members) throws IOException {
        Map<String, String> classes = new LinkedHashMap<>();
        for (Map.Entry<String, JsonElement> item : previous.getAsJsonObject("classes").entrySet()) {
            classes.put(item.getKey(), item.getValue().getAsString());
        }
        for (Map.Entry<String, JsonElement> item : previous.getAsJsonObject("members").entrySet()) {
            String key = item.getKey();
            if (!key.startsWith(REGISTRY + "/")) {
                continue;
            }
            int start = key.indexOf('(');
            String signature = null;
            if (start >= 0) {
                StringBuilder descriptor = new StringBuilder("(");
                String args = key.substring(start + 1, key.length() - 1);
                for (String arg : args.split(",")) {
                    if (!arg.isEmpty()) {
                        descriptor.append(ClientMappings.descriptorType(arg, classes));
                    }
                }
                signature = descriptor.append(')').toString();
            }
            members.addProperty(key, required(classes.get(REGISTRY), start < 0 ? "f" : "m", item.getValue().getAsString(), signature).member.name);
        }
    }

    private void ownedRegistry(Path folder, JsonObject previous, JsonObject fields, JsonObject methods, int limit) throws IOException {
        Map<String, MappingClass> raw = byOfficialName(readTiny(folder.resolve("intermediary.tiny"), limit));
        String entityOwner = previous.getAsJsonObject("methods").getAsJsonArray("entity_create").get(0).getAsString();
        MappingClass entityType = raw.get(targetOwner(entityOwner).name);
        MappingClass registry = raw.get(target.get("net/minecraft/class_1943").name);
        Member field = entityType.unique(member -> "f".equals(member.kind) && ("L" + registry.name + ";").equals(member.descriptor));
        Member key = entityType.unique(member -> "m".equals(member.kind) && member.descriptor.startsWith("(L" + entityType.name + ";)L"));
        Member index = registry.unique(member -> "m".equals(member.kind) && "(Ljava/lang/Object;)I".equals(member.descriptor));
        if (field == null || key == null || index == null) {
            throw new IOException("Unverified self-owned entity registry for " + release);
        }
        fields.add("entity_registry", new Resolved(entityType.name, field).declaration());
        methods.add("entity_key", new Resolved(entityType.name, key).declaration());
        methods.add("entity_id", new Resolved(registry.name, index).declaration());
    }

    private String official(Path file, int limit) throws IOException {
        Map<String, String> classes = new LinkedHashMap<>();
        Map<String, List<String[]>> declarations = new LinkedHashMap<>();
        String owner = null;
        String content = new String(ClientMappingProvisioner.readFile(file, limit), StandardCharsets.UTF_8);
        try (BufferedReader reader = new BufferedReader(new StringReader(content))) {
            for (String line; (line = reader.readLine()) != null;) {
                if (line.startsWith("#") || !line.contains(" -> ")) {
                    continue;
                }
                String[] parts = line.trim().split(" -> ", -1);
                if (parts.length != 2) {
                    throw new IOException("Invalid official baseline mapping declaration");
                }
                if (!line.startsWith(" ")) {
                    owner = parts[0];
                    if (!parts[1].endsWith(":") || classes.putIfAbsent(owner, parts[1].substring(0, parts[1].length() - 1)) != null) {
                        throw new IOException("Invalid or duplicate official baseline owner: " + owner);
                    }
                } else {
                    parts[0] = SOURCE_LINES.matcher(parts[0]).replaceAll("");
                    declarations.computeIfAbsent(owner, key -> new ArrayList<>()).add(parts);
                }
            }
        }
        StringBuilder output = new StringBuilder();
        for (Map.Entry<String, String> item : classes.entrySet()) {
            MappingClass destination = targetOwner(item.getValue());
            if (destination == null) {
                continue;
            }
            output.append(item.getKey()).append(" -> ").append(destination.name).append(":\n");
            List<String[]> entries = declarations.get(item.getKey());
            if (entries == null) {
                continue;
            }
            for (String[] entry : entries) {
                String kind = entry[0].indexOf('(') >= 0 ? "m" : "f";
                String descriptor = ClientMappings.declarationDescriptor(entry[0], classes);
                Resolved member = resolve(item.getValue(), kind, entry[1], descriptor);
                if (member != null) {
                    output.append("    ").append(entry[0]).append(" -> ").append(member.member.name).append('\n');
                }
            }
        }
        return output.toString();
    }

    // The historical adapter pin includes the spacing and ASCII escaping of the original JSON serialization.
    private static void appendAdapterJson(JsonElement value, StringBuilder output) {
        if (value.isJsonObject()) {
            output.append('{');
            boolean first = true;
            for (Map.Entry<String, JsonElement> item : value.getAsJsonObject().entrySet()) {
                if (!first) {
                    output.append(", ");
                }
                first = false;
                appendAdapterJson(new JsonPrimitive(item.getKey()), output);
                output.append(": ");
                appendAdapterJson(item.getValue(), output);
            }
            output.append('}');
        } else if (value.isJsonArray()) {
            output.append('[');
            boolean first = true;
            for (JsonElement item : value.getAsJsonArray()) {
                if (!first) {
                    output.append(", ");
                }
                first = false;
                appendAdapterJson(item, output);
            }
            output.append(']');
        } else {
            String literal = value.toString();
            for (int index = 0; index < literal.length(); ++index) {
                char character = literal.charAt(index);
                if (character >= 127) {
                    output.append(String.format("\\u%04x", (int)character));
                } else {
                    output.append(character);
                }
            }
        }
    }
}
