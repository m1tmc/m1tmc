package dev.m1tmc.agent;

import net.bytebuddy.agent.builder.AgentBuilder;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.matcher.ElementMatcher;

import java.lang.instrument.Instrumentation;
import java.security.Key;

import static net.bytebuddy.matcher.ElementMatchers.isStatic;
import static net.bytebuddy.matcher.ElementMatchers.named;
import static net.bytebuddy.matcher.ElementMatchers.returns;
import static net.bytebuddy.matcher.ElementMatchers.takesArguments;

public final class M1tmcAgent {
    private M1tmcAgent() {}

    public static void premain(String arguments, Instrumentation instrumentation) {
        install(instrumentation);
    }

    public static void agentmain(String arguments, Instrumentation instrumentation) {
        install(instrumentation);
    }

    static ElementMatcher.Junction<MethodDescription> secretEncryptionMethods() {
        ElementMatcher.Junction<MethodDescription> methods = named("encrypt");
        methods = methods.or(named("encryptUsingKey"));
        methods = methods.or(named("method_15238"));
        methods = methods.or(named("a"));
        return methods.and(isStatic()).and(takesArguments(Key.class, byte[].class)).and(returns(byte[].class));
    }

    private static void install(Instrumentation instrumentation) {
        ElementMatcher.Junction<MethodDescription> encryptSecretKey = secretEncryptionMethods();

        new AgentBuilder.Default()
            .disableClassFormatChanges()
            .type(named("net.minecraft.network.encryption.NetworkEncryptionUtils").or(named("net.minecraft.class_3515")).or(named("bax")))
            .transform((builder, typeDescription, classLoader, module, protectionDomain) -> {
                return builder.visit(Advice.to(SecretKeyAdvice.class).on(encryptSecretKey));
            })
            .installOn(instrumentation);

        System.err.println("[m1tmc-agent] Installed M1K2 login correlation.");
    }
}
