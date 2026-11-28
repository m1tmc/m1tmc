// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.AgentRuntime;
import java.io.IOException;
import java.io.InputStream;

public final class ClientClassLoaderTests {
    public static void main(String[] arguments) throws Exception {
        ClassLoader loader = new ClassLoader(ClassLoader.getSystemClassLoader()) {
            @Override
            protected Class<?> loadClass(String name, boolean resolve) throws ClassNotFoundException {
                if (name.equals("com.m1tmc.agent.client.ClientInputCapture")) {
                    throw new ClassNotFoundException("The game cannot load the agent implementation directly");
                }

                if (!name.startsWith("com.m1tmc.agent.client.ClientInputTests")) {
                    return super.loadClass(name, resolve);
                }

                synchronized (getClassLoadingLock(name)) {
                    Class<?> type = findLoadedClass(name);

                    if (type == null) {
                        try (InputStream input = getParent().getResourceAsStream(name.replace('.', '/') + ".class")) {
                            if (input == null) {
                                throw new ClassNotFoundException(name);
                            }

                            byte[] bytes = AgentRuntime.read(input, 1024 * 1024);
                            type = defineClass(name, bytes, 0, bytes.length);
                        } catch (IOException failure) {
                            throw new ClassNotFoundException(name, failure);
                        }
                    }

                    if (resolve) {
                        resolveClass(type);
                    }

                    return type;
                }
            }
        };

        boolean isolated = false;

        try {
            loader.loadClass(ClientInputCapture.class.getName());
        } catch (ClassNotFoundException expected) {
            isolated = true;
        }

        if (!isolated) {
            throw new AssertionError("The fixture must reject direct agent access.");
        }

        Thread installer = new Thread(() -> {
            try {
                ClientMappingProvisioner.Resolved resolved = ClientInputTestAgent.resolver.resolve(loader);
                ClientInstrumentation.install(ClientInputTestAgent.instrumentation, resolved, loader);
            } catch (Exception failure) {
                throw new AssertionError("Isolated input instrumentation failed", failure);
            }
        }, "m1tmc-isolated-input-test");
        installer.setDaemon(true);
        installer.start();

        Class<?> suite = loader.loadClass("com.m1tmc.agent.client.ClientInputTests");
        if (suite.getClassLoader() != loader) {
            throw new AssertionError("The input suite must execute in the isolated game loader.");
        }

        suite.getMethod("main", String[].class).invoke(null, (Object)new String[0]);

        System.out.println("Isolated classloader: real capture worker, camera, suppression, disarm and stale-control tests passed.");
    }
}
