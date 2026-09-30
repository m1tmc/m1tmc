package dev.m1tmc.agent;

import net.bytebuddy.agent.builder.AgentBuilder;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.matcher.ElementMatcher;

import java.lang.instrument.Instrumentation;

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

    private static void install(Instrumentation instrumentation) {
        ElementMatcher.Junction<MethodDescription> generateSecretKey =
            named("generateSecretKey")
                .or(named("method_15239"))
                .or(named("a"))
                .and(takesArguments(0))
                .and(returns(javax.crypto.SecretKey.class));

        new AgentBuilder.Default()
            .disableClassFormatChanges()
            .type(
                named("net.minecraft.network.encryption.NetworkEncryptionUtils")
                    .or(named("net.minecraft.class_3515"))
                    .or(named("bax"))
            )
            .transform((builder, typeDescription, classLoader, module, protectionDomain) ->
                builder.visit(
                    net.bytebuddy.asm.Advice
                        .to(SecretKeyAdvice.class)
                        .on(generateSecretKey)
                )
            )
            .installOn(instrumentation);

        System.err.println("[m1tmc-agent] Installed.");
    }
}
