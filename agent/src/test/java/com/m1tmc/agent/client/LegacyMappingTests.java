// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import static net.bytebuddy.matcher.ElementMatchers.hasDescriptor;
import static net.bytebuddy.matcher.ElementMatchers.named;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.m1tmc.agent.AgentRuntime;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.jar.JarFile;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.type.TypeDescription;
import net.bytebuddy.dynamic.ClassFileLocator;
import net.bytebuddy.dynamic.scaffold.InstrumentedType;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;
import net.bytebuddy.pool.TypePool;

public final class LegacyMappingTests {
    static void verify(ClientMappings mappings, String jar, String release) throws Exception {
        JsonObject selection;

        try (InputStream input = LegacyMappingTests.class.getResourceAsStream("/META-INF/m1tmc/LegacyGeometryMappings.json")) {
            selection = new JsonParser().parse(new String(AgentRuntime.read(input, 8 * 1024 * 1024), StandardCharsets.UTF_8))
                .getAsJsonObject().getAsJsonObject("releases").getAsJsonObject(release).getAsJsonObject("selection");
        }

        try (ClassFileLocator locator = new ClassFileLocator.Compound(new ClassFileLocator.ForJarFile(new JarFile(jar)), ClassFileLocator.ForClassLoader.ofSystemLoader())) {
            TypePool pool = TypePool.Default.of(locator);

            for (Map.Entry<String, JsonElement> entry : selection.getAsJsonObject("members").entrySet()) {
                int separator = entry.getKey().indexOf(':');
                String owner = entry.getKey().substring(0, separator);
                String member = entry.getKey().substring(separator + 1);
                TypeDescription type = pool.describe(mappings.type(owner)).resolve();
                int count = member.contains("(")
                    ? type.getDeclaredMethods().filter(named(mappings.member(owner, member)).and(hasDescriptor(mappings.descriptor(owner, member)))).size()
                    : type.getDeclaredFields().filter(named(mappings.member(owner, member)).and(hasDescriptor(mappings.descriptor(owner, member)))).size();

                if (count != 1) {
                    throw new AssertionError("Exact client lacks mapped member " + entry.getKey());
                }
            }

            ClientHooks hooks = new ClientHooks(mappings);
            String client = mappings.type("net.minecraft.client.Minecraft");
            verifyPolling(locator, mappings, hooks);
            verifyTargets(locator, mappings);

            new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN).redefine(pool.describe(client).resolve(), locator)
                .visit(new LegacyMouseVisitor(mappings.member("net.minecraft.client.Minecraft", hooks.press),
                    mappings.descriptor("net.minecraft.client.Minecraft", hooks.press)))
                .visit(Advice.to(LegacyInputAdvice.class).on(named(mappings.member("net.minecraft.client.Minecraft", hooks.press))
                    .and(hasDescriptor(mappings.descriptor("net.minecraft.client.Minecraft", hooks.press)))))
                .make();

            String renderer = mappings.type("legacy.Renderer");

            new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN).redefine(pool.describe(renderer).resolve(), locator)
                .visit(Advice.to(LegacyInputAdvice.Target.class).on(named(mappings.member("legacy.Renderer", "target(float)"))
                    .and(hasDescriptor("(F)V")))).make();

            String listener = mappings.type("legacy.Listener");

