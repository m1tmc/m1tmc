// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Collection;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.Map;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.description.modifier.Ownership;
import net.bytebuddy.description.modifier.Visibility;
import net.bytebuddy.implementation.FieldAccessor;
import net.bytebuddy.implementation.FixedValue;

public final class FabricRuntimeTests {
    public static void main(String[] arguments) throws Exception {
        testDeclarationDescriptors();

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

        ClientMappings remapped = mappings.remap(runtime, FabricRuntimeTests.class.getClassLoader());

        require(remapped.hasType("net.minecraft.network.DisconnectionDetails"), "Remapping must preserve descriptor-only class declarations");
        require(remapped.descriptor("net.minecraft.client.MouseHandler", "minecraft").equals("Lnet/minecraft/class_fixture_details;"), "Remapped field descriptors must agree with remapped auxiliary classes");

        mappings.enableClientTargets();
        require(!mappings.remap(runtime, FabricRuntimeTests.class.getClassLoader()).clientTargets(), "Incomplete target accessors must not acquire client-confirmed capability merely from namespace remapping");

        resolver.namespace = "named";
        require(new FabricRuntime(resolver, Resolver.class).namespace.equals("named"), "Fabric presence must not be treated as proof of an intermediary runtime.");

        resolver.namespace = "unrecognized";
        rejected(resolver, "Unknown runtime namespaces must fail safely.");

        resolver.namespace = "intermediary";
        resolver.namespaces = List.of("intermediary", "named");
        rejected(resolver, "Missing official mapping information must not fall back to guessed names.");

        IdentityResolver official = new IdentityResolver();

        for (Collection<String> empty : List.of(List.<String>of(), Collections.<String>singletonList(null))) {
            official.namespaces = empty;
            FabricRuntime identity = new FabricRuntime(official, Resolver.class);
            require(
                identity.namespace.equals("official") &&
                identity.type("net.minecraft.client.MouseHandler").equals("net.minecraft.client.MouseHandler") &&
                identity.descriptor("([Lnet/minecraft/world/phys/Vec3;)V").equals("([Lnet/minecraft/world/phys/Vec3;)V"),
                "An official runtime must retain verified names without requiring a mapping namespace or intermediary classes"
            );
        }

        official.namespace = "intermediary";
        rejected(official, "An empty mapping tree must not enable an intermediary runtime");

        official.namespace = "named";
        rejected(official, "An empty mapping tree must not enable an unverified named runtime");

        testRemappedProvisioning(false);
        testRemappedProvisioning(true);

        FabricTargetTests.verify();

        System.out.println("Fabric namespace, member descriptor and unsupported-mapping tests passed.");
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

    private static void testRemappedProvisioning(boolean historicalNamespace) throws Exception {
        Path root = Files.createTempDirectory("m1tmc-fabric-provisioning-");

        try {
            new ByteBuddy().subclass(IdentityResolver.class).name("net.fabricmc.loader.api.MappingResolver")
                .make().saveIn(root.toFile());

            new ByteBuddy().subclass(Object.class).name("net.fabricmc.loader.api.FabricLoader")
                .defineField("INSTANCE", Object.class, Visibility.PUBLIC, Ownership.STATIC)
                .defineField("resolver", Object.class, Visibility.PUBLIC)
                .defineField("release", String.class, Visibility.PUBLIC)
                .defineMethod("getInstance", Object.class, Visibility.PUBLIC, Ownership.STATIC)
                    .intercept(FieldAccessor.ofField("INSTANCE"))
                .defineMethod("getRawGameVersion", String.class, Visibility.PUBLIC).intercept(FieldAccessor.ofField("release"))
                .defineMethod("getEnvironmentType", String.class, Visibility.PUBLIC).intercept(FixedValue.value("CLIENT"))
                .defineMethod("isModLoaded", boolean.class, Visibility.PUBLIC).withParameters(String.class).intercept(FixedValue.value(true))
                .defineMethod("getMappingResolver", Object.class, Visibility.PUBLIC).intercept(FieldAccessor.ofField("resolver"))
                .make().saveIn(root.toFile());

            new ByteBuddy().subclass(Object.class).name("net.fabricmc.loader.impl.launch.MappingConfiguration")
                .defineField("version", String.class, Visibility.PUBLIC)
                .defineMethod("getGameId", String.class, Visibility.PUBLIC).intercept(FixedValue.value("minecraft"))
                .defineMethod("getGameVersion", String.class, Visibility.PUBLIC).intercept(FieldAccessor.ofField("version"))
                .defineMethod(historicalNamespace ? "getTargetNamespace" : "getRuntimeNamespace", String.class, Visibility.PUBLIC).intercept(FixedValue.value("official"))
                .make().saveIn(root.toFile());

            new ByteBuddy().subclass(Object.class).name("net.fabricmc.loader.impl.launch.FabricLauncher")
                .defineField("target", ClassLoader.class, Visibility.PUBLIC)
                .defineField("configuration", Object.class, Visibility.PUBLIC)
                .defineMethod("getTargetClassLoader", ClassLoader.class, Visibility.PUBLIC).intercept(FieldAccessor.ofField("target"))
                .defineMethod("getMappingConfiguration", Object.class, Visibility.PUBLIC).intercept(FieldAccessor.ofField("configuration"))
                .make().saveIn(root.toFile());

            new ByteBuddy().subclass(Object.class).name("net.fabricmc.loader.impl.launch.FabricLauncherBase")
                .defineField("launcher", Object.class, Visibility.PUBLIC, Ownership.STATIC)
                .defineMethod("getLauncher", Object.class, Visibility.PUBLIC, Ownership.STATIC).intercept(FieldAccessor.ofField("launcher"))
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
                fabric.getField("release").set(instance, "1.21.8");
                fabric.getField("resolver").set(instance, loader.loadClass("net.fabricmc.loader.api.MappingResolver").getConstructor().newInstance());

                Class<?> configurationType = loader.loadClass("net.fabricmc.loader.impl.launch.MappingConfiguration");
                Object configuration = configurationType.getConstructor().newInstance();

                Class<?> launcherType = loader.loadClass("net.fabricmc.loader.impl.launch.FabricLauncher");
                Object launcher = launcherType.getConstructor().newInstance();
                launcherType.getField("target").set(launcher, loader);
                launcherType.getField("configuration").set(launcher, configuration);
                loader.loadClass("net.fabricmc.loader.impl.launch.FabricLauncherBase").getField("launcher").set(null, launcher);

                ClientMappingProvisioner.Resolved resolved = new ClientMappingProvisioner(root.resolve("cache"), fixture::fetch).resolve(loader);

                require(resolved.release().equals("1.21.8") && !resolved.mappings().clientTargets(), "Unresolved transformed targets must leave the existing Fabric ray mappings available");

                configurationType.getField("version").set(configuration, "1.21.7");

                try {
                    FabricRuntime.detect(loader, "1.21.8");
                    throw new AssertionError("Mappings for a different release must be rejected");
                } catch (UnsupportedOperationException expected) {
                    require(expected.getMessage().contains("source identity"), "Mapping provenance mismatch must explain the source identity");
                }

                configurationType.getField("version").set(configuration, null);

                launcherType.getField("target").set(launcher, loader.getParent());

                try {
                    FabricRuntime.detect(loader, "1.21.8");
                    throw new AssertionError("A parent resource loader must not stand in for the transforming loader");
                } catch (UnsupportedOperationException expected) {
                    require(expected.getMessage().contains("Fabric class loader that transforms client classes"), "Discovery must diagnose incorrect transformed class ownership");
                }
                launcherType.getField("target").set(launcher, loader);

                Files.writeString(root.resolve("version.json"), "{\"id\":\"1.21.8 / 0123456789abcdef0123456789abcdef\"}");

                require(ClientMappingProvisioner.detectRelease(loader).equals("1.21.8"), "Fabric must resolve historical build hashes through its exact game identity, without hashing the remapped JAR as vanilla");

                Files.delete(root.resolve("version.json"));

                ClientMappingProvisioner.Resolved withoutVersion = new ClientMappingProvisioner(root.resolve("no-version-cache"), fixture::fetch).resolve(loader);

                require(withoutVersion.release().equals("1.21.8") && !withoutVersion.mappings().clientTargets(), "Missing version.json must use Fabric's raw identity while retaining runtime accessor verification");

                fabric.getField("release").set(instance, "1.9");

                try {
                    new ClientMappingProvisioner(root.resolve("unpublished-cache"), (uri, limit) -> {
                        throw new AssertionError("An unpublished Legacy Fabric configuration must fail before network acquisition");
                    }).resolve(loader);
                    throw new AssertionError("An exact release without a published Legacy Fabric configuration must remain unsupported");
                } catch (UnsupportedOperationException expected) {
                    require(expected.getMessage().contains("No compatible Loader/intermediary configuration"), "Unsupported Legacy Fabric releases must report the published configuration gap");
                }
                fabric.getField("release").set(instance, "1.21.8");

                try {
                    FabricRuntime.detect(loader, "1.21.7");
                    throw new AssertionError("A mismatched Fabric game identity must be rejected");
                } catch (UnsupportedOperationException expected) {
                    require(expected.getMessage().contains("identity"), "Fabric identity rejection must explain the release mismatch");
                }
            }
        } finally {
            try (var paths = Files.walk(root)) {
                for (Path path : paths.sorted(Comparator.reverseOrder()).toList()) {
                    Files.delete(path);
                }
            }
        }
    }

