// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import static net.bytebuddy.matcher.ElementMatchers.named;
import static net.bytebuddy.matcher.ElementMatchers.returns;
import static net.bytebuddy.matcher.ElementMatchers.takesArguments;

import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.security.ProtectionDomain;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Set;
import java.util.concurrent.ArrayBlockingQueue;
import net.bytebuddy.agent.builder.AgentBuilder;
import net.bytebuddy.asm.Advice;

final class ClientInstrumentation {
    private ClientInstrumentation() {}

    static void start(Instrumentation instrumentation, ClientMappingProvisioner provisioner) {
        if (!instrumentation.isRetransformClassesSupported()) {
            System.err.println("[m1tmc-agent] Mouse capture unavailable: this JVM cannot retransform loaded client classes.");
            return;
        }
        var candidates = new ArrayBlockingQueue<ClassLoader>(8);
        candidates.offer(ClassLoader.getSystemClassLoader());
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
                        continue;
                    }
                    install(instrumentation, resolved);
                    instrumentation.removeTransformer(discovery);
                    return;
                }
            } catch (Throwable failure) {
                instrumentation.removeTransformer(discovery);
                System.err.println("[m1tmc-agent] Automatic mouse capture unavailable: " + failure.getMessage());
            }
        }, "m1tmc-client-mappings");
        bootstrap.setDaemon(true);
        bootstrap.start();
    }

    static void install(Instrumentation instrumentation, ClientMappingProvisioner.Resolved resolved) {
        ClientMappings mappings = resolved.mappings();
        String mouse = "net.minecraft.client.MouseHandler";
        String listener = "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl";
        String press = mappings.member(mouse, "onPress(long,int,int,int)");
        String turn = mappings.member(mouse, "turnPlayer(double)");
        String disconnect = mappings.member(listener, "onDisconnect(net.minecraft.network.DisconnectionDetails)");
        new AgentBuilder.Default()
            .disableClassFormatChanges()
            .with(AgentBuilder.RedefinitionStrategy.RETRANSFORMATION)
            .with(AgentBuilder.Listener.StreamWriting.toSystemError().withErrorsOnly())
            .type(named(mappings.type(mouse)))
            .transform((builder, type, loader, module, domain) -> {
                var presses = named(press).and(takesArguments(long.class, int.class, int.class, int.class)).and(returns(void.class));
                var frames = named(turn).and(takesArguments(double.class)).and(returns(void.class));
                if (type.getDeclaredMethods().filter(presses).size() != 1 || type.getDeclaredMethods().filter(frames).size() != 1) {
                    throw new IllegalStateException("Mapped mouse input methods are incompatible with this client");
                }
                return builder.visit(Advice.to(MouseInputAdvice.class).on(presses))
                    .visit(Advice.to(MouseInputAdvice.Frame.class).on(frames));
            })
            .type(named(mappings.type(listener)))
            .transform((builder, type, loader, module, domain) -> {
                var methods = named(disconnect).and(takesArguments(1)).and(returns(void.class));
                if (type.getDeclaredMethods().filter(methods).size() != 1) {
                    throw new IllegalStateException("Mapped client disconnect method is incompatible with this client");
                }
                return builder.visit(Advice.to(MouseInputAdvice.Disconnect.class).on(methods));
            })
            .installOn(instrumentation);
        ClientInputCapture.configure(mappings, resolved.release());
    }
}
