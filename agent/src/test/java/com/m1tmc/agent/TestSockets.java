// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import java.io.IOException;
import java.lang.reflect.InvocationTargetException;
import java.net.ProtocolFamily;
import java.net.StandardProtocolFamily;
import java.nio.ByteBuffer;
import java.util.function.LongPredicate;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.attribute.PosixFilePermissions;
import java.util.LinkedHashSet;
import java.util.Set;
import org.newsclub.net.unix.AFUNIXServerSocketChannel;

public final class TestSockets {
    static final int PORTABLE_PATH_BYTES = 103;

    private TestSockets() {
    }

    public static Path createDirectory(String socketName) throws IOException {
        return createDirectory(Paths.get(System.getProperty("java.io.tmpdir")), socketName);
    }

    static Path createDirectory(Path preferred, String socketName) throws IOException {
        boolean windows = System.getProperty("os.name", "").startsWith("Windows");
        Set<Path> parents = new LinkedHashSet<>();
        parents.add(preferred.toAbsolutePath());

        if (windows) {
            for (String variable : new String[] {"TEMP", "TMP"}) {
                String value = System.getenv(variable);
                if (value != null && !value.isEmpty()) {
                    parents.add(Paths.get(value).toAbsolutePath());
                }
            }
        } else {
            parents.add(Paths.get("/tmp"));
        }

        StringBuilder rejected = new StringBuilder();

        for (Path parent : parents) {
            if (!Files.isDirectory(parent)) {
                continue;
            }

            Path directory = windows ? Files.createTempDirectory(parent, "m1-") :
                Files.createTempDirectory(parent, "m1-", PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rwx------")));
            Path socket = directory.resolve(socketName);
            int bytes = LocalSocket.pathnameBytes(socket);

            if (bytes <= PORTABLE_PATH_BYTES) {
                return directory;
            }

            Files.delete(directory);
            rejected.append("\n").append(socket).append(" (").append(bytes).append(" bytes)");
        }

        throw new IOException("Set -Djava.io.tmpdir to a short, writable temporary directory. " +
            "Test socket paths must fit in " + PORTABLE_PATH_BYTES + " bytes. Tried parents " + parents + rejected);
    }

    public static void bind(ServerSocketChannel server, Path socket) throws IOException {
        System.out.println("Binding test socket " + socket + " (" + LocalSocket.pathnameBytes(socket) + " bytes, java.io.tmpdir=" +
            System.getProperty("java.io.tmpdir") + ", TMPDIR=" + System.getenv("TMPDIR") + ")");
        server.bind(LocalSocket.address(socket));
    }

    public static ServerSocketChannel open() throws IOException {
        try {
            return (ServerSocketChannel)ServerSocketChannel.class.getMethod("open", ProtocolFamily.class)
                .invoke(null, StandardProtocolFamily.valueOf("UNIX"));
        } catch (NoSuchMethodException java8) {
            return AFUNIXServerSocketChannel.open();
        } catch (IllegalAccessException | InvocationTargetException failure) {
            throw new IOException("Test server could not open its local socket", failure);
        }
    }

    public static boolean readInput(SocketChannel channel, ByteBuffer input) throws IOException {
        return readInput(channel, input, flags -> true);
    }

    public static boolean readInput(SocketChannel channel, ByteBuffer input, LongPredicate acceptStatus) throws IOException {
        ByteBuffer header = ByteBuffer.allocate(4);

        while (header.hasRemaining() && channel.read(header) >= 0) {
        }

        if (header.hasRemaining()) {
            throw new IOException("Incomplete fixture input header");
        }

        if (header.get(2) == 'S' && header.get(3) == '1') {
            ByteBuffer status = ByteBuffer.allocate(124);
            status.put(header.array());

            while (status.hasRemaining() && channel.read(status) >= 0) {
            }

            if (status.hasRemaining()) {
                throw new IOException("Incomplete fixture capability status");
            }

            ByteBuffer accepted = ByteBuffer.wrap(new byte[] {(byte)(acceptStatus.test(status.getLong(76)) ? 1 : 0)});

            while (accepted.hasRemaining()) {
                channel.write(accepted);
            }

            return false;
        }

        if (header.get(2) == 'I' && header.get(3) == '2' && input.capacity() == 260) {
            ByteBuffer heartbeat = ByteBuffer.allocate(196);
            heartbeat.put(header.array());

            while (heartbeat.hasRemaining() && channel.read(heartbeat) >= 0) {
            }

            ByteBuffer idle = ByteBuffer.allocate(16);

            while (idle.hasRemaining()) {
                channel.write(idle);
            }

            return false;
        }

        input.put(header.array());

        while (input.hasRemaining() && channel.read(input) >= 0) {
        }

        return true;
    }

}
