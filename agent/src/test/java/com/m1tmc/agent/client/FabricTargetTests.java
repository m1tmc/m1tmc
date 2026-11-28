// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonObject;
import java.io.IOException;
import java.io.InputStream;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.CodeSource;
import java.security.cert.Certificate;
import java.util.Arrays;
import java.util.Comparator;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.ClassWriter;
import net.bytebuddy.jar.asm.FieldVisitor;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;

final class FabricTargetTests {
    static void verify() throws Exception {
        Path root = Files.createTempDirectory("m1tmc-fabric-targets-");

        try {
            new ByteBuddy().subclass(Object.class).name("net.minecraft.client.main.Main").make().saveIn(root.toFile());

            Class<?>[] fixtures = {
                Kind.class,
                Vec.class,
                Pos.class,
                Key.class,
                World.class,
                Identified.class,
                Entity.class,
                Hit.class,
                Client.class
            };

            for (Class<?> fixture : fixtures) {
                String resource = fixture.getName().replace('.', '/') + ".class";
                Path target = root.resolve(resource);

                Files.createDirectories(target.getParent());
                try (InputStream input = fixture.getResourceAsStream("/" + resource)) {
                    Files.copy(input, target);
                }
            }

            Resolver resolver = new Resolver();
            FabricRuntime runtime = new FabricRuntime(resolver, FabricRuntimeTests.Resolver.class);

            for (String namespace : new String[] {"official", "intermediary", "named"}) {
                resolver.namespace = namespace;
                try (URLClassLoader loader = loader(root, null)) {
                    ClientMappings mapped = mappings().remap(new FabricRuntime(resolver, FabricRuntimeTests.Resolver.class), loader);

                    require(mapped.clientTargets(), "Complete accessors and inherited mapping evidence must enable targets in " + namespace);
                    require(mapped.member("net.minecraft.world.entity.Entity", "getId()").equals("id"), "The verified inherited name must remain available to other mapping consumers");

                    verifyTargets(loader, mapped);
                }
            }

            for (String change : new String[] {"missing", "return", "field"}) {
                try (URLClassLoader loader = loader(root, change)) {
                    require(!mappings().remap(runtime, loader).clientTargets(), "Transformed target layouts must be checked rather than trusting original resource bytes: " + change);
                }
            }

            try (URLClassLoader loader = new URLClassLoader(new URL[] {root.toUri().toURL()}, FabricTargetTests.class.getClassLoader())) {
                require(!mappings().remap(runtime, loader).clientTargets(), "Parent-owned classes must not acquire the transforming loader's target capability");
            }

            JsonObject selection = new JsonObject();
            selection.addProperty("pre_camera", true);

            JsonObject classes = new JsonObject();
            classes.addProperty("legacy.Renderer", Client.class.getName());
            selection.add("classes", classes);
            selection.add("members", new JsonObject());

            ClientMappings historical = ClientMappings.legacy(selection).remap(runtime, FabricTargetTests.class.getClassLoader());

            require(
                historical.legacy() &&
                historical.preCamera() &&
                historical.hasType("legacy.Renderer"),
                "Historical layout metadata and owners outside CAPTURE_TYPES must survive remapping"
            );
        } finally {
            try (var paths = Files.walk(root)) {
                for (Path path : paths.sorted(Comparator.reverseOrder()).toList()) {
                    Files.delete(path);
                }
            }
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    private static ClientMappings mappings() {
        String prefix = FabricTargetTests.class.getName() + "$";
        ClientMappings mappings = ClientMappings.read(("""
            net.minecraft.client.Minecraft -> %1$sClient:
                %1$sHit hitResult -> hit
            net.minecraft.world.entity.Entity -> %1$sEntity:
                %1$sWorld level -> world
                int getId() -> obfuscatedId
            net.minecraft.world.level.Level -> %1$sWorld:
                %1$sEntity getEntity(int) -> entity
                %1$sKey dimension() -> dimension
            net.minecraft.resources.ResourceKey -> %1$sKey:
                java.lang.String location() -> location
            net.minecraft.world.phys.HitResult -> %1$sHit:
                %1$sKind getType() -> type
                %1$sVec getLocation() -> location
            net.minecraft.world.phys.BlockHitResult -> %1$sHit:
                %1$sPos getBlockPos() -> position
            net.minecraft.world.phys.EntityHitResult -> %1$sHit:
                %1$sEntity getEntity() -> entity
            net.minecraft.core.Vec3i -> %1$sPos:
                int getX() -> x
                int getY() -> y
                int getZ() -> z
            net.minecraft.world.phys.Vec3 -> %1$sVec:
                double x -> x
                double y -> y
                double z -> z
            """).formatted(prefix));

        mappings.enableClientTargets();

        return mappings;
    }

    private static URLClassLoader loader(Path root, String changed) throws Exception {
        return new URLClassLoader(new URL[] {root.toUri().toURL()}, ClassLoader.getPlatformClassLoader()) {
            @Override
            protected Class<?> findClass(String name) throws ClassNotFoundException {
                if (changed == null || !name.equals(changed.equals("field") ? Client.class.getName() : Hit.class.getName())) {
                    return super.findClass(name);
                }

                try (InputStream input = getResourceAsStream(name.replace('.', '/') + ".class")) {
                    ClassReader reader = new ClassReader(input);
                    ClassWriter writer = new ClassWriter(0);

                    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
                        @Override
                        public FieldVisitor visitField(int access, String field, String descriptor, String signature, Object value) {
                            if (changed.equals("field") && field.equals("hit")) {
                                descriptor = "Ljava/lang/Object;";
                            }

                            return super.visitField(access, field, descriptor, signature, value);
                        }

                        @Override
                        public MethodVisitor visitMethod(int access, String method, String descriptor, String signature, String[] exceptions) {
                            if (changed.equals("missing") && method.equals("entity")) {
                                return null;
                            }

                            if (changed.equals("return") && method.equals("type")) {
                                descriptor = "()Ljava/lang/Object;";
                            }

                            return super.visitMethod(access, method, descriptor, signature, exceptions);
                        }
                    }, 0);

                    byte[] bytes = writer.toByteArray();
                    return defineClass(name, bytes, 0, bytes.length, new CodeSource(root.toUri().toURL(), (Certificate[])null));
                } catch (Exception failure) {
                    throw new ClassNotFoundException(name, failure);
                }
            }
        };
    }

