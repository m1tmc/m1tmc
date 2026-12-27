// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import static net.bytebuddy.matcher.ElementMatchers.hasDescriptor;
import static net.bytebuddy.matcher.ElementMatchers.is;
import static net.bytebuddy.matcher.ElementMatchers.named;

import java.io.IOException;
import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.lang.reflect.InvocationTargetException;
import java.security.ProtectionDomain;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Set;
import java.util.concurrent.ArrayBlockingQueue;
import net.bytebuddy.agent.builder.AgentBuilder;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.description.type.TypeDescription;
import net.bytebuddy.dynamic.DynamicType;
import net.bytebuddy.matcher.ElementMatcher;
import net.bytebuddy.utility.JavaModule;

public final class ClientInstrumentation {
    private ClientInstrumentation() {
    }

    public static void start(Instrumentation instrumentation, ClientMappingProvisioner provisioner) throws Exception {
        if (!instrumentation.isRetransformClassesSupported()) {
            ClientInputCapture.hookFailed();
            System.err.println("[m1tmc-agent] Mouse capture unavailable: this JVM cannot retransform loaded client classes.");
            return;
        }

        ArrayBlockingQueue<ClassLoader> candidates = new ArrayBlockingQueue<ClassLoader>(8);
        ClassLoader system = ClassLoader.getSystemClassLoader();

        if (system.getResource("net/fabricmc/loader/api/FabricLoader.class") == null) {
            candidates.offer(system);
        }

        ClassFileTransformer discovery = new ClassFileTransformer() {
            @Override
            public byte[] transform(ClassLoader loader, String name, Class<?> type, ProtectionDomain domain, byte[] bytes) {
                if (loader != null && "net/minecraft/client/main/Main".equals(name)) {
                    candidates.offer(loader);
                }

                return null;
            }
        };

        instrumentation.addTransformer(discovery);

        Thread bootstrap = new Thread(() -> {
            Set<ClassLoader> checked = Collections.newSetFromMap(new IdentityHashMap<>());

            try {
                for (Class<?> type : instrumentation.getAllLoadedClasses()) {
                    if ("net.minecraft.client.main.Main".equals(type.getName()) && type.getClassLoader() != null) {
                        candidates.offer(type.getClassLoader());
                    }
                }

                while (true) {
                    ClassLoader loader = candidates.take();

                    if (!checked.add(loader)) {
                        continue;
                    }

                    ClientMappingProvisioner.Resolved resolved;

                    try {
                        resolved = provisioner.resolve(loader);
                    } catch (IOException failure) {
                        System.err.println("[m1tmc-agent] Could not load mouse mappings. Retrying: " + failure.getMessage());
                        checked.remove(loader);
                        Thread.sleep(5000);
                        candidates.offer(loader);
                        continue;
                    }

                    if (resolved == null) {
                        if (loader.getResource("net/minecraft/client/main/Main.class") != null) {
                            ClientInputCapture.mappingFailed();
                            System.err.println("[m1tmc-agent] Mouse capture unavailable: could not identify the exact Minecraft release.");
                        }

                        continue;
                    }

                    install(instrumentation, resolved, loader);
                    return;
                }
            } catch (Throwable failure) {
                ClientInputCapture.mappingFailed();

                while (failure instanceof InvocationTargetException && failure.getCause() != null) {
                    failure = failure.getCause();
                }

                System.err.println("[m1tmc-agent] Automatic mouse capture unavailable: " + failure);
            } finally {
                instrumentation.removeTransformer(discovery);
            }
        }, "m1tmc-client-mappings");

        bootstrap.setDaemon(true);
        bootstrap.start();
    }

