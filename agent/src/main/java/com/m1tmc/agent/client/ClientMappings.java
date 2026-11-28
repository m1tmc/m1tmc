// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.m1tmc.agent.AgentRuntime;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.net.JarURLConnection;
import java.net.URL;
import java.security.CodeSource;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.FieldVisitor;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;
import net.bytebuddy.jar.asm.Type;

final class ClientMappings {
    private static final int CLASS_BYTES_LIMIT = 8 * 1024 * 1024;

    private static final List<String> CAPTURE_TYPES = Arrays.asList(
        "net.minecraft.client.Minecraft",
        "net.minecraft.client.MouseHandler",
        "net.minecraft.client.Camera",
        "net.minecraft.client.renderer.GameRenderer",
        "net.minecraft.world.phys.Vec3",
        "com.mojang.math.Vector3f",
        "com.mojang.blaze3d.platform.Window",
        "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl",
        "net.minecraft.client.multiplayer.ClientPacketListener",
        "net.minecraft.network.PacketListener",
        "net.minecraft.client.gui.Gui",
        "net.minecraft.client.input.MouseButtonInfo",
        "net.minecraft.world.entity.Entity",
        "net.minecraft.world.level.Level",
        "net.minecraft.world.level.dimension.DimensionType",
        "net.minecraft.resources.ResourceKey",
        "net.minecraft.world.phys.HitResult",
        "net.minecraft.world.phys.BlockHitResult",
        "net.minecraft.world.phys.EntityHitResult",
        "net.minecraft.core.Vec3i",
        "com.mojang.blaze3d.platform.InputConstants"
    );

    private final Map<String, String> classes = new HashMap<>();
    private final Map<String, String> members = new ConcurrentHashMap<>();
    private final Map<String, String> descriptors = new HashMap<>();

    private boolean legacy;
    private boolean clientTargets;
    private boolean preCamera;

    private ClassLoader fabricLoader;
    private FabricRuntime fabricRuntime;
    private ClientMappings official;

    static ClientMappings read(String content) {
        ClientMappings mappings = new ClientMappings();
        Map<String, String> declarations = new HashMap<>();
        String owner = null;

        for (String line : content.split("\\R")) {
            if (AgentRuntime.isBlank(line) || line.startsWith("#")) {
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
                declarations.put(key, declaration);
            }
        }

        for (Map.Entry<String, String> entry : declarations.entrySet()) {
            mappings.descriptors.put(entry.getKey(), declarationDescriptor(entry.getValue(), mappings.classes));
        }

        return mappings;
    }

    static ClientMappings legacy(JsonObject selection) {
        ClientMappings mappings = new ClientMappings();
        mappings.legacy = !selection.has("input") || !selection.get("input").getAsString().equals("glfw");
        mappings.clientTargets = selection.has("client_targets") && selection.get("client_targets").getAsBoolean();
        mappings.preCamera = selection.has("pre_camera") && selection.get("pre_camera").getAsBoolean();

        for (Map.Entry<String, JsonElement> entry : selection.getAsJsonObject("classes").entrySet()) {
            mappings.classes.put(entry.getKey(), entry.getValue().getAsString());
        }

        for (Map.Entry<String, JsonElement> entry : selection.getAsJsonObject("members").entrySet()) {
            JsonArray value = entry.getValue().getAsJsonArray();
            mappings.members.put(entry.getKey(), value.get(0).getAsString());
            mappings.descriptors.put(entry.getKey(), value.get(1).getAsString());
        }

        return mappings;
    }

    static ClientMappings named(ClassLoader loader) throws IOException {
        ClientMappings mappings = new ClientMappings();

        for (String owner : CAPTURE_TYPES) {
            try (InputStream input = loader.getResourceAsStream(owner.replace('.', '/') + ".class")) {
                if (input == null) {
                    continue;
                }

                byte[] bytes = AgentRuntime.read(input, CLASS_BYTES_LIMIT);
                ClassReader reader = new ClassReader(bytes);

                if (!reader.getClassName().replace('/', '.').equals(owner)) {
                    throw new IOException("Named client class identity differs from its resource");
                }

                mappings.classes.put(owner, owner);

                reader.accept(new ClassVisitor(Opcodes.ASM9) {
                    @Override
                    public FieldVisitor visitField(int access, String name, String descriptor, String signature, Object value) {
                        mappings.members.put(owner + ":" + name, name);
                        mappings.descriptors.put(owner + ":" + name, descriptor);

                        return null;
                    }

                    @Override
                    public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                        if (name.startsWith("<")) {
                            return null;
                        }

                        StringBuilder method = new StringBuilder(name).append('(');
                        Type[] arguments = Type.getArgumentTypes(descriptor);

                        for (int index = 0; index < arguments.length; ++index) {
                            if (index != 0) {
                                method.append(',');
                            }

                            method.append(arguments[index].getClassName());
                        }

                        String key = owner + ":" + method.append(')');
                        mappings.members.put(key, name);
                        mappings.descriptors.put(key, descriptor);

                        return null;
                    }
                }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
            }
        }

        return mappings;
    }

