// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.AgentRuntime;
import com.m1tmc.agent.M1tmcAgent;
import com.m1tmc.agent.SecretKeyAdvice;
import java.io.InputStream;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Paths;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.dynamic.ClassFileLocator;
import net.bytebuddy.dynamic.scaffold.InstrumentedType;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.Handle;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;
import net.bytebuddy.pool.TypePool;

final class ClientInputBytecodeTests {
    private static final int SDL_MOUSE_BUTTON_DOWN = 0x401;

    static Set<String> verify(ClientMappings mappings, String clientJar) throws Exception {
        ClientHooks hooks = new ClientHooks(mappings);
        String client = "net.minecraft.client.Minecraft";
        String mouse = ClientHooks.MOUSE;

        Set<String> crypto = new HashSet<>();

        try (JarFile jar = new JarFile(clientJar)) {
            Map<String, Method> methods = index(jar);
            String press = member(mappings, mouse, hooks.press);
            String frame = member(mappings, mouse, hooks.frame);
            Method handler = methods.get(press);
            boolean screen = mappings.hasMember(client, "screen")
                ? handler.fields.contains(member(mappings, client, "screen"))
                : handler.calls.contains(member(mappings, "net.minecraft.client.gui.Gui", "screen()"));

            String window = "com.mojang.blaze3d.platform.Window";
            String handle = member(mappings, window, mappings.firstMember(window, "getWindow()", "handle()"));

            if (
                !screen ||
                !handler.calls.contains(handle) ||
                !handler.instructions.contains(Opcodes.LCMP) ||
                !handler.integers.contains(4) ||
                !handler.instructions.contains(Opcodes.ICONST_1)
            ) {
                throw new AssertionError("Mouse dispatcher lacks verified window, GUI or press-action checks");
            }

            if (hooks.buttonInfo && !handler.calls.contains(member(mappings, "net.minecraft.client.input.MouseButtonInfo", "button()"))) {
                throw new AssertionError("Mouse dispatcher does not use the mapped button identity");
            }

            List<String> callbacks = new ArrayList<>();

            for (Method method : methods.values()) {
                callbacks.addAll(method.mouseCallbacks);
            }

            boolean glfw = callbacks.stream().anyMatch(callback -> reaches(methods, callback, press));

            String execute = key(mappings.type(client).replace('.', '/'), "execute", "(Ljava/lang/Runnable;)V");
            boolean scheduled = callbacks.stream().anyMatch(callback ->
                reaches(methods, callback, press) &&
                methods.get(callback) != null &&
                methods.get(callback).calls.contains(execute)
            );

            boolean clientPoll = methods.entrySet().stream().anyMatch(entry ->
                entry.getValue().owner.equals(mappings.type(client).replace('.', '/')) &&
                reaches(methods, entry.getKey(), frame) &&
                reaches(methods, entry.getKey(), "org/lwjgl/glfw/GLFW:glfwPollEvents()V")
            );

            boolean direct = clientPoll && callbacks.stream().anyMatch(callback ->
                callback.equals(press) ||
                (methods.get(callback) != null && methods.get(callback).directCalls.contains(press))
            );

            boolean sdl = methods.entrySet().stream().anyMatch(entry ->
                entry.getValue().calls.contains("org/lwjgl/sdl/SDLEvents:SDL_PollEvent(Lorg/lwjgl/sdl/SDL_Event;)Z") &&
                reaches(methods, entry.getKey(), press)
            );

            boolean sdlPress = methods.entrySet().stream().anyMatch(entry -> {
                Method method = entry.getValue();

                return method.calls.contains("org/lwjgl/sdl/SDL_MouseButtonEvent:button()B") &&
                    method.constants.contains(SDL_MOUSE_BUTTON_DOWN) &&
                    method.instructions.contains(Opcodes.ICONST_1) &&
                    method.instructions.contains(Opcodes.ICONST_0) &&
                    method.calls.contains(execute) &&
                    reaches(methods, entry.getKey(), press);
            });

            if (!(glfw && (scheduled || direct)) && !(sdl && sdlPress)) {
                throw new AssertionError("No verified native mouse-button dispatch reaches the client-thread handler");
            }

            String inputs = "com.mojang.blaze3d.platform.InputConstants";

            if (hooks.buttonInfo && mappings.hasType(inputs)) {
                try (URLClassLoader loader = new URLClassLoader(new URL[] {Paths.get(clientJar).toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
                    if (
                        mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_LEFT") != (sdl ? 1 : 0) ||
                        mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_RIGHT") != (sdl ? 3 : 1)
                    ) {
                        throw new AssertionError("Native event dispatch and exact mouse-button constants disagree");
                    }
                }
            }

            String focused = member(mappings, client, "isWindowActive()");
            String grabbed = member(mappings, mouse, "isMouseGrabbed()");

            boolean movement = methods.entrySet().stream().anyMatch(entry ->
                entry.getValue().owner.equals(mappings.type(mouse).replace('.', '/')) &&
                entry.getValue().calls.contains(focused) &&
                entry.getValue().calls.contains(grabbed) &&
                reaches(methods, entry.getKey(), frame)
            );

            boolean dispatched = methods.entrySet().stream().anyMatch(entry ->
                entry.getValue().owner.equals(mappings.type(client).replace('.', '/')) &&
                reaches(methods, entry.getKey(), frame)
            );

            if (!movement || !dispatched) {
                throw new AssertionError("Mouse movement hook lacks client dispatch, focus or capture evidence");
            }

            crypto.addAll(verifyEncryption(jar, methods));
        }

        System.out.println("Exact native callback dispatch, action/window/GUI checks, focused client movement and encryption transformations passed (static only).");

        return crypto;
    }

    static Set<String> verifyEncryption(String clientJar) throws Exception {
        try (JarFile jar = new JarFile(clientJar)) {
            return verifyEncryption(jar, index(jar));
        }
    }

    private static String key(String owner, String name, String descriptor) {
        return owner + ":" + name + descriptor;
    }

    private static String member(ClientMappings mappings, String owner, String name) {
        return key(mappings.type(owner).replace('.', '/'), mappings.member(owner, name), mappings.descriptor(owner, name));
    }

    private static Map<String, Method> index(JarFile jar) throws Exception {
        Map<String, Method> methods = new HashMap<>();
        Enumeration<JarEntry> entries = jar.entries();

        while (entries.hasMoreElements()) {
            JarEntry entry = entries.nextElement();

            if (!entry.getName().endsWith(".class")) {
                continue;
            }

            ClassReader reader;

            try (InputStream input = jar.getInputStream(entry)) {
                reader = new ClassReader(AgentRuntime.read(input, 8 * 1024 * 1024));
            }

            String owner = reader.getClassName();

            reader.accept(new ClassVisitor(Opcodes.ASM9) {
                @Override
                public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                    Method method = new Method(owner);
                    method.encryptor = (access & Opcodes.ACC_STATIC) != 0 && descriptor.equals("(Ljava/security/Key;[B)[B");

                    methods.put(key(owner, name, descriptor), method);

                    return new MethodVisitor(Opcodes.ASM9) {
                        @Override
                        public void visitMethodInsn(int opcode, String target, String name, String descriptor, boolean isInterface) {
                            method.calls.add(key(target, name, descriptor));
                            method.directCalls.add(key(target, name, descriptor));
                        }

                        @Override
                        public void visitFieldInsn(int opcode, String target, String name, String descriptor) {
                            if (opcode == Opcodes.GETFIELD) {
                                method.fields.add(key(target, name, descriptor));
                            }
                        }

                        @Override
                        public void visitInsn(int opcode) {
                            method.instructions.add(opcode);
                        }

                        @Override
                        public void visitVarInsn(int opcode, int variable) {
                            if (opcode == Opcodes.ILOAD) {
                                method.integers.add(variable);
                            }
                        }

                        @Override
                        public void visitIntInsn(int opcode, int value) {
                            method.constants.add(value);
                        }

                        @Override
                        public void visitInvokeDynamicInsn(String name, String descriptor, Handle bootstrap, Object... arguments) {
                            for (Object argument : arguments) {
                                if (argument instanceof Handle) {
                                    Handle handle = (Handle)argument;
                                    String target = key(handle.getOwner(), handle.getName(), handle.getDesc());
                                    method.calls.add(target);
                                    if (descriptor.endsWith("Lorg/lwjgl/glfw/GLFWMouseButtonCallbackI;")) {
                                        method.mouseCallbacks.add(target);
                                    }
                                }
                            }
                        }
                    };
                }
            }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        }

        return methods;
    }

    private static boolean reaches(Map<String, Method> methods, String start, String target) {
        Set<String> visited = new HashSet<>();
        ArrayDeque<String> pending = new ArrayDeque<>();
        pending.add(start);

        while (!pending.isEmpty()) {
            String current = pending.removeFirst();

            if (current.equals(target)) {
                return true;
            }

            Method method = methods.get(current);

            if (visited.add(current) && method != null) {
                pending.addAll(method.calls);
            }
        }

        return false;
    }

    private static Set<String> verifyEncryption(JarFile jar, Map<String, Method> methods) throws Exception {
        Set<String> crypto = new HashSet<>();

        for (Method method : methods.values()) {
            if (method.encryptor) {
                crypto.add(method.owner);
            }
        }

        if (crypto.isEmpty()) {
            throw new AssertionError("Exact client lacks the established encryption-key observation signature");
        }

        try (ClassFileLocator locator = new ClassFileLocator.Compound(new ClassFileLocator.ForJarFile(jar), ClassFileLocator.ForClassLoader.ofSystemLoader())) {
            TypePool pool = TypePool.Default.of(locator);

            for (String owner : crypto) {
                new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN)
                    .redefine(pool.describe(owner.replace('/', '.')).resolve(), locator)
                    .visit(Advice.to(SecretKeyAdvice.class).on(M1tmcAgent.secretEncryptionMethods())).make();
            }
        }

        return crypto;
    }

    private static final class Method {
        final String owner;
        final Set<String> calls = new HashSet<>();
        final Set<String> directCalls = new HashSet<>();
        final Set<String> fields = new HashSet<>();
        final Set<Integer> instructions = new HashSet<>();
        final Set<Integer> integers = new HashSet<>();
        final Set<Integer> constants = new HashSet<>();
        final List<String> mouseCallbacks = new ArrayList<>();
        boolean encryptor;

        Method(String owner) {
            this.owner = owner;
        }
    }
}
