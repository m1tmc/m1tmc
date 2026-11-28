// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import java.io.IOException;
import java.lang.reflect.InvocationTargetException;
import java.net.ProtocolFamily;
import java.net.SocketAddress;
import java.net.StandardProtocolFamily;
import java.nio.ByteBuffer;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.file.Path;
import org.newsclub.net.unix.AFUNIXServerSocketChannel;

public final class TestSockets {
    private TestSockets() {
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

            ByteBuffer accepted = ByteBuffer.wrap(new byte[] {1});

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

    public static SocketAddress address(Path path) throws IOException {
        return LocalSocket.address(path);
    }
}
