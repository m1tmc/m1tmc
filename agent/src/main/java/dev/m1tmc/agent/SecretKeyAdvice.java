// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.EOFException;
import java.io.IOException;
import java.net.SocketTimeoutException;
import java.net.StandardProtocolFamily;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.SocketChannel;
import java.nio.file.Path;
import java.security.Key;
import java.security.MessageDigest;
import java.security.PublicKey;
import java.util.concurrent.TimeUnit;
import net.bytebuddy.asm.Advice;

public final class SecretKeyAdvice {
    private static final int SHARED_SECRET_BYTES = 16;
    private static final int REGISTRATION_HEADER_BYTES = 4;
    private static final int CIPHERTEXT_FINGERPRINT_BYTES = 32;
    private static final int REGISTRATION_BYTES = REGISTRATION_HEADER_BYTES + Long.BYTES + CIPHERTEXT_FINGERPRINT_BYTES + SHARED_SECRET_BYTES;
    private static final int REGISTRATION_TIMEOUT_SECONDS = 2;
    private static final byte REGISTRATION_ACCEPTED = 1;

    private SecretKeyAdvice() {}

    @Advice.OnMethodExit(suppress = Throwable.class)
    public static void onExit(@Advice.Argument(0) Key key, @Advice.Argument(1) byte[] plaintext, @Advice.Return byte[] ciphertext) {
        if (!(key instanceof PublicKey) || !"RSA".equalsIgnoreCase(key.getAlgorithm())) {
            return;
        }
        if (plaintext == null || plaintext.length != SHARED_SECRET_BYTES || ciphertext == null || ciphertext.length <= SHARED_SECRET_BYTES) {
            return;
        }
        try {
            String configuredSocket = System.getProperty("m1tmc.agent.socket");
            Path socketPath;
            if (configuredSocket != null && !configuredSocket.isBlank()) {
                socketPath = Path.of(configuredSocket);
            } else if (System.getProperty("os.name", "").startsWith("Windows")) {
                String applicationData = System.getenv("LOCALAPPDATA");
                if (applicationData == null || applicationData.isBlank()) {
                    throw new IOException("Set LOCALAPPDATA or -Dm1tmc.agent.socket");
                }
                socketPath = Path.of(applicationData, "m1tmc", "run", "agent.sock");
            } else {
                String runtimeDirectory = System.getenv("XDG_RUNTIME_DIR");
                if (runtimeDirectory == null || runtimeDirectory.isBlank()) {
                    throw new IOException("Set XDG_RUNTIME_DIR or -Dm1tmc.agent.socket");
                }
                socketPath = Path.of(runtimeDirectory, "m1tmc-agent.sock");
            }
            long processIdentifier = ProcessHandle.current().pid();
            byte[] ciphertextFingerprint = MessageDigest.getInstance("SHA-256").digest(ciphertext);
            ByteBuffer registration = ByteBuffer.allocate(REGISTRATION_BYTES);
            registration.put(new byte[] {'M', '1', 'K', '2'});
            registration.putLong(processIdentifier);
            registration.put(ciphertextFingerprint);
            registration.put(plaintext);
            registration.flip();

            ByteBuffer acknowledgement = ByteBuffer.allocate(1);
            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(REGISTRATION_TIMEOUT_SECONDS);
            try (SocketChannel channel = SocketChannel.open(StandardProtocolFamily.UNIX); Selector selector = Selector.open()) {
                channel.configureBlocking(false);
                boolean connected = channel.connect(UnixDomainSocketAddress.of(socketPath));
                SelectionKey selection = channel.register(selector, connected ? SelectionKey.OP_WRITE : SelectionKey.OP_CONNECT);
                while (acknowledgement.hasRemaining()) {
                    if (System.nanoTime() - deadline >= 0) {
                        throw new SocketTimeoutException("Agent registration timed out");
                    }
                    if (!connected) {
                        connected = channel.finishConnect();
                    }
                    if (connected) {
                        if (registration.hasRemaining()) {
                            channel.write(registration);
                        }
                        if (!registration.hasRemaining() && channel.read(acknowledgement) < 0) {
                            throw new EOFException("Proxy closed before acknowledging the login secret");
                        }
                    }
                    if (!acknowledgement.hasRemaining()) {
                        break;
                    }
                    int nextOperation = SelectionKey.OP_READ;
                    if (!connected) {
                        nextOperation = SelectionKey.OP_CONNECT;
                    } else if (registration.hasRemaining()) {
                        nextOperation = SelectionKey.OP_WRITE;
                    }
                    selection.interestOps(nextOperation);
                    long remaining = deadline - System.nanoTime();
                    if (remaining <= 0) {
                        throw new SocketTimeoutException("Agent registration timed out");
                    }
                    long waitMilliseconds = Math.max(1, TimeUnit.NANOSECONDS.toMillis(remaining));
                    selector.select(waitMilliseconds);
                    selector.selectedKeys().clear();
                }
            }
            if (acknowledgement.get(0) != REGISTRATION_ACCEPTED) {
                throw new IOException("Proxy rejected the login secret");
            }
            ClassLoader.getSystemClassLoader().loadClass("dev.m1tmc.agent.ClientInputCapture")
                .getMethod("login", byte[].class, byte[].class, Path.class)
                .invoke(null, ciphertextFingerprint, plaintext, socketPath);
            System.err.println("[m1tmc-agent] Login secret registered with m1tmc.");
        } catch (Exception exception) {
            System.err.println("[m1tmc-agent] Could not register login secret: " + exception.getMessage());
        }
    }
}
