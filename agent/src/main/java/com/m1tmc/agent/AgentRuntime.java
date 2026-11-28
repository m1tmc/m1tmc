// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.management.ManagementFactory;

public final class AgentRuntime {
    private AgentRuntime() {
    }

    public static byte[] read(InputStream input, int limit) throws IOException {
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        byte[] buffer = new byte[Math.min(limit + 1, 65536)];
        int count;

        while ((count = input.read(buffer)) >= 0) {
            if (output.size() + count > limit) {
                throw new IOException("Minecraft artifact exceeds its size limit");
            }

            output.write(buffer, 0, count);
        }

        return output.toByteArray();
    }

    public static String hex(byte[] bytes) {
        char[] digits = "0123456789abcdef".toCharArray();
        char[] result = new char[bytes.length * 2];

        for (int index = 0; index < bytes.length; ++index) {
            int value = bytes[index] & 0xff;
            result[index * 2] = digits[value >>> 4];
            result[index * 2 + 1] = digits[value & 15];
        }

        return new String(result);
    }

    public static boolean isBlank(String value) {
        return value.codePoints().allMatch(Character::isWhitespace);
    }

    static long processId() throws ReflectiveOperationException, IOException {
        try {
            Class<?> api = Class.forName("java.lang.ProcessHandle");
            Object current = api.getMethod("current").invoke(null);

            return (Long)api.getMethod("pid").invoke(current);
        } catch (ClassNotFoundException java8) {
            String name = ManagementFactory.getRuntimeMXBean().getName();
            int separator = name.indexOf('@');

            if (separator > 0) {
                try {
                    long pid = Long.parseLong(name.substring(0, separator));

                    if (pid > 0) {
                        return pid;
                    }
                } catch (NumberFormatException invalid) {
                    throw new IOException("JVM does not expose a valid process identifier", invalid);
                }
            }

            throw new IOException("JVM does not expose a process identifier");
        }
    }
}
