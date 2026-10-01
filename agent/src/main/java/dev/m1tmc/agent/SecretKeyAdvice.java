package dev.m1tmc.agent;

import net.bytebuddy.asm.Advice;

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

public final class SecretKeyAdvice {
    private SecretKeyAdvice() {}

    @Advice.OnMethodExit(suppress = Throwable.class)
    public static void onExit(@Advice.Argument(0) Key key, @Advice.Argument(1) byte[] plaintext, @Advice.Return byte[] ciphertext) {
        if (!(key instanceof PublicKey) || !"RSA".equalsIgnoreCase(key.getAlgorithm()) || plaintext == null || plaintext.length != 16 || ciphertext == null || ciphertext.length == 0) {
            return;
        }
        try {
            String configuredSocket = System.getProperty("m1tmc.agent.socket");
            Path socketPath;
            if (configuredSocket != null && !configuredSocket.isBlank()) {
                socketPath = Path.of(configuredSocket);
            } else {
                String runtimeDirectory = System.getenv("XDG_RUNTIME_DIR");
                if (runtimeDirectory == null || runtimeDirectory.isBlank()) {
                    throw new IOException("Set XDG_RUNTIME_DIR or -Dm1tmc.agent.socket");
                }
                socketPath = Path.of(runtimeDirectory, "m1tmc-agent.sock");
            }
            ByteBuffer message = ByteBuffer.allocate(60);
            message.put(new byte[]{'M', '1', 'K', '2'});
            message.putLong(ProcessHandle.current().pid());
            message.put(MessageDigest.getInstance("SHA-256").digest(ciphertext));
            message.put(plaintext);
            message.flip();
            ByteBuffer acknowledgement = ByteBuffer.allocate(1);
            long deadline = System.nanoTime() + 2_000_000_000L;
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
                        if (message.hasRemaining()) {
                            channel.write(message);
                        }
                        if (!message.hasRemaining() && channel.read(acknowledgement) < 0) {
                            throw new EOFException("Proxy closed before acknowledging the login secret");
                        }
                    }
                    if (!acknowledgement.hasRemaining()) {
                        break;
                    }
                    selection.interestOps(!connected ? SelectionKey.OP_CONNECT : message.hasRemaining() ? SelectionKey.OP_WRITE : SelectionKey.OP_READ);
                    long remaining = deadline - System.nanoTime();
                    if (remaining <= 0) {
                        throw new SocketTimeoutException("Agent registration timed out");
                    }
                    selector.select(Math.max(1, remaining / 1_000_000));
                    selector.selectedKeys().clear();
                }
            }
            if (acknowledgement.get(0) != 1) {
                throw new IOException("Proxy rejected the login secret");
            }
            System.err.println("[m1tmc-agent] Login secret registered with m1tmc.");
        } catch (Exception exception) {
            System.err.println("[m1tmc-agent] Could not register login secret: " + exception.getMessage());
        }
    }
}