    private static void testDeclarationDescriptors() throws Exception {
        ClientMappings mappings = ClientMappings.read("""
            net.minecraft.client.MouseHandler -> abc:
                net.minecraft.world.phys.Vec3[][] positions -> b
                12:14:void onPress(boolean,byte,char,short,int,long,float,double) -> a
                15:16:net.minecraft.world.phys.Vec3[] onPress(int[][],java.lang.String[]) -> a
                void turnPlayer() -> c
            net.minecraft.world.phys.Vec3 -> def:
            """);

        Map<String, String> expected = Map.of(
            "positions", "[[Ldef;",
            "onPress(boolean,byte,char,short,int,long,float,double)", "(ZBCSIJFD)V",
            "onPress(int[][],java.lang.String[])", "([[I[Ljava/lang/String;)[Ldef;",
            "turnPlayer()", "()V"
        );

        ClientMappings remapped = mappings.remap(new FabricRuntime(new IdentityResolver(), Resolver.class),
            FabricRuntimeTests.class.getClassLoader());

        for (ClientMappings resolved : List.of(mappings, remapped)) {
            for (Map.Entry<String, String> entry : expected.entrySet()) {
                require(resolved.descriptor(ClientHooks.MOUSE, entry.getKey()).equals(entry.getValue()), "Descriptors must preserve overloads, arrays, primitives and classes declared after their use: " + entry.getKey());
            }

            try {
                resolved.descriptor(ClientHooks.MOUSE, "missing()");
                throw new AssertionError("Missing descriptors must not be inferred from a member name");
            } catch (IllegalArgumentException expectedFailure) {
                require(expectedFailure.getMessage().contains("missing()"), "Missing descriptor diagnostics must identify the member");
            }
        }
    }