            new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN).redefine(pool.describe(listener).resolve(), locator)
                .visit(Advice.to(MouseInputAdvice.Disconnect.class).on(named(mappings.member("legacy.PacketListener", hooks.disconnect))
                    .and(hasDescriptor(mappings.descriptor("legacy.PacketListener", hooks.disconnect))))).make();

            final int[] calls = new int[3];
            String cameraOwner = mappings.hasMember("legacy.Hit", "x") ? "legacy.LivingEntity" : "legacy.Entity";

            new ClassReader(locator.locate(renderer).resolve()).accept(new ClassVisitor(Opcodes.ASM9) {
                @Override
                public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                    if (!name.equals(mappings.member("legacy.Renderer", "target(float)")) || !descriptor.equals("(F)V")) {
                        return null;
                    }

                    return new MethodVisitor(Opcodes.ASM9) {
                        @Override
                        public void visitMethodInsn(int opcode, String owner, String name, String descriptor, boolean isInterface) {
                            if (owner.equals(mappings.type(cameraOwner).replace('.', '/'))) {
                                for (int index = 0; index < 2; ++index) {
                                    String member = index == 0 ? "origin(float)" : "direction(float)";
                                    if (name.equals(mappings.member(cameraOwner, member)) && descriptor.equals(mappings.descriptor(cameraOwner, member))) {
                                        ++calls[index];
                                    }
                                }
                            }
                        }

                        @Override
                        public void visitFieldInsn(int opcode, String owner, String name, String descriptor) {
                            if (
                                opcode == Opcodes.PUTFIELD &&
                                owner.equals(client.replace('.', '/')) &&
                                name.equals(mappings.member("net.minecraft.client.Minecraft", "hit"))
                            ) {
                                ++calls[2];
                            }
                        }
                    };
                }
            }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);

            if (
                calls[0] != 1 ||
                calls[1] != 1 ||
                calls[2] == 0
            ) {
                throw new AssertionError("Vanilla targeting method does not establish the mapped ray and client hit result");
            }
        }

        System.out.println("Exact " + release + " LWJGL2 polling, vanilla targeting semantics, member identities and transformations passed (static only).");
    }

    private static void verifyPolling(ClassFileLocator locator, ClientMappings mappings, ClientHooks hooks) throws Exception {
        String client = "net.minecraft.client.Minecraft";
        Set<String> mouseCalls = new HashSet<>();
        Set<String> contextFields = new HashSet<>();
        int[] tickCalls = {0};

        new ClassReader(locator.locate(mappings.type(client)).resolve()).accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                boolean polling = name.equals(mappings.member(client, hooks.press)) && descriptor.equals("()V");
                boolean tick = name.equals(mappings.member(client, "tick()")) && descriptor.equals("()V");
                if (!polling && !tick) {
                    return null;
                }

                return new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public void visitMethodInsn(int opcode, String owner, String name, String descriptor, boolean isInterface) {
                        if (
                            polling &&
                            opcode == Opcodes.INVOKESTATIC &&
                            owner.equals("org/lwjgl/input/Mouse")
                        ) {
                            mouseCalls.add(name + descriptor);
                        }

                        if (
                            tick &&
                            owner.equals(mappings.type(client).replace('.', '/')) &&
                            name.equals(mappings.member(client, hooks.press)) &&
                            descriptor.equals("()V")
                        ) {
                            ++tickCalls[0];
                        }
                    }

                    @Override
                    public void visitFieldInsn(int opcode, String owner, String name, String descriptor) {
                        if (
                            polling &&
                            opcode == Opcodes.GETFIELD &&
                            owner.equals(mappings.type(client).replace('.', '/'))
                        ) {
                            contextFields.add(name);
                        }
                    }
                };
            }
        }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);

        if (
            !mouseCalls.containsAll(Arrays.asList("next()Z", "getEventButton()I", "getEventButtonState()Z", "getEventDWheel()I")) ||
            !contextFields.contains(mappings.member(client, "screen")) ||
            !contextFields.contains(mappings.member(client, "focused"))
        ) {
            throw new AssertionError("Mapped polling must dispatch actual LWJGL2 event transitions and check GUI/focus context");
        }

        if (hooks.press.equals("poll()") && tickCalls[0] != 1) {
            throw new AssertionError("Separate mouse polling must run directly from the mapped client tick");
        }
    }

    private static String integerGetter(ClassFileLocator locator, ClientMappings mappings, String owner, String member) throws Exception {
        String[] field = {null};
        int[] reads = {0};

        new ClassReader(locator.locate(mappings.type(owner)).resolve()).accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                if (!name.equals(mappings.member(owner, member)) || !descriptor.equals("()I")) {
                    return null;
                }

                return new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public void visitFieldInsn(int opcode, String type, String name, String descriptor) {
                        if (
                            opcode == Opcodes.GETFIELD &&
                            type.equals(mappings.type(owner).replace('.', '/')) &&
                            descriptor.equals("I")
                        ) {
                            field[0] = name;
                            ++reads[0];
                        }
                    }
                };
            }
        }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);

        if (reads[0] != 1) {
            throw new AssertionError("Mapped numeric target getter must read its own integer field: " + owner + "." + member);
        }

        return field[0];
    }

    private static void verifyTargets(ClassFileLocator locator, ClientMappings mappings) throws Exception {
        integerGetter(locator, mappings, "legacy.Entity", "id()");

        String descriptor = mappings.descriptor("legacy.Hit", "kind");
        Set<String> constants = new HashSet<>();

        new ClassReader(locator.locate(descriptor.substring(1, descriptor.length() - 1)).resolve()).accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                return !name.equals("<clinit>") ? null : new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public void visitLdcInsn(Object value) {
                        if (value instanceof String) {
                            constants.add((String)value);
                        }
                    }
                };
            }
        }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        if (!constants.containsAll(Arrays.asList("MISS", "BLOCK", "ENTITY"))) {
            throw new AssertionError("Historical hit enum must retain the exact names used by the shared target adapter");
        }

        boolean integerCoordinates = mappings.hasMember("legacy.Hit", "x");
        String owner = integerCoordinates ? "legacy.Hit" : "legacy.Position";
        String[] fields = new String[3];
        String[] axes = {"x", "y", "z"};

        for (int axis = 0; axis < axes.length; ++axis) {
            fields[axis] = integerCoordinates ? mappings.member(owner, axes[axis])
                : integerGetter(locator, mappings, owner, axes[axis] + "()");
        }

        int[] assignments = new int[3];

        new ClassReader(locator.locate(mappings.type(owner)).resolve()).accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                if (!name.equals("<init>") || !(integerCoordinates ? descriptor.startsWith("(IIII") : descriptor.equals("(III)V"))) {
                    return null;
                }

                return new MethodVisitor(Opcodes.ASM9) {
                    private int integerArgument = -1;

                    @Override
                    public void visitVarInsn(int opcode, int variable) {
                        integerArgument = opcode == Opcodes.ILOAD ? variable : -1;
                    }

                    @Override
                    public void visitFieldInsn(int opcode, String type, String name, String descriptor) {
                        if (
                            opcode == Opcodes.PUTFIELD &&
                            type.equals(mappings.type(owner).replace('.', '/')) &&
                            descriptor.equals("I")
                        ) {
                            for (int axis = 0; axis < fields.length; ++axis) {
                                if (name.equals(fields[axis]) && integerArgument == axis + 1) {
                                    ++assignments[axis];
                                }
                            }
                        }
                    }
                };
            }
        }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);

        if (!Arrays.equals(assignments, new int[] {1, 1, 1})) {
            throw new AssertionError("Mapped block coordinates must preserve constructor x/y/z argument order");
        }
    }
}
