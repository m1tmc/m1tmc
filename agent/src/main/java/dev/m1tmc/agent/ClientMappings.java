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
    private static final Set<String> CAPTURE_TYPES = Set.of("net.minecraft.client.Minecraft", "net.minecraft.client.MouseHandler", "net.minecraft.client.Camera", "net.minecraft.client.renderer.GameRenderer", "net.minecraft.world.phys.Vec3", "com.mojang.blaze3d.platform.Window", "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl");
    private final Map<String, String> classes = new HashMap<>();
    private final Map<String, String> members = new HashMap<>();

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
                owner = CAPTURE_TYPES.contains(parts[0]) ? parts[0] : null;
                if (owner != null) {
                    mappings.classes.put(owner, parts[1].replace(":", ""));
                }
            } else if (owner != null) {
                String declaration = parts[0].replaceFirst("^(\\d+:\\d+:)+", "");
                String name = declaration.substring(declaration.indexOf(' ') + 1);
                mappings.members.put(owner + ":" + name, parts[1]);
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
