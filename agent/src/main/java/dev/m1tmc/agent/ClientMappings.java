// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;

final class ClientMappings {
    private static final Set<String> CAPTURE_TYPES = Set.of("net.minecraft.client.Minecraft", "net.minecraft.client.MouseHandler", "net.minecraft.client.Camera", "net.minecraft.client.renderer.GameRenderer", "net.minecraft.world.phys.Vec3", "com.mojang.blaze3d.platform.Window", "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl", "net.minecraft.network.PacketListener");
    private final Map<String, String> classes = new HashMap<>();
    private final Map<String, String> members = new HashMap<>();
    private final Map<String, String> declarations = new HashMap<>();
    private final Map<String, String> descriptors = new HashMap<>();

    static ClientMappings read(Path path) throws IOException {
        return read(Files.readString(path));
    }

    static ClientMappings read(String content) {
        ClientMappings mappings = new ClientMappings();
        String owner = null;
        for (String line : content.split("\\R")) {
            if (line.isBlank() || line.startsWith("#")) {
                continue;
            }
            if (line.startsWith(" ") && owner == null) {
                continue;
            }
            String[] parts = line.trim().split(" -> ");
            if (parts.length != 2) {
                continue;
            }
            if (!line.startsWith(" ")) {
                owner = parts[0];
                mappings.classes.put(owner, parts[1].replace(":", ""));
            } else if (CAPTURE_TYPES.contains(owner)) {
                String declaration = parts[0].replaceFirst("^(\\d+:\\d+:)+", "");
                String name = declaration.substring(declaration.indexOf(' ') + 1);
                String key = owner + ":" + name;
                mappings.members.put(key, parts[1]);
                mappings.declarations.put(key, declaration);
            }
        }
        return mappings;
    }

    String type(String name) {
        String mapped = classes.get(name);
        if (mapped == null) {
            throw new IllegalArgumentException("Client mappings lack " + name);
        }
        return mapped;
    }

    String member(String owner, String name) {
        String mapped = members.get(owner + ":" + name);
        if (mapped == null) {
            throw new IllegalArgumentException("Client mappings lack " + owner + "." + name);
        }
        return mapped;
    }

    String descriptor(String owner, String name) {
        String key = owner + ":" + name;
        String resolved = descriptors.get(key);
        if (resolved != null) {
            return resolved;
        }
        String declaration = declarations.get(key);
        if (declaration == null) {
            throw new IllegalArgumentException("Client mappings lack descriptor for " + key);
        }
        String result = declaration.substring(0, declaration.indexOf(' '));
        int start = name.indexOf('(');
        if (start < 0) {
            return descriptorType(result);
        }
        StringBuilder descriptor = new StringBuilder("(");
        String arguments = name.substring(start + 1, name.indexOf(')'));
        if (!arguments.isEmpty()) {
            for (String argument : arguments.split(",")) {
                descriptor.append(descriptorType(argument));
            }
        }
        return descriptor.append(')').append(descriptorType(result)).toString();
    }

    private String descriptorType(String name) {
        if (name.endsWith("[]")) {
            return "[" + descriptorType(name.substring(0, name.length() - 2));
        }
        return switch (name) {
            case "void" -> "V";
            case "boolean" -> "Z";
            case "byte" -> "B";
            case "char" -> "C";
            case "short" -> "S";
            case "int" -> "I";
            case "long" -> "J";
            case "float" -> "F";
            case "double" -> "D";
            default -> "L" + classes.getOrDefault(name, name).replace('.', '/') + ";";
        };
    }

    ClientMappings remap(FabricRuntime runtime) throws ReflectiveOperationException {
        ClientMappings mapped = new ClientMappings();
        for (String owner : CAPTURE_TYPES) {
            mapped.classes.put(owner, runtime.type(type(owner)));
            for (var entry : members.entrySet()) {
                String prefix = owner + ":";
                if (!entry.getKey().startsWith(prefix)) {
                    continue;
                }
                String name = entry.getKey().substring(prefix.length());
                String descriptor = descriptor(owner, name);
                mapped.members.put(entry.getKey(), runtime.member(type(owner), entry.getValue(), descriptor, name.contains("(")));
                mapped.descriptors.put(entry.getKey(), runtime.descriptor(descriptor));
            }
        }
        return mapped;
    }

    Field field(ClassLoader loader, String owner, String name) throws ReflectiveOperationException {
        Class<?> type = Class.forName(type(owner), false, loader);
        Field field = type.getDeclaredField(member(owner, name));
        field.setAccessible(true);
        return field;
    }

    Method method(ClassLoader loader, String owner, String name, Class<?>... arguments) throws ReflectiveOperationException {
        Class<?> type = Class.forName(type(owner), false, loader);
        Method method = type.getDeclaredMethod(member(owner, name), arguments);
        method.setAccessible(true);
        return method;
    }
}