    static void install(Instrumentation instrumentation, ClientMappingProvisioner.Resolved resolved, ClassLoader clientLoader) {
        ClientMappings mappings = resolved.mappings();
        ClientHooks hooks = new ClientHooks(mappings);
        String mouse = hooks.legacy ? "net.minecraft.client.Minecraft" : ClientHooks.MOUSE;

        String mouseType = mappings.type(mouse);
        String listenerType = mappings.type(hooks.listener);
        String pressName = mappings.member(mouse, hooks.press);
        String pressDescriptor = mappings.descriptor(mouse, hooks.press);
        ElementMatcher.Junction<MethodDescription> presses = named(pressName).and(hasDescriptor(pressDescriptor));
        ElementMatcher.Junction<MethodDescription> frames = hooks.legacy ? null
            : named(mappings.member(mouse, hooks.frame)).and(hasDescriptor(mappings.descriptor(mouse, hooks.frame)));

        String listener = hooks.legacy ? "legacy.PacketListener" : ClientHooks.PACKET_LISTENER;
        ElementMatcher.Junction<MethodDescription> disconnects = named(mappings.member(listener, hooks.disconnect))
            .and(hasDescriptor(mappings.descriptor(listener, hooks.disconnect)));

        String renderer = hooks.legacy ? "legacy.Renderer" : "net.minecraft.client.renderer.GameRenderer";
        String rendererType = hooks.legacy || hooks.preCamera ? mappings.type(renderer) : null;

        ClientInputCapture.configure(mappings, resolved.release());

        AgentBuilder builder = new AgentBuilder.Default()
            .disableClassFormatChanges()
            .with(AgentBuilder.RedefinitionStrategy.RETRANSFORMATION)
            .with(new AgentBuilder.Listener.Adapter() {
                @Override
                public void onTransformation(TypeDescription type, ClassLoader loader, JavaModule module, boolean loaded, DynamicType dynamicType) {
                    if (loader == clientLoader) {
                        if (type.getName().equals(rendererType)) {
                            ClientInputCapture.targetHookInstalled();
                        } else {
                            ClientInputCapture.hookInstalled(type.getName().equals(mouseType));
                        }
                    }
                }

                @Override
                public void onError(String type, ClassLoader loader, JavaModule module, boolean loaded, Throwable failure) {
                    ClientInputCapture.hookFailed();
                    System.err.println("[m1tmc-agent] Mouse capture unavailable: client transformation failed for " + type + ": " + failure);
                }
            })
            .type(named(mouseType), is(clientLoader))
            .transform((dynamic, type, loader, module, domain) -> {
                if (hooks.legacy) {
                    return dynamic.visit(new LegacyMouseVisitor(pressName, pressDescriptor))
                        .visit(Advice.to(LegacyInputAdvice.class).on(presses));
                }

                if (type.getDeclaredMethods().filter(presses).size() != 1 || type.getDeclaredMethods().filter(frames).size() != 1) {
                    throw new IllegalStateException("Mapped mouse input methods are incompatible with this client");
                }

                return dynamic.visit(Advice.to(hooks.buttonInfo ? MouseInputAdvice.ButtonInfo.class : MouseInputAdvice.class).on(presses))
                    .visit(Advice.to(MouseInputAdvice.Frame.class).on(frames));
            })
            .type(named(listenerType), is(clientLoader))
            .transform((dynamic, type, loader, module, domain) -> {
                if (type.getDeclaredMethods().filter(disconnects).size() != 1) {
                    throw new IllegalStateException("Mapped client disconnect method is incompatible with this client");
                }

                return dynamic.visit(Advice.to(MouseInputAdvice.Disconnect.class).on(disconnects));
            });

        if (rendererType != null) {
            String targetName = hooks.legacy ? hooks.frame : "pick(float)";
            ElementMatcher.Junction<MethodDescription> target = named(mappings.member(renderer, targetName))
                .and(hasDescriptor(mappings.descriptor(renderer, targetName)));

            builder = builder.type(named(rendererType), is(clientLoader))
                .transform((dynamic, type, loader, module, domain) -> {
                    if (type.getDeclaredMethods().filter(target).size() != 1) {
                        throw new IllegalStateException("Mapped legacy targeting method is incompatible");
                    }

                    return dynamic.visit(Advice.to(LegacyInputAdvice.Target.class).on(target));
                });
        }

        builder.installOn(instrumentation);
    }
}