    public static class Resolver {
        String namespace = "intermediary";
        Collection<String> namespaces = List.of("official", "intermediary", "named");
        final Map<String, String> classes = Map.of("abc", "net.minecraft.class_fixture_mouse", "def", "net.minecraft.class_fixture_details");

        public String getCurrentRuntimeNamespace() {
            return namespace;
        }

        public Collection<String> getNamespaces() {
            return namespaces;
        }

        public String mapClassName(String source, String name) {
            require(source.equals("official"), "Resolution must start from Mojang's obfuscated namespace.");

            return classes.getOrDefault(name, name);
        }

        public String unmapClassName(String source, String name) {
            for (Map.Entry<String, String> entry : classes.entrySet()) {
                if (entry.getValue().equals(name)) {
                    return entry.getKey();
                }
            }

            return name;
        }

        public String mapFieldName(String source, String owner, String name, String descriptor) {
            require(
                source.equals("official") &&
                owner.equals("abc") &&
                name.equals("b") &&
                descriptor.equals("Ldef;"),
                "Field resolution must include its official owner and exact field descriptor."
            );
            return "field_fixture";
        }

        public String mapMethodName(String source, String owner, String name, String descriptor) {
            require(
                source.equals("official") &&
                owner.equals("abc") &&
                name.equals("a"),
                "Overloaded methods must resolve within the official owner."
            );

            return switch (descriptor) {
                case "(JIII)V" -> "method_fixture_press";
                case "(D)V" -> "method_fixture_turn";
                default -> throw new AssertionError("Unexpected method descriptor: " + descriptor);
            };
        }
    }

    public static class IdentityResolver extends Resolver {
        public IdentityResolver() {
            namespace = "official";
        }

        @Override
        public String mapClassName(String source, String name) {
            return name;
        }

        @Override
        public String mapFieldName(String source, String owner, String name, String descriptor) {
            return name;
        }

        @Override
        public String mapMethodName(String source, String owner, String name, String descriptor) {
            return name;
        }
    }
}
