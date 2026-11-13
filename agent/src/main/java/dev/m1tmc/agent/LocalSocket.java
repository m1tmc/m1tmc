// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.IOException;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.net.ProtocolFamily;
import java.net.SocketAddress;
import java.net.StandardProtocolFamily;
import java.nio.channels.SocketChannel;
import java.nio.file.Path;
import org.newsclub.net.unix.AFUNIXSocketAddress;
import org.newsclub.net.unix.AFUNIXSocketChannel;

final class LocalSocket {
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

    private LocalSocket() {}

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
