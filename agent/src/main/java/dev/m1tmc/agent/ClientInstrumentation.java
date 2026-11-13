// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import static net.bytebuddy.matcher.ElementMatchers.hasDescriptor;
import static net.bytebuddy.matcher.ElementMatchers.is;
import static net.bytebuddy.matcher.ElementMatchers.named;

import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.security.ProtectionDomain;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Set;
import java.util.concurrent.ArrayBlockingQueue;
import net.bytebuddy.agent.builder.AgentBuilder;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.description.type.TypeDescription;
import net.bytebuddy.matcher.ElementMatcher;

final class ClientInstrumentation {
    private ClientInstrumentation() {}

    static void start(Instrumentation instrumentation, ClientMappingProvisioner provisioner) throws Exception {
        if (!instrumentation.isRetransformClassesSupported()) {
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
                    } catch (java.io.IOException failure) {
                        System.err.println("[m1tmc-agent] Mouse mapping acquisition will retry: " + failure.getMessage());
                        checked.remove(loader);
                        Thread.sleep(5000);
                        candidates.offer(loader);
                        continue;
                    }
                    if (resolved == null) {
                        if (loader.getResource("net/minecraft/client/main/Main.class") != null) {
                            System.err.println("[m1tmc-agent] Mouse capture unavailable: client has no exact release identity; legacy LWJGL2 input is unsupported.");
                        }
                        continue;
                    }
                    if (resolved.mappings().legacy() && loader.getResource("net/fabricmc/loader/api/FabricLoader.class") != null) {
                        throw new UnsupportedOperationException("Legacy selection is verified for vanilla clients only");
                    }
                    FabricRuntime fabric = FabricRuntime.detect(loader, resolved.release());
                    if (fabric != null) {
                        resolved = new ClientMappingProvisioner.Resolved(resolved.release(), resolved.mappings().remap(fabric));
                        System.err.println("[m1tmc-agent] Resolved Fabric mouse mappings for " + resolved.release() + " (" + fabric.namespace + ").");
                    }
                    install(instrumentation, resolved, loader);
                    instrumentation.removeTransformer(discovery);
                    return;
                }
            } catch (Throwable failure) {
                ClientInputCapture.hookFailed();
                instrumentation.removeTransformer(discovery);
                while (failure instanceof java.lang.reflect.InvocationTargetException && failure.getCause() != null) {
                    failure = failure.getCause();
                }
                System.err.println("[m1tmc-agent] Automatic mouse capture unavailable: " + failure);
            }
        }, "m1tmc-client-mappings");
        bootstrap.setDaemon(true);
        bootstrap.start();
    }

    static void install(Instrumentation instrumentation, ClientMappingProvisioner.Resolved resolved, ClassLoader clientLoader) {
        ClientMappings mappings = resolved.mappings();
        ClientHooks hooks = new ClientHooks(mappings);
        String mouse = hooks.legacy ? "net.minecraft.client.Minecraft" : ClientHooks.MOUSE;
        String listener = hooks.listener;
        String renderer = hooks.legacy ? "legacy.Renderer" : "net.minecraft.client.renderer.GameRenderer";
        ClientInputCapture.configure(mappings, resolved.release());
        new AgentBuilder.Default()
            .disableClassFormatChanges()
            .with(AgentBuilder.RedefinitionStrategy.RETRANSFORMATION)
            .with(new AgentBuilder.Listener.Adapter() {
                @Override
                public void onTransformation(TypeDescription type, ClassLoader loader,
                        net.bytebuddy.utility.JavaModule module, boolean loaded, net.bytebuddy.dynamic.DynamicType dynamicType) {
                    if (loader == clientLoader) {
                        if ((hooks.legacy || hooks.preCamera) && type.getName().equals(mappings.type(renderer))) {
                            ClientInputCapture.targetHookInstalled();
                        } else {
                            ClientInputCapture.hookInstalled(type.getName().equals(mappings.type(mouse)));
                        }
                    }
                }

                @Override
                public void onError(String type, ClassLoader loader, net.bytebuddy.utility.JavaModule module, boolean loaded, Throwable failure) {
                    ClientInputCapture.hookFailed();
                    System.err.println("[m1tmc-agent] Mouse capture unavailable: client transformation failed for " + type + ": " + failure);
                }
            })
            .type(named(mappings.type(mouse)), is(clientLoader))
            .transform((builder, type, loader, module, domain) -> {
                if (hooks.legacy) {
                    return builder.visit(new LegacyMouseVisitor(mappings.member(mouse, hooks.press), mappings.descriptor(mouse, hooks.press)))
                        .visit(Advice.to(LegacyInputAdvice.class).on(named(mappings.member(mouse, hooks.press))
                            .and(hasDescriptor(mappings.descriptor(mouse, hooks.press)))));
                }
                ElementMatcher.Junction<MethodDescription> presses = named(mappings.member(mouse, hooks.press)).and(hasDescriptor(mappings.descriptor(mouse, hooks.press)));
                ElementMatcher.Junction<MethodDescription> frames = named(mappings.member(mouse, hooks.frame)).and(hasDescriptor(mappings.descriptor(mouse, hooks.frame)));
                if (type.getDeclaredMethods().filter(presses).size() != 1 || type.getDeclaredMethods().filter(frames).size() != 1) {
                    throw new IllegalStateException("Mapped mouse input methods are incompatible with this client");
                }
                return builder.visit(Advice.to(hooks.buttonInfo ? MouseInputAdvice.ButtonInfo.class : MouseInputAdvice.class).on(presses))
                    .visit(Advice.to(MouseInputAdvice.Frame.class).on(frames));
            })
            .type((hooks.legacy || hooks.preCamera ? named(mappings.type(renderer)) : net.bytebuddy.matcher.ElementMatchers.none()), is(clientLoader))
            .transform((builder, type, loader, module, domain) -> {
                if (!hooks.legacy && !hooks.preCamera) {
                    return builder;
                }
                String targetName = hooks.legacy ? hooks.frame : "pick(float)";
                ElementMatcher.Junction<MethodDescription> target = named(mappings.member(renderer, targetName))
                    .and(hasDescriptor(mappings.descriptor(renderer, targetName)));
                if (type.getDeclaredMethods().filter(target).size() != 1) {
                    throw new IllegalStateException("Mapped legacy targeting method is incompatible");
                }
                return builder.visit(Advice.to(LegacyInputAdvice.Target.class).on(target));
            })
            .type(named(mappings.type(listener)), is(clientLoader))
            .transform((builder, type, loader, module, domain) -> {
                ElementMatcher.Junction<MethodDescription> methods = named(mappings.member(hooks.legacy ? "legacy.PacketListener" : ClientHooks.PACKET_LISTENER, hooks.disconnect))
                    .and(hasDescriptor(mappings.descriptor(hooks.legacy ? "legacy.PacketListener" : ClientHooks.PACKET_LISTENER, hooks.disconnect)));
                if (type.getDeclaredMethods().filter(methods).size() != 1) {
                    throw new IllegalStateException("Mapped client disconnect method is incompatible with this client");
                }
                return builder.visit(Advice.to(MouseInputAdvice.Disconnect.class).on(methods));
            })
            .installOn(instrumentation);
    }
}
