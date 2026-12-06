// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import com.m1tmc.agent.client.ClientInputCapture;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.attribute.PosixFileAttributes;
import java.nio.file.attribute.PosixFilePermission;
import java.nio.file.attribute.UserPrincipal;
import java.security.Key;
import java.security.MessageDigest;
import java.security.PublicKey;
import java.util.Set;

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
            Path socketPath = socketPath();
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

    private static Path socketPath() throws IOException {
        String configured = System.getProperty("m1tmc.agent.socket");
        if (configured != null && !AgentRuntime.isBlank(configured)) {
            return Paths.get(configured);
        }

        String operatingSystem = System.getProperty("os.name", "");
        if (operatingSystem.startsWith("Windows")) {
            String applicationData = System.getenv("LOCALAPPDATA");
            if (applicationData == null || AgentRuntime.isBlank(applicationData)) {
                throw new IOException("Set LOCALAPPDATA or -Dm1tmc.agent.socket");
            }

            return Paths.get(applicationData, "m1tmc", "run", "agent.sock");
        }

        String runtime = System.getenv("XDG_RUNTIME_DIR");
        if (runtime != null) {
            Path directory = Paths.get(runtime);
            if (directory.isAbsolute() && (!operatingSystem.startsWith("Linux") || Files.isDirectory(directory))) {
                return directory.resolve("m1tmc-agent.sock");
            }
        }

        String home = System.getenv("HOME");
        if (home == null || !Paths.get(home).isAbsolute()) {
            throw new IOException("No default agent socket directory. Use a private runtime directory or set -Dm1tmc.agent.socket.");
        }

        if (operatingSystem.startsWith("Mac")) {
            return Paths.get(home, "Library", "Caches", "m1tmc", "agent.sock");
        }
        if (operatingSystem.startsWith("Linux")) {
            return linuxFallbackSocket(Paths.get(home));
        }

        throw new IOException("Set XDG_RUNTIME_DIR or -Dm1tmc.agent.socket");
    }

    private static Path linuxFallbackSocket(Path home) throws IOException {
        UserPrincipal user = home.getFileSystem().getUserPrincipalLookupService().lookupPrincipalByName(System.getProperty("user.name"));
        PosixFileAttributes homeAttributes = Files.readAttributes(home, PosixFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
        if (!homeAttributes.isDirectory() || !homeAttributes.owner().equals(user) ||
            homeAttributes.permissions().contains(PosixFilePermission.GROUP_WRITE) ||
            homeAttributes.permissions().contains(PosixFilePermission.OTHERS_WRITE)) {
            throw new IOException("The default agent socket needs a home directory owned by you and writable only by you.");
        }

        Path directory = home.resolve(".m1tmc-run");
        PosixFileAttributes attributes = Files.readAttributes(directory, PosixFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
        Set<PosixFilePermission> permissions = attributes.permissions();
        permissions.remove(PosixFilePermission.OWNER_READ);
        permissions.remove(PosixFilePermission.OWNER_WRITE);
        permissions.remove(PosixFilePermission.OWNER_EXECUTE);
        if (!attributes.isDirectory() || !attributes.owner().equals(user) || !permissions.isEmpty()) {
            throw new IOException("The default agent socket directory must be private and owned by you.");
        }

        return directory.resolve("agent.sock");
    }
}
