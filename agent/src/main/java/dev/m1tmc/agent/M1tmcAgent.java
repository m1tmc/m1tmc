// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import static net.bytebuddy.matcher.ElementMatchers.declaresMethod;
import static net.bytebuddy.matcher.ElementMatchers.isStatic;
import static net.bytebuddy.matcher.ElementMatchers.named;
import static net.bytebuddy.matcher.ElementMatchers.returns;
import static net.bytebuddy.matcher.ElementMatchers.takesArguments;

import java.lang.instrument.Instrumentation;
import java.security.Key;
import net.bytebuddy.agent.builder.AgentBuilder;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.matcher.ElementMatcher;

public final class M1tmcAgent {
    private M1tmcAgent() {}

    public static void premain(String arguments, Instrumentation instrumentation) { install(instrumentation); }

    public static void agentmain(String arguments, Instrumentation instrumentation) { install(instrumentation); }

    static ElementMatcher.Junction<MethodDescription> secretEncryptionMethods() {
        ElementMatcher.Junction<MethodDescription> methods = isStatic();
        return methods.and(takesArguments(Key.class, byte[].class)).and(returns(byte[].class));
    }

    private static void install(Instrumentation instrumentation) {
        ElementMatcher.Junction<MethodDescription> encryptSecretKey = secretEncryptionMethods();

        new AgentBuilder.Default()
            .disableClassFormatChanges()
            .type(declaresMethod(encryptSecretKey))
            .transform((builder, typeDescription, classLoader, module, protectionDomain) -> {
                return builder.visit(Advice.to(SecretKeyAdvice.class).on(encryptSecretKey));
            })
            .installOn(instrumentation);

        installInput(instrumentation);
        System.err.println("[m1tmc-agent] Installed M1K2 login correlation.");
    }
    private static void installInput(Instrumentation instrumentation) {
        String path = System.getProperty("m1tmc.agent.clientMappings");
        String release = System.getProperty("m1tmc.agent.clientRelease");
        if (path == null || release == null || release.isBlank() || release.length() >= 32 || !release.matches("[A-Za-z0-9._-]+")) {
            System.err.println("[m1tmc-agent] Mouse capture unavailable: set matching m1tmc.agent.clientMappings and m1tmc.agent.clientRelease.");
            return;
        }
        try {
            ClientMappings mappings = ClientMappings.read(java.nio.file.Path.of(path));
            String mouse = "net.minecraft.client.MouseHandler";
            String listener = "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl";
            String press = mappings.member(mouse, "onPress(long,int,int,int)");
            String turn = mappings.member(mouse, "turnPlayer(double)");
            String disconnect = mappings.member(listener, "onDisconnect(net.minecraft.network.DisconnectionDetails)");
            new AgentBuilder.Default()
                .disableClassFormatChanges()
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
                .transform((builder, type, loader, module, domain) -> builder
                    .visit(Advice.to(MouseInputAdvice.Disconnect.class).on(named(disconnect).and(takesArguments(1)))))
                .installOn(instrumentation);
            ClientInputCapture.configure(mappings, release);
        } catch (Throwable failure) {
            System.err.println("[m1tmc-agent] Mouse capture unavailable: " + failure.getMessage());
        }
    }

}
