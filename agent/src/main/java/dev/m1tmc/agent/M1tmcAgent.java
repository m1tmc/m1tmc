// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import static net.bytebuddy.matcher.ElementMatchers.declaresMethod;
import static net.bytebuddy.matcher.ElementMatchers.isStatic;
import static net.bytebuddy.matcher.ElementMatchers.named;
import static net.bytebuddy.matcher.ElementMatchers.returns;
import static net.bytebuddy.matcher.ElementMatchers.takesArguments;

import java.lang.instrument.Instrumentation;
import java.nio.channels.Selector;
import java.nio.channels.SocketChannel;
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
        install(instrumentation, null);
    }

    static void install(Instrumentation instrumentation, ClientMappingProvisioner provisioner) {
        try (SocketChannel socket = LocalSocket.open();
                Selector selector = socket.provider().openSelector()) {
            if (!socket.isOpen() || !selector.isOpen()) {
                throw new java.io.IOException("Local socket transport did not initialize");
            }
        } catch (Throwable failure) {
            ClientInputCapture.hookFailed();
            System.err.println("[m1tmc-agent] Disabled: local socket transport unavailable: " + failure);
            return;
        }
        ElementMatcher.Junction<MethodDescription> encryptSecretKey = secretEncryptionMethods();

        new AgentBuilder.Default()
            .disableClassFormatChanges()
            .type(declaresMethod(encryptSecretKey))
            .transform((builder, typeDescription, classLoader, module, protectionDomain) -> {
                return builder.visit(Advice.to(SecretKeyAdvice.class).on(encryptSecretKey));
            })
            .installOn(instrumentation);

        try {
            ClientInstrumentation.start(instrumentation, provisioner == null ? ClientMappingProvisioner.system() : provisioner);
        } catch (Throwable failure) {
            ClientInputCapture.mappingFailed();
            System.err.println("[m1tmc-agent] Automatic mouse capture unavailable: " + failure.getMessage());
        }
        System.err.println("[m1tmc-agent] Installed M1K2 login correlation.");
    }
}
