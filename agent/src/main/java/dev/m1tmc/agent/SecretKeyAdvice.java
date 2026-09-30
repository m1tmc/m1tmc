package dev.m1tmc.agent;

import net.bytebuddy.asm.Advice;

import javax.crypto.SecretKey;
import java.net.StandardProtocolFamily;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.SocketChannel;
import java.nio.file.Path;

public final class SecretKeyAdvice {
    private SecretKeyAdvice() {}

    @Advice.OnMethodExit
    public static void onExit(@Advice.Return SecretKey secretKey) {
        if (secretKey == null) {
            return;
        }

        byte[] encoded = secretKey.getEncoded();

        if (encoded == null || encoded.length != 16) {
            System.err.println("[m1tmc-agent] Unexpected AES key length: " + (encoded == null ? "null" : encoded.length));
            return;
        }

        String runtimeDirectory = System.getenv("XDG_RUNTIME_DIR");

        if (runtimeDirectory == null || runtimeDirectory.isBlank()) {
            System.err.println("[m1tmc-agent] XDG_RUNTIME_DIR is not set.");
            return;
        }

        try {
            Path socketPath = Path.of(runtimeDirectory, "m1tmc-agent.sock");

            UnixDomainSocketAddress address = UnixDomainSocketAddress.of(socketPath);

            ByteBuffer message = ByteBuffer.allocate(28);
            message.put(new byte[]{'M', '1', 'K', '1'});
            message.putLong(ProcessHandle.current().pid());
            message.put(encoded);
            message.flip();

            try (SocketChannel channel = SocketChannel.open(StandardProtocolFamily.UNIX)) {
                channel.connect(address);

                while (message.hasRemaining()) {
                    channel.write(message);
                }
            }

            System.err.println("[m1tmc-agent] Shared secret sent to m1tmc.");
        } catch (Exception exception) {
            System.err.println("[m1tmc-agent] Could not send shared secret to m1tmc: " + exception.getMessage());
        }
    }
}
