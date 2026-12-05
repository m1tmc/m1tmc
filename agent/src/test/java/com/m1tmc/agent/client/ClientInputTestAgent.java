// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import static net.bytebuddy.matcher.ElementMatchers.declaresMethod;

import com.m1tmc.agent.M1tmcAgent;
import com.m1tmc.agent.SecretKeyAdvice;
import java.io.IOException;
import java.lang.instrument.Instrumentation;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import net.bytebuddy.agent.builder.AgentBuilder;
import net.bytebuddy.asm.Advice;

public final class ClientInputTestAgent {
    public static final CountDownLatch releaseDownload = new CountDownLatch(1);
    public static Path cache;
    public static Instrumentation instrumentation;
    static ClientMappingProvisioner resolver;

    public static void premain(String arguments, Instrumentation instrumentation) throws Exception {
        if ("artifact".equals(arguments)) {
            ClientInputTestAgent.instrumentation = instrumentation;

            return;
        }

        if (arguments != null && (arguments.startsWith("lwjgl") || arguments.startsWith("glfw") || arguments.startsWith("sdl"))) {
            if (arguments.equals("glfw113Failure")) {
                new AgentBuilder.Default().disableClassFormatChanges()
                    .type(declaresMethod(M1tmcAgent.secretEncryptionMethods()))
                    .transform((builder, type, loader, module, domain) -> builder.visit(
                        Advice.to(SecretKeyAdvice.class).on(M1tmcAgent.secretEncryptionMethods())))
                    .installOn(instrumentation);
            }

            ClientInstrumentation.install(instrumentation,
                new ClientMappingProvisioner.Resolved(arguments.startsWith("lwjgl") ? "legacy-fixture" : "input-fixture", LegacyInputTests.mappings(arguments)),
                ClassLoader.getSystemClassLoader());

            return;
        }

        ClientInputTests.modernInput = "modern".equals(arguments);
        cache = Files.createTempDirectory("m1tmc-input-agent-");

        ClientProvisioningTests.Fixture fixture = new ClientProvisioningTests.Fixture("incompatible".equals(arguments), arguments == null ? "baseline" : arguments);

        ClientInputTestAgent.instrumentation = instrumentation;

        resolver = new ClientMappingProvisioner(cache.resolve("cache"), (uri, limit) -> {
            try {
                if (!releaseDownload.await(10, TimeUnit.SECONDS)) {
                    throw new IOException("Fixture did not release initial mapping provisioning");
                }
            } catch (InterruptedException failure) {
                Thread.currentThread().interrupt();
                throw new IOException(failure);
            }
            return fixture.fetch(uri, limit);
        });

        if (!"isolated".equals(arguments)) {
            M1tmcAgent.install(instrumentation, resolver);
        }
    }
}
