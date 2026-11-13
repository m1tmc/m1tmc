// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.IOException;
import java.lang.reflect.InvocationTargetException;
import java.net.ProtocolFamily;
import java.net.SocketAddress;
import java.net.StandardProtocolFamily;
import java.nio.channels.ServerSocketChannel;
import java.nio.file.Path;
import org.newsclub.net.unix.AFUNIXServerSocketChannel;

public final class TestSockets {
    private TestSockets() {}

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

    public static SocketAddress address(Path path) throws IOException {
        return LocalSocket.address(path);
    }
}
