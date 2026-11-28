// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import static net.bytebuddy.matcher.ElementMatchers.hasDescriptor;
import static net.bytebuddy.matcher.ElementMatchers.named;

import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.google.gson.JsonPrimitive;
import com.m1tmc.agent.AgentRuntime;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.Predicate;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.stream.Collectors;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.description.type.TypeDescription;
import net.bytebuddy.dynamic.ClassFileLocator;
import net.bytebuddy.dynamic.scaffold.InstrumentedType;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.FieldVisitor;
import net.bytebuddy.jar.asm.Handle;
import net.bytebuddy.jar.asm.Label;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;
import net.bytebuddy.matcher.ElementMatcher;
import net.bytebuddy.pool.TypePool;

public final class EarlyGlfwMappingTests {
    private static final String CLIENT = "net.minecraft.client.Minecraft";
    private static final String ENTITY = "net.minecraft.world.entity.Entity";
    private static final String HIT = "net.minecraft.world.phys.HitResult";
    private static final String RENDERER = "net.minecraft.client.renderer.GameRenderer";
    private static final String MOUSE = "net.minecraft.client.MouseHandler";
    private static final String WINDOW = "com.mojang.blaze3d.platform.Window";
    private static final String DIMENSION = "net.minecraft.world.level.dimension.DimensionType";

    public static void main(String[] arguments) throws Exception {
        JsonObject seed = new JsonParser().parse(new String(Files.readAllBytes(Paths.get(arguments[1])), StandardCharsets.UTF_8)).getAsJsonObject();

        Files.write(Paths.get(arguments[2]), resolve(arguments[0], seed).toString().getBytes(StandardCharsets.UTF_8));
    }

    static Set<String> verify(String jar, String release, JsonObject definition, ClientMappings mappings) throws Exception {
        if (definition.has("official_selection_bridge")) {
            if (
                mappings.legacy() ||
                mappings.preCamera() ||
                !mappings.clientTargets()
            ) {
                throw new AssertionError("Locally bridged GLFW bindings must provide camera and client targets for " + release);
            }

            return ClientMappingTests.verifyModernBindings(jar, mappings);
        }

        JsonObject selection = definition.getAsJsonObject("selection");

        for (Map.Entry<String, JsonElement> entry : selection.getAsJsonObject("classes").entrySet()) {
            entry.setValue(new JsonPrimitive(mappings.type(entry.getKey()).replace('.', '/')));
        }

        for (Map.Entry<String, JsonElement> entry : selection.getAsJsonObject("members").entrySet()) {
            int separator = entry.getKey().indexOf(':');
            String owner = entry.getKey().substring(0, separator);
            String name = entry.getKey().substring(separator + 1);
            JsonArray value = new JsonArray();
            value.add(mappings.member(owner, name));
            value.add(mappings.descriptor(owner, name));
            entry.setValue(value);
        }

        if (!resolve(jar, selection).equals(selection)) {
            throw new AssertionError("Early GLFW bindings differ from exact-client structural evidence");
        }

        ClientHooks hooks = new ClientHooks(mappings);

        try (ClassFileLocator locator = new ClassFileLocator.Compound(new ClassFileLocator.ForJarFile(new JarFile(jar)), ClassFileLocator.ForClassLoader.ofSystemLoader())) {
            TypePool pool = TypePool.Default.of(locator);

            new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN).redefine(pool.describe(mappings.type(MOUSE)).resolve(), locator)
                .visit(Advice.to(MouseInputAdvice.class).on(named(mappings.member(MOUSE, hooks.press)).and(hasDescriptor("(JIII)V"))))
                .visit(Advice.to(MouseInputAdvice.Frame.class).on(named(mappings.member(MOUSE, hooks.frame)).and(hasDescriptor("()V")))).make();

            new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN).redefine(pool.describe(mappings.type(RENDERER)).resolve(), locator)
                .visit(Advice.to(LegacyInputAdvice.Target.class).on(named(mappings.member(RENDERER, "pick(float)")).and(hasDescriptor("(F)V")))).make();

