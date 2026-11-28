// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import java.io.EOFException;
import java.io.IOException;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.net.ProtocolFamily;
import java.net.SocketAddress;
import java.net.SocketTimeoutException;
import java.net.StandardProtocolFamily;
import java.nio.ByteBuffer;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.SocketChannel;
import java.nio.file.Path;
import java.util.concurrent.TimeUnit;
import org.newsclub.net.unix.AFUNIXSocketAddress;
import org.newsclub.net.unix.AFUNIXSocketChannel;

public final class LocalSocket {
    private static final Method JDK_OPEN;
    private static final Method JDK_ADDRESS;

    static {
        Method open = null;
        Method address = null;

        try {
            address = Class.forName("java.net.UnixDomainSocketAddress").getMethod("of", Path.class);
            open = SocketChannel.class.getMethod("open", ProtocolFamily.class);
        } catch (ClassNotFoundException | NoSuchMethodException olderJdk) {
            address = null;
            open = null;
        }

        JDK_OPEN = open;
        JDK_ADDRESS = address;
    }

    private LocalSocket() {
    }

    static SocketChannel open() throws IOException {
        if (JDK_OPEN == null) {
            return AFUNIXSocketChannel.open();
        }

        return (SocketChannel)invoke(JDK_OPEN, StandardProtocolFamily.valueOf("UNIX"));
    }

    static SocketAddress address(Path path) throws IOException {
        if (JDK_ADDRESS == null) {
            return AFUNIXSocketAddress.of(path);
        }

        return (SocketAddress)invoke(JDK_ADDRESS, path);
    }

    public static ByteBuffer exchange(Path socket, ByteBuffer message, int responseBytes, long timeoutMillis) throws IOException {
        ByteBuffer response = ByteBuffer.allocate(responseBytes);
        long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeoutMillis);

        try (SocketChannel channel = open(); Selector selector = channel.provider().openSelector()) {
            channel.configureBlocking(false);
            boolean connected = channel.connect(address(socket));
            SelectionKey key = channel.register(selector, connected ? SelectionKey.OP_WRITE : SelectionKey.OP_CONNECT);

            while (response.hasRemaining()) {
                if (System.nanoTime() - deadline >= 0) {
                    throw new SocketTimeoutException("Agent socket exchange timed out");
                }

                if (!connected) {
                    connected = channel.finishConnect();
                }

                if (connected) {
                    if (message.hasRemaining()) {
                        channel.write(message);
                    }

                    if (!message.hasRemaining() && channel.read(response) < 0) {
                        throw new EOFException("Agent socket closed before replying");
                    }
                }

                if (!response.hasRemaining()) {
                    break;
                }

                int interest;

                if (!connected) {
                    interest = SelectionKey.OP_CONNECT;
                } else if (message.hasRemaining()) {
                    interest = SelectionKey.OP_WRITE;
                } else {
                    interest = SelectionKey.OP_READ;
                }

                key.interestOps(interest);
                long remaining = deadline - System.nanoTime();

                if (remaining <= 0) {
                    throw new SocketTimeoutException("Agent socket exchange timed out");
                }

                selector.select(Math.max(1, TimeUnit.NANOSECONDS.toMillis(remaining)));
                selector.selectedKeys().clear();
            }
        }

        response.flip();

        return response;
    }

    private static Object invoke(Method method, Object argument) throws IOException {
        try {
            return method.invoke(null, argument);
        } catch (IllegalAccessException failure) {
            throw new IOException("JDK local socket API is inaccessible", failure);
        } catch (InvocationTargetException failure) {
            Throwable cause = failure.getCause();

            if (cause instanceof IOException) {
                throw (IOException)cause;
            }

            throw new IOException("JDK local socket is unavailable", cause);
        }
    }
}
