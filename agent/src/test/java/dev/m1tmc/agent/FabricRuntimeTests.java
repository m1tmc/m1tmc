// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.util.Collection;
import java.util.List;
import java.util.Map;

public final class FabricRuntimeTests {
    public static final class Resolver {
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
        resolver.namespace = "named";
        require(new FabricRuntime(resolver, Resolver.class).namespace.equals("named"), "Fabric presence must not be treated as proof of an intermediary runtime.");
        resolver.namespace = "unrecognized";
        rejected(resolver, "Unknown runtime namespaces must fail safely.");
        resolver.namespace = "intermediary";
        resolver.namespaces = List.of("intermediary", "named");
        rejected(resolver, "Missing official mapping information must not fall back to guessed names.");
        System.out.println("Fabric namespace, member descriptor and unsupported-mapping tests passed.");
    }
}