    ClientMappings remap(FabricRuntime runtime, ClassLoader loader) throws ReflectiveOperationException {
        ClientMappings mapped = new ClientMappings();
        mapped.legacy = legacy;
        mapped.preCamera = preCamera;
        mapped.fabricLoader = loader;
        mapped.fabricRuntime = runtime;
        mapped.official = this;

        for (Map.Entry<String, String> entry : classes.entrySet()) {
            mapped.classes.put(entry.getKey(), runtime.type(entry.getValue()));
        }

        for (Map.Entry<String, String> entry : members.entrySet()) {
            int separator = entry.getKey().indexOf(':');
            String owner = entry.getKey().substring(0, separator);
            String name = entry.getKey().substring(separator + 1);
            String descriptor = descriptor(owner, name);
            mapped.members.put(entry.getKey(), runtime.member(type(owner), entry.getValue(), descriptor, name.contains("(")));
            mapped.descriptors.put(entry.getKey(), runtime.descriptor(descriptor));
        }

        if (legacy || clientTargets) {
            try {
                if (legacy || preCamera) {
                    for (String owner : classes.keySet()) {
                        mapped.owner(loader, owner);
                    }
                }

                if (legacy) {
                    new LegacyAccess(loader, mapped);
                } else {
                    new ClientTargetAccess(loader, mapped);
                }

                mapped.clientTargets = true;
            } catch (Exception | LinkageError failure) {
                System.err.println("[m1tmc-agent] Fabric client-confirmed targets unavailable: " + failure);
            }
        }

        return mapped;
    }

    boolean legacy() {
        return legacy;
    }

    boolean clientTargets() {
        return clientTargets;
    }

    boolean preCamera() {
        return preCamera;
    }

    void enableClientTargets() {
        clientTargets = true;
    }

    boolean hasType(String owner) {
        return classes.containsKey(owner);
    }

    boolean hasMember(String owner, String name) {
        return members.containsKey(owner + ":" + name);
    }

    String firstMember(String owner, String... names) {
        for (String name : names) {
            if (hasMember(owner, name)) {
                return name;
            }
        }

        throw new IllegalArgumentException("Client mappings lack a supported " + owner + " member: " + String.join(", ", names));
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

        if (resolved == null) {
            throw new IllegalArgumentException("Client mappings lack descriptor for " + key);
        }

        return resolved;
    }

