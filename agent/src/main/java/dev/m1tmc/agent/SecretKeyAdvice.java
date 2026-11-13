// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.security.Key;
import net.bytebuddy.asm.Advice;

public final class SecretKeyAdvice {
    private SecretKeyAdvice() {}

    @Advice.OnMethodExit(suppress = Throwable.class)
    public static void onExit(@Advice.Argument(0) Key key, @Advice.Argument(1) byte[] plaintext,
            @Advice.Return byte[] ciphertext) throws Throwable {
        ClassLoader.getSystemClassLoader().loadClass("dev.m1tmc.agent.AgentLogin")
            .getMethod("observe", Key.class, byte[].class, byte[].class)
            .invoke(null, key, plaintext, ciphertext);
    }
}
