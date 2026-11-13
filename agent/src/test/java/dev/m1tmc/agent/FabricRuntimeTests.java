// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Collection;
import java.util.List;
import java.util.Map;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.description.modifier.Ownership;
import net.bytebuddy.description.modifier.Visibility;
import net.bytebuddy.implementation.FieldAccessor;
import net.bytebuddy.implementation.FixedValue;

public final class FabricRuntimeTests {
    public static class Resolver {
        String namespace = "intermediary";
        Collection<String> namespaces = List.of("official", "intermediary", "named");
        final Map<String, String> classes = Map.of("abc", "net.minecraft.class_fixture_mouse", "def", "net.minecraft.class_fixture_details");

        public String getCurrentRuntimeNamespace() { return namespace; }
        public Collection<String> getNamespaces() { return namespaces; }
        public String mapClassName(String source, String name) {
            require(source.equals("official"), "Resolution must start from Mojang's obfuscated namespace.");
            return classes.getOrDefault(name, name);
        }
        public String mapFieldName(String source, String owner, String name, String descriptor) {
            require(source.equals("official") && owner.equals("abc") && name.equals("b") && descriptor.equals("Ldef;"), "Field resolution must include its official owner and exact field descriptor.");
            return "field_fixture";
        }
        public String mapMethodName(String source, String owner, String name, String descriptor) {
            require(source.equals("official") && owner.equals("abc") && name.equals("a"), "Overloaded methods must resolve within the official owner.");
            return switch (descriptor) {
                case "(JIII)V" -> "method_fixture_press";
                case "(D)V" -> "method_fixture_turn";
                default -> throw new AssertionError("Unexpected method descriptor: " + descriptor);
            };
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    private static void rejected(Resolver resolver, String message) throws Exception {
        try {
            new FabricRuntime(resolver, Resolver.class);
            throw new AssertionError(message);
        } catch (UnsupportedOperationException expected) {
            require(!expected.getMessage().isBlank(), "Unavailable mappings must have a concise diagnostic.");
        }
    }

    private static void testRemappedProvisioning() throws Exception {
        Path root = Files.createTempDirectory("m1tmc-fabric-provisioning-");
        try {
            new ByteBuddy().subclass(Resolver.class).name("net.fabricmc.loader.api.MappingResolver")
                .make().saveIn(root.toFile());
            new ByteBuddy().subclass(Object.class).name("net.fabricmc.loader.api.FabricLoader")
                .defineField("INSTANCE", Object.class, Visibility.PUBLIC, Ownership.STATIC)
                .defineField("resolver", Object.class, Visibility.PUBLIC)
                .defineMethod("getInstance", Object.class, Visibility.PUBLIC, Ownership.STATIC)
                    .intercept(FieldAccessor.ofField("INSTANCE"))
                .defineMethod("getRawGameVersion", String.class, Visibility.PUBLIC).intercept(FixedValue.value("1.21.8"))
                .defineMethod("isModLoaded", boolean.class, Visibility.PUBLIC).withParameters(String.class).intercept(FixedValue.value(true))
                .defineMethod("getMappingResolver", Object.class, Visibility.PUBLIC).intercept(FieldAccessor.ofField("resolver"))
                .make().saveIn(root.toFile());
            Files.writeString(root.resolve("version.json"), "{\"id\":\"1.21.8\"}");
            ClientProvisioningTests.Fixture fixture = new ClientProvisioningTests.Fixture();
            JsonObject version = JsonParser.parseString(new String(fixture.artifacts.get(fixture.metadata), StandardCharsets.UTF_8)).getAsJsonObject();
            version.addProperty("id", "1.21.8");
            byte[] metadata = ClientProvisioningTests.bytes(version);
            JsonObject entry = ClientProvisioningTests.artifact(fixture.metadata, metadata);
            entry.addProperty("id", "1.21.8");
            JsonArray versions = new JsonArray();
            versions.add(entry);
            JsonObject manifest = new JsonObject();
            manifest.add("versions", versions);
            fixture.artifacts.put(ClientMappingProvisioner.MANIFEST, ClientProvisioningTests.bytes(manifest));
            fixture.artifacts.put(fixture.metadata, metadata);
            try (URLClassLoader loader = new URLClassLoader(new URL[] {root.toUri().toURL()}, FabricRuntimeTests.class.getClassLoader()) {
                    @Override
                    public URL getResource(String name) {
                        return name.equals("version.json") ? findResource(name) : super.getResource(name);
                    }
                }) {
                Class<?> fabric = loader.loadClass("net.fabricmc.loader.api.FabricLoader");
                Object instance = fabric.getConstructor().newInstance();
                fabric.getField("INSTANCE").set(null, instance);
                fabric.getField("resolver").set(instance, loader.loadClass("net.fabricmc.loader.api.MappingResolver").getConstructor().newInstance());
                ClientMappingProvisioner.Resolved resolved = new ClientMappingProvisioner(root.resolve("cache"), fixture::fetch).resolve(loader);
                require(resolved.release().equals("1.21.8") && !resolved.mappings().clientTargets(),
                    "Existing Fabric mappings must remain available without acquiring verified-vanilla target capabilities");
                try {
                    FabricRuntime.detect(loader, "1.21.7");
                    throw new AssertionError("A mismatched Fabric game identity must be rejected");
                } catch (UnsupportedOperationException expected) {
                    require(expected.getMessage().contains("identity"), "Fabric identity rejection must explain the release mismatch");
                }
            }
        } finally {
            try (var paths = Files.walk(root)) {
                for (Path path : paths.sorted(java.util.Comparator.reverseOrder()).toList()) {
                    Files.delete(path);
                }
            }
        }
    }

    public static void main(String[] arguments) throws Exception {
        ClientMappings mappings = ClientMappings.read("""
            net.minecraft.client.MouseHandler -> abc:
                net.minecraft.network.DisconnectionDetails minecraft -> b
                void onPress(long,int,int,int) -> a
                void turnPlayer(double) -> a
            net.minecraft.network.DisconnectionDetails -> def:
            """);
        require(mappings.descriptor("net.minecraft.client.MouseHandler", "onPress(long,int,int,int)").equals("(JIII)V"), "The mouse input descriptor must retain all primitive arguments and its return type.");
        require(mappings.descriptor("net.minecraft.client.MouseHandler", "minecraft").equals("Ldef;"), "Descriptors must also map referenced classes outside the capture owners.");
        Resolver resolver = new Resolver();
        FabricRuntime runtime = new FabricRuntime(resolver, Resolver.class);
        require(runtime.namespace.equals("intermediary") && runtime.type("abc").equals("net.minecraft.class_fixture_mouse"), "The active namespace must come from Fabric's runtime resolver.");
        require(runtime.member("abc", "a", "(JIII)V", true).equals("method_fixture_press") && runtime.member("abc", "a", "(D)V", true).equals("method_fixture_turn"), "Overloaded official methods must map independently by descriptor.");
        require(runtime.member("abc", "b", "Ldef;", false).equals("field_fixture"), "Fields must use Fabric's field resolver.");
        require(runtime.descriptor("([Ldef;J)Labc;").equals("([Lnet/minecraft/class_fixture_details;J)Lnet/minecraft/class_fixture_mouse;"), "Runtime descriptors must preserve arrays and primitives while remapping every referenced class.");
        mappings.enableClientTargets();
        require(!mappings.remap(runtime).clientTargets(), "Remapping must preserve the independent ray-only capability boundary");
        resolver.namespace = "named";
        require(new FabricRuntime(resolver, Resolver.class).namespace.equals("named"), "Fabric presence must not be treated as proof of an intermediary runtime.");
        resolver.namespace = "unrecognized";
        rejected(resolver, "Unknown runtime namespaces must fail safely.");
        resolver.namespace = "intermediary";
        resolver.namespaces = List.of("intermediary", "named");
        rejected(resolver, "Missing official mapping information must not fall back to guessed names.");
        testRemappedProvisioning();
        System.out.println("Fabric namespace, member descriptor and unsupported-mapping tests passed.");
    }
}