    int integerConstant(ClassLoader loader, String owner, String name) throws IOException {
        String mapped = member(owner, name);
        final Integer[] constant = new Integer[1];

        try (InputStream input = loader.getResourceAsStream(type(owner).replace('.', '/') + ".class")) {
            if (input == null) {
                throw new IOException("Missing client constants: " + owner);
            }

            new ClassReader(AgentRuntime.read(input, CLASS_BYTES_LIMIT)).accept(new ClassVisitor(Opcodes.ASM9) {
                @Override
                public FieldVisitor visitField(int access, String field, String descriptor, String signature, Object value) {
                    if (
                        field.equals(mapped) &&
                        descriptor.equals("I") &&
                        value instanceof Integer &&
                        (access & (Opcodes.ACC_STATIC | Opcodes.ACC_FINAL)) == (Opcodes.ACC_STATIC | Opcodes.ACC_FINAL)
                    ) {
                        constant[0] = (Integer)value;
                    }

                    return null;
                }
            }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        }

        if (constant[0] == null) {
            throw new IOException("Missing exact client integer constant: " + owner + "." + name);
        }

        return constant[0];
    }

    Field field(ClassLoader loader, String owner, String name) throws ReflectiveOperationException {
        Class<?> type = owner(loader, owner);
        Field field = type.getDeclaredField(member(owner, name));

        if (
            fabricLoader != null &&
            (!Type.getDescriptor(field.getType()).equals(descriptor(owner, name)) || Modifier.isStatic(field.getModifiers()))
        ) {
            throw new NoSuchFieldException("Incompatible transformed Fabric field: " + owner + "." + name);
        }

        field.setAccessible(true);

        return field;
    }

    Method method(ClassLoader loader, String owner, String name, Class<?>... arguments) throws ReflectiveOperationException {
        Class<?> type = owner(loader, owner);
        Method method;

        try {
            method = type.getDeclaredMethod(member(owner, name), arguments);
        } catch (NoSuchMethodException missing) {
            if (fabricRuntime == null) {
                throw missing;
            }

            String inherited = fabricRuntime.inheritedMember(type, official.member(owner, name), official.descriptor(owner, name));
            method = type.getDeclaredMethod(inherited, arguments);
        }

        if (
            fabricLoader != null &&
            (!Type.getMethodDescriptor(method).equals(descriptor(owner, name)) || Modifier.isStatic(method.getModifiers()))
        ) {
            throw new NoSuchMethodException("Incompatible transformed Fabric method: " + owner + "." + name);
        }

        if (fabricRuntime != null) {
            members.put(owner + ":" + name, method.getName());
        }

        method.setAccessible(true);

        return method;
    }

    void verifySources(ClassLoader loader) throws IOException {
        URL main = loader.getResource("net/minecraft/client/main/Main.class");

        if (main == null || !main.getProtocol().equals("jar")) {
            throw new IOException("Client classes have no verified JAR source");
        }

        URL jar = ((JarURLConnection)main.openConnection()).getJarFileURL();

        for (String owner : CAPTURE_TYPES) {
            if (!hasType(owner)) {
                continue;
            }

            URL resource = loader.getResource(type(owner).replace('.', '/') + ".class");

            if (
                resource == null ||
                !resource.getProtocol().equals("jar") ||
                !jar.equals(((JarURLConnection)resource.openConnection()).getJarFileURL())
            ) {
                throw new IOException("Mapped client classes do not belong to the verified official JAR: " + owner);
            }
        }
    }

    private Class<?> owner(ClassLoader loader, String owner) throws ReflectiveOperationException {
        Class<?> type = Class.forName(type(owner), false, loader);

        if (fabricLoader != null) {
            Class<?> main = Class.forName("net.minecraft.client.main.Main", false, fabricLoader);
            CodeSource source = main.getProtectionDomain().getCodeSource();

            if (
                loader != fabricLoader ||
                type.getClassLoader() != fabricLoader ||
                main.getClassLoader() != fabricLoader ||
                source == null ||
                !source.equals(type.getProtectionDomain().getCodeSource())
            ) {
                throw new IllegalArgumentException("Fabric transformed class has a different client owner: " + type.getName());
            }
        }

        return type;
    }

    static String declarationDescriptor(String declaration, Map<String, String> classes) {
        String result = declaration.substring(0, declaration.indexOf(' '));
        String name = declaration.substring(declaration.indexOf(' ') + 1);
        int start = name.indexOf('(');

        if (start < 0) {
            return descriptorType(result, classes);
        }

        StringBuilder descriptor = new StringBuilder("(");
        String arguments = name.substring(start + 1, name.indexOf(')'));

        if (!arguments.isEmpty()) {
            for (String argument : arguments.split(",")) {
                descriptor.append(descriptorType(argument, classes));
            }
        }

        return descriptor.append(')').append(descriptorType(result, classes)).toString();
    }

    static String descriptorType(String name, Map<String, String> classes) {
        if (name.endsWith("[]")) {
            return "[" + descriptorType(name.substring(0, name.length() - 2), classes);
        }

        switch (name) {
            case "void":
                return "V";
            case "boolean":
                return "Z";
            case "byte":
                return "B";
            case "char":
                return "C";
            case "short":
                return "S";
            case "int":
                return "I";
            case "long":
                return "J";
            case "float":
                return "F";
            case "double":
                return "D";
            default:
                return "L" + classes.getOrDefault(name, name).replace('.', '/') + ";";
        }
    }
}
