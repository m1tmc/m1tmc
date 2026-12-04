// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import com.m1tmc.agent.client.ClientInputCapture;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.security.Key;
import java.security.MessageDigest;
import java.security.PublicKey;

public final class AgentLogin {
    private static final int SHARED_SECRET_BYTES = 16;
    private static final int REGISTRATION_HEADER_BYTES = 4;
    private static final int CIPHERTEXT_FINGERPRINT_BYTES = 32;
    private static final int REGISTRATION_BYTES = REGISTRATION_HEADER_BYTES + Long.BYTES + CIPHERTEXT_FINGERPRINT_BYTES + SHARED_SECRET_BYTES;
    private static final int REGISTRATION_TIMEOUT_MILLIS = 2000;
    private static final byte REGISTRATION_ACCEPTED = 1;

    private AgentLogin() {
    }

    public static void observe(Key key, byte[] plaintext, byte[] ciphertext) {
        if (!(key instanceof PublicKey) || !"RSA".equalsIgnoreCase(key.getAlgorithm())) {
            return;
        }

        if (
            plaintext == null ||
            plaintext.length != SHARED_SECRET_BYTES ||
            ciphertext == null ||
            ciphertext.length <= SHARED_SECRET_BYTES
        ) {
            return;
        }

        try {
            String configuredSocket = System.getProperty("m1tmc.agent.socket");
            Path socketPath;

            if (configuredSocket != null && !AgentRuntime.isBlank(configuredSocket)) {
                socketPath = Paths.get(configuredSocket);
            } else if (System.getProperty("os.name", "").startsWith("Windows")) {
                String applicationData = System.getenv("LOCALAPPDATA");

                if (applicationData == null || AgentRuntime.isBlank(applicationData)) {
                    throw new IOException("Set LOCALAPPDATA or -Dm1tmc.agent.socket");
                }

                socketPath = Paths.get(applicationData, "m1tmc", "run", "agent.sock");
            } else {
                String runtimeDirectory = System.getenv("XDG_RUNTIME_DIR");

                if (runtimeDirectory != null && !AgentRuntime.isBlank(runtimeDirectory)) {
                    socketPath = Paths.get(runtimeDirectory, "m1tmc-agent.sock");
                } else if (System.getProperty("os.name", "").startsWith("Mac")) {
                    String home = System.getenv("HOME");

                    if (home == null || AgentRuntime.isBlank(home) || !Paths.get(home).isAbsolute()) {
                        throw new IOException("Set HOME or -Dm1tmc.agent.socket");
                    }

                    socketPath = Paths.get(home, "Library", "Caches", "m1tmc", "agent.sock");
                } else {
                    throw new IOException("Set XDG_RUNTIME_DIR or -Dm1tmc.agent.socket");
                }
            }

            long processIdentifier = AgentRuntime.processId();
            byte[] ciphertextFingerprint = MessageDigest.getInstance("SHA-256").digest(ciphertext);

            ByteBuffer registration = ByteBuffer.allocate(REGISTRATION_BYTES);
            registration.put(new byte[] {'M', '1', 'K', '2'});
            registration.putLong(processIdentifier);
            registration.put(ciphertextFingerprint);
            registration.put(plaintext);
            registration.flip();

            ByteBuffer acknowledgement = LocalSocket.exchange(socketPath, registration, 1, REGISTRATION_TIMEOUT_MILLIS);

            if (acknowledgement.get(0) != REGISTRATION_ACCEPTED) {
                throw new IOException("Proxy rejected the login secret");
            }

            ClientInputCapture.login(ciphertextFingerprint, plaintext, socketPath);
            System.err.println("[m1tmc-agent] Login secret registered with m1tmc.");
        } catch (Exception exception) {
            System.err.println("[m1tmc-agent] Could not register login secret: " + exception.getMessage());
        }
    }
}