    private static void verifyTargets(ClassLoader loader, ClientMappings mapped) throws Exception {
        Class<?> worldType = loader.loadClass(World.class.getName());
        Class<?> entityType = loader.loadClass(Entity.class.getName());
        Object world = worldType.getConstructor().newInstance();
        Object player = entityType.getConstructor(worldType, int.class).newInstance(world, 42);
        Object client = loader.loadClass(Client.class.getName()).getConstructor().newInstance();

        ClientInputCapture.Context context = new ClientInputCapture.Context(new Object(), world, player);
        ClientTargetAccess access = new ClientTargetAccess(loader, mapped);

        ClientInputCapture.TargetSnapshot block = access.snapshot(client, context, null);

        require(
            block.kind == 1 &&
            Arrays.equals(block.target, new int[] {-302, 70, -80}) &&
            block.ray == null,
            "Client-confirmed blocks must preserve coordinates without detailed geometry or a camera ray"
        );

        Object hit = client.getClass().getField("hit").get(client);
        Object entity = entityType.getConstructor(worldType, int.class).newInstance(world, 43);
        worldType.getField("entity").set(world, entity);
        hit.getClass().getField("entity").set(hit, entity);
        hit.getClass().getField("kind").set(hit, loader.loadClass(Kind.class.getName()).getEnumConstants()[2]);

        ClientInputCapture.TargetSnapshot selected = access.snapshot(client, context, null);

        require(
            selected.kind == 2 &&
            selected.target[0] == 43 &&
            selected.entityToken != 0,
            "Client-confirmed entities must carry their verified numeric identity and lifetime binding"
        );

        Object replacement = entityType.getConstructor(worldType, int.class).newInstance(world, 43);
        worldType.getField("entity").set(world, replacement);

        require(access.snapshot(client, context, null).kind == 0, "An old crosshair object must be rejected after numeric ID reuse");

        hit.getClass().getField("entity").set(hit, replacement);

        require(access.snapshot(client, context, null).entityToken != selected.entityToken, "A replacement entity must receive a distinct binding");

        Object otherWorld = worldType.getConstructor().newInstance();

        try {
            access.snapshot(client, new ClientInputCapture.Context(context.connection, otherWorld, player), null);
            throw new AssertionError("Targets from a stale world must be rejected");
        } catch (IOException expected) {
            require(expected.getMessage().contains("different world"), "World rejection must identify the stale context");
        }
    }

    public enum Kind { MISS, BLOCK, ENTITY }

    public static class Vec {
        public double x = -301.9;
        public double y = 70.25;
        public double z = -80.5;
    }

    public static class Pos {
        public int x() {
            return -302;
        }

        public int y() {
            return 70;
        }

        public int z() {
            return -80;
        }
    }

    public static class Key {
        public String location() {
            return "minecraft:overworld";
        }
    }

    public static class World {
        public Entity entity;
        public Entity entity(int id) {
            return entity != null && entity.id() == id ? entity : null;
        }

        public Key dimension() {
            return new Key();
        }
    }

    public interface Identified {
        int id();
    }

    public static class Entity implements Identified {
        public World world;
        public int id;
        public Entity(World world, int id) {
            this.world = world;
            this.id = id;
        }

        public int id() {
            return id;
        }
    }

    public static class Hit {
        public Kind kind = Kind.BLOCK;
        public Entity entity;
        public Kind type() {
            return kind;
        }

        public Vec location() {
            return new Vec();
        }

        public Pos position() {
            return new Pos();
        }

        public Entity entity() {
            return entity;
        }
    }

    public static class Client {
        public Hit hit = new Hit();
    }

    public static class Resolver extends FabricRuntimeTests.IdentityResolver {
        @Override
        public String mapMethodName(String source, String owner, String name, String descriptor) {
            if (
                owner.equals(Identified.class.getName()) &&
                name.equals("obfuscatedId") &&
                descriptor.equals("()I")
            ) {
                return "id";
            }

            return name;
        }
    }
}