            TypeDescription listener = pool.describe(mappings.type(hooks.listener)).resolve();
            ElementMatcher.Junction<MethodDescription> disconnect = named(mappings.member(ClientHooks.PACKET_LISTENER, hooks.disconnect))
                .and(hasDescriptor(mappings.descriptor(ClientHooks.PACKET_LISTENER, hooks.disconnect)));

            if (listener.getDeclaredMethods().filter(disconnect).size() != 1) {
                throw new AssertionError("Concrete early GLFW listener must implement the mapped disconnect callback");
            }

            new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN).redefine(listener, locator)
                .visit(Advice.to(MouseInputAdvice.Disconnect.class).on(disconnect)).make();
        }

        System.out.println("Exact " + release + " GLFW callback, render-thread targeting semantics, mapped ownership and three transformations passed (static only).");

        return ClientInputBytecodeTests.verifyEncryption(jar);
    }

    private static Map<String, Type> index(String jar) throws Exception {
        Map<String, Type> types = new LinkedHashMap<>();

        try (JarFile input = new JarFile(jar)) {
            for (Enumeration<JarEntry> entries = input.entries(); entries.hasMoreElements();) {
                JarEntry entry = entries.nextElement();

                if (!entry.getName().endsWith(".class")) {
                    continue;
                }

                ClassReader reader;

                try (InputStream bytes = input.getInputStream(entry)) {
                    reader = new ClassReader(AgentRuntime.read(bytes, 8 * 1024 * 1024));
                }

                Type type = new Type(reader.getClassName());
                types.put(type.name, type);

                reader.accept(new ClassVisitor(Opcodes.ASM9) {
                    @Override
                    public FieldVisitor visitField(int access, String name, String descriptor, String signature, Object value) {
                        type.fields.add(new Ref(type.name, name, descriptor));
                        return null;
                    }

                    @Override
                    public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                        Method method = new Method(new Ref(type.name, name, descriptor));
                        type.methods.add(method);
                        return new MethodVisitor(Opcodes.ASM9) {
                            private Ref previousCall;
                            private int floatArgument = -1;

                            @Override
                            public void visitMethodInsn(int opcode, String owner, String name, String descriptor, boolean isInterface) {
                                previousCall = new Ref(owner, name, descriptor);

                                method.calls.add(previousCall);

                                if (floatArgument == 1) {
                                    method.partialCalls.add(previousCall.key());
                                } else if (floatArgument == -2) {
                                    method.currentTickCalls.add(previousCall.key());
                                }

                                floatArgument = -1;
                            }

                            @Override
                            public void visitFieldInsn(int opcode, String owner, String name, String descriptor) {
                                if (opcode == Opcodes.GETFIELD) {
                                    method.reads.add(new Ref(owner, name, descriptor));
                                } else if (opcode == Opcodes.PUTFIELD) {
                                    Ref field = new Ref(owner, name, descriptor);
                                    method.writes.add(field);
                                    if (previousCall != null) {
                                        method.assignedCalls.put(field.key(), previousCall);
                                    }
                                }

                                previousCall = null;

                                floatArgument = -1;
                            }

                            @Override
                            public void visitInsn(int opcode) {
                                method.operations.add(opcode);

                                previousCall = null;
                                floatArgument = opcode == Opcodes.FCONST_1 ? -2 : -1;
                            }

                            @Override
                            public void visitVarInsn(int opcode, int variable) {
                                if (opcode == Opcodes.ILOAD) {
                                    method.integers.add(variable);
                                }

                                previousCall = null;
                                floatArgument = opcode == Opcodes.FLOAD ? variable : -1;
                            }

                            @Override
                            public void visitLdcInsn(Object constant) {
                                method.constants.add(constant);

                                previousCall = null;

                                floatArgument = -1;
                            }

                            @Override
                            public void visitJumpInsn(int opcode, Label label) {
                                previousCall = null;

                                floatArgument = -1;
                            }

                            @Override
                            public void visitIntInsn(int opcode, int operand) {
                                previousCall = null;

                                floatArgument = -1;
                            }

                            @Override
                            public void visitTypeInsn(int opcode, String name) {
                                previousCall = null;

                                floatArgument = -1;
                            }

                            @Override
                            public void visitInvokeDynamicInsn(String name, String descriptor, Handle bootstrap, Object... arguments) {
                                for (Object argument : arguments) {
                                    if (argument instanceof Handle) {
                                        Handle callback = (Handle)argument;
                                        method.callbacks.add(new Ref(callback.getOwner(), callback.getName(), callback.getDesc()));
                                    }
                                }
                            }
                        };
                    }
                }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
            }
        }

        return types;
    }

    private static <T> T one(List<T> values, Predicate<T> predicate, String label) {
        List<T> matches = values.stream().filter(predicate).collect(Collectors.toList());

        if (matches.size() != 1) {
            throw new IllegalStateException("Expected one verified " + label + "; found " + matches.size());
        }

        return matches.get(0);
    }

    private static Ref oneRef(List<Ref> values, Predicate<Ref> predicate, String label) {
        Map<String, Ref> distinct = new LinkedHashMap<>();

        for (Ref value : values) {
            distinct.put(value.key(), value);
        }

        return one(new ArrayList<>(distinct.values()), predicate, label);
    }

    private static void bind(JsonObject selection, String owner, String name, Ref ref) {
        JsonArray value = new JsonArray();
        value.add(ref.name);
        value.add(ref.descriptor);

        selection.getAsJsonObject("members").add(owner + ":" + name, value);
    }

    private static JsonObject resolve(String jar, JsonObject seed) throws Exception {
        JsonObject result = new JsonParser().parse(seed.toString()).getAsJsonObject();
        JsonObject classes = result.getAsJsonObject("classes");
        ClientMappings mappings = ClientMappings.legacy(seed);

        Map<String, Type> index = index(jar);

        for (Map.Entry<String, JsonElement> entry : seed.getAsJsonObject("members").entrySet()) {
            int separator = entry.getKey().indexOf(':');
            String owner = entry.getKey().substring(0, separator);
            String member = entry.getKey().substring(separator + 1);

            Type type = index.get(mappings.type(owner));
            Ref expected = new Ref(type.name, mappings.member(owner, member), mappings.descriptor(owner, member));
            List<Ref> actual = member.contains("(") ? type.methods.stream().map(value -> value.ref).collect(Collectors.toList()) : type.fields;

            oneRef(actual, value -> value.same(expected), "mapped seed " + entry.getKey());
        }

        Type client = index.get(mappings.type(CLIENT));

        Ref eye = new Ref(mappings.type(ENTITY), mappings.member(ENTITY, "getEyePosition(float)"), mappings.descriptor(ENTITY, "getEyePosition(float)"));
        Ref direction = new Ref(mappings.type(ENTITY), mappings.member(ENTITY, "getViewVector(float)"), mappings.descriptor(ENTITY, "getViewVector(float)"));
        Ref hit = new Ref(client.name, mappings.member(CLIENT, "hitResult"), mappings.descriptor(CLIENT, "hitResult"));

        Type renderer = one(new ArrayList<>(index.values()), value -> value.methods.stream().anyMatch(method ->
            method.ref.descriptor.equals("(F)V") &&
            method.calls(eye) &&
            method.calls(direction) &&
            method.writes.stream().anyMatch(field -> field.same(hit))
        ), "vanilla targeting owner");

        Method targeting = one(renderer.methods, method ->
            method.ref.descriptor.equals("(F)V") &&
            method.calls(eye) &&
            method.calls(direction),
            "targeting updater"
        );

        if (!targeting.partialCalls.contains(eye.key()) || !targeting.currentTickCalls.contains(direction.key())) {
            throw new IllegalStateException("Vanilla targeting must use an interpolated eye and full-tick view rotation");
        }

        Method origin = one(index.get(eye.owner).methods, method -> method.ref.same(eye), "vanilla eye method");

        if (
            !origin.operations.contains(Opcodes.DMUL) ||
            !origin.operations.contains(Opcodes.DADD) ||
            !origin.calls.stream().anyMatch(call -> call.owner.equals(eye.owner) && call.descriptor.equals("()F"))
        ) {
            throw new IllegalStateException("Eye origin must include vanilla interpolation and eye-height dispatch");
        }

        classes.addProperty(RENDERER, renderer.name);
        bind(result, RENDERER, "pick(float)", targeting.ref);
        bind(result, RENDERER, "minecraft", oneRef(targeting.reads, value -> value.owner.equals(renderer.name) && value.descriptor.equals(client.descriptor()), "renderer client field"));
        bind(result, CLIENT, "gameRenderer", oneRef(client.fields, value -> value.descriptor.equals(renderer.descriptor()), "client renderer field"));

        if (!renderer.methods.stream().anyMatch(method -> method.calls(targeting.ref))) {
            throw new IllegalStateException("Targeting updater is not called by the renderer");
        }

        Type mouse = one(new ArrayList<>(index.values()), value -> value.methods.stream().anyMatch(method -> method.library("glfwSetMouseButtonCallback")), "GLFW mouse handler");

        Method press = one(mouse.methods, method ->
            method.ref.descriptor.equals("(JIII)V") &&
            method.integers.contains(3) &&
            method.integers.contains(4),
            "mouse button/action dispatcher"
        );

        Ref screen = new Ref(client.name, mappings.member(CLIENT, "screen"), mappings.descriptor(CLIENT, "screen"));

        if (!press.reads.stream().anyMatch(field -> field.same(screen)) || !press.operations.contains(Opcodes.ICONST_1)) {
            throw new IllegalStateException("Mouse dispatch must distinguish press actions and GUI context");
        }

        one(mouse.methods, method -> method.library("glfwSetMouseButtonCallback") && method.callbacks.stream().anyMatch(callback -> callback.same(press.ref)), "registered mouse callback");

        Method frame = one(mouse.methods, method -> method.ref.descriptor.equals("()V") && method.library("glfwGetTime"), "client mouse update");

        classes.addProperty(MOUSE, mouse.name);

        bind(result, MOUSE, "onPress(long,int,int,int)", press.ref);
        bind(result, MOUSE, "turnPlayer()", frame.ref);
        bind(result, MOUSE, "minecraft", oneRef(mouse.fields, value -> value.descriptor.equals(client.descriptor()), "mouse client field"));
        bind(result, CLIENT, "mouseHandler", oneRef(client.fields, value -> value.descriptor.equals(mouse.descriptor()), "client mouse field"));

        bind(result, MOUSE, "isMouseGrabbed()", oneRef(frame.calls, value -> value.owner.equals(mouse.name) && value.descriptor.equals("()Z"), "mouse capture check"));
        bind(result, CLIENT, "isWindowActive()", oneRef(frame.calls, value -> value.owner.equals(client.name) && value.descriptor.equals("()Z"), "client focus check"));

        if (!client.methods.stream().anyMatch(method -> method.calls(frame.ref))) {
            throw new IllegalStateException("Mouse update is not dispatched by the client");
        }

        Ref handle = oneRef(press.calls, value ->
            value.descriptor.equals("()J") &&
            index.containsKey(value.owner) &&
            client.fields.stream().anyMatch(field -> field.descriptor.equals("L" + value.owner + ";")),
            "input window handle"
        );

        Type window = index.get(handle.owner);

        if (!window.methods.stream().anyMatch(method -> method.library("glfwCreateWindow"))) {
            throw new IllegalStateException("Input window has no GLFW window creation");
        }

        classes.addProperty(WINDOW, window.name);

        bind(result, WINDOW, "getWindow()", handle);
        bind(result, CLIENT, "window", oneRef(client.fields, value -> value.descriptor.equals(window.descriptor()), "client window field"));

        Type hitType = index.get(mappings.type(HIT));
        Type entity = index.get(mappings.type(ENTITY));
        Type dimension = index.get(mappings.type(DIMENSION));

        Ref kind = oneRef(hitType.fields, value ->
            value.descriptor.startsWith("L") &&
            index.containsKey(value.descriptor.substring(1, value.descriptor.length() - 1)) &&
            index.get(value.descriptor.substring(1, value.descriptor.length() - 1)).methods.stream().anyMatch(method ->
                method.constants.contains("MISS") &&
                method.constants.contains("BLOCK") &&
                method.constants.contains("ENTITY")
            ),
            "hit enum"
        );

        bind(result, HIT, "type", kind);
        bind(result, HIT, "location", oneRef(hitType.fields, value -> value.descriptor.equals("L" + mappings.type("net.minecraft.world.phys.Vec3") + ";"), "hit vector"));
        bind(result, HIT, "entity", oneRef(hitType.fields, value -> value.descriptor.equals(entity.descriptor()), "hit entity"));

        Method dimensionId = one(dimension.methods, method ->
            method.ref.descriptor.equals("()I") &&
            method.operations.contains(Opcodes.IRETURN) &&
            method.reads.stream().anyMatch(field -> field.owner.equals(dimension.name) && field.descriptor.equals("I")),
            "native dimension ID conversion"
        );

        bind(result, DIMENSION, "getId()", dimensionId.ref);

        List<Ref> dimensions = entity.fields.stream().filter(value -> value.descriptor.equals(dimension.descriptor())).collect(Collectors.toList());

        Ref dimensionField = dimensions.isEmpty()
            ? oneRef(entity.fields, field -> field.descriptor.equals("I") && entity.methods.stream().anyMatch(method ->
                method.assignedCalls.containsKey(field.key()) && method.assignedCalls.get(field.key()).same(dimensionId.ref)), "native player dimension assignment")
            : oneRef(dimensions, value -> true, "player dimension type");

        bind(result, ENTITY, "dimension", dimensionField);

        return result;
    }

    private static final class Ref {
        final String owner;
        final String name;
        final String descriptor;

        Ref(String owner, String name, String descriptor) {
            this.owner = owner;
            this.name = name;
            this.descriptor = descriptor;
        }

        String key() {
            return owner + "." + name + descriptor;
        }

        boolean same(Ref other) {
            return key().equals(other.key());
        }
    }

    private static final class Method {
        final Ref ref;
        final List<Ref> calls = new ArrayList<>();
        final List<Ref> reads = new ArrayList<>();
        final List<Ref> writes = new ArrayList<>();
        final List<Ref> callbacks = new ArrayList<>();
        final Set<Integer> operations = new LinkedHashSet<>();
        final Set<Integer> integers = new LinkedHashSet<>();
        final Set<Object> constants = new LinkedHashSet<>();
        final Map<String, Ref> assignedCalls = new LinkedHashMap<>();
        final Set<String> partialCalls = new LinkedHashSet<>();
        final Set<String> currentTickCalls = new LinkedHashSet<>();

        Method(Ref ref) {
            this.ref = ref;
        }

        boolean calls(Ref ref) {
            return calls.stream().anyMatch(value -> value.same(ref));
        }

        boolean library(String name) {
            return calls.stream().anyMatch(value -> value.owner.equals("org/lwjgl/glfw/GLFW") && value.name.equals(name));
        }
    }

    private static final class Type {
        final String name;
        final List<Ref> fields = new ArrayList<>();
        final List<Method> methods = new ArrayList<>();

        Type(String name) {
            this.name = name;
        }

        String descriptor() {
            return "L" + name + ";";
        }
    }
}
