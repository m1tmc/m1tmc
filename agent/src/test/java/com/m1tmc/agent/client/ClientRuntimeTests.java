// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.sun.tools.attach.VirtualMachine;
import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.ProtectionDomain;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.TimeUnit;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;

public final class ClientRuntimeTests {
    public static void main(String[] arguments) throws Exception {
        require(arguments.length == 2, "Expected running client PID and runtime-test agent JAR.");

        Path output = Files.createTempFile("m1tmc-runtime-test-", ".txt");

        try {
            VirtualMachine machine = VirtualMachine.attach(arguments[0]);

            try {
                machine.loadAgent(arguments[1], output.toString());
            } finally {
                machine.detach();
            }

            String result = Files.readString(output);

            require(!result.isBlank() && !result.startsWith("FAILED:"), result);

            System.out.println(result);
        } finally {
            String result = Files.readString(output);

            if (result.startsWith("FAILED:")) {
                System.err.println(result);
            }

            Files.delete(output);
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    private static Object captureField(String name) throws Exception {
        var field = ClientInputCapture.class.getDeclaredField(name);
        field.setAccessible(true);

        return field.get(null);
    }

    private static int captureReferences(byte[] bytes) {
        int[] count = {0};
        new ClassReader(bytes).accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public MethodVisitor visitMethod(int access, String method, String descriptor, String signature, String[] exceptions) {
                return new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public void visitLdcInsn(Object value) {
                        if (value.equals("com.m1tmc.agent.client.ClientInputCapture")) {
                            ++count[0];
                        }
                    }
                };
            }
        }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);

        return count[0];
    }

    private static String verify(Instrumentation instrumentation) throws Exception {
        ClassLoader loader = null;

        for (Class<?> type : instrumentation.getAllLoadedClasses()) {
            if (type.getName().equals("net.minecraft.client.main.Main")) {
                require(loader == null || loader == type.getClassLoader(), "Multiple game classloaders are ambiguous.");
                loader = type.getClassLoader();
            }
        }

        require(loader != null, "The real Minecraft client must have started before running this optional test.");

        String release = ClientMappingProvisioner.detectRelease(loader);
        FabricRuntime fabric = FabricRuntime.detect(loader, release);
        ClientMappings mappings = (ClientMappings)captureField("mappings");
        require(mappings != null && release.equals(captureField("release")), "Installed mappings must belong to the real client release.");

        Class<?> mouse = Class.forName(mappings.type("net.minecraft.client.MouseHandler"), false, loader);
        Class<?> listener = Class.forName(mappings.type("net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl"), false, loader);

        require(mouse.getClassLoader() == loader && listener.getClassLoader() == loader, "Hooks must belong to the actual game loader.");

        String mouseOwner = "net.minecraft.client.MouseHandler";
        mouse.getDeclaredMethod(mappings.member(mouseOwner, "onPress(long,int,int,int)"), long.class, int.class, int.class, int.class);
        mouse.getDeclaredMethod(mappings.member(mouseOwner, "turnPlayer(double)"), double.class);

        String listenerOwner = "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl";
        String disconnect = "onDisconnect(net.minecraft.network.DisconnectionDetails)";
        listener.getDeclaredMethod(mappings.member("net.minecraft.network.PacketListener", disconnect), MethodType.fromMethodDescriptorString(mappings.descriptor("net.minecraft.network.PacketListener", disconnect), loader).parameterArray());

        require(
            (boolean)captureField("mouseHook") &&
            (boolean)captureField("disconnectHook") &&
            !(boolean)captureField("accessFailed"),
            "Both real client classes must transform successfully before capture is available."
        );

        Map<String, byte[]> transformed = new HashMap<>();
        ClassFileTransformer observer = new ClassFileTransformer() {
            @Override
            public byte[] transform(ClassLoader candidate, String name, Class<?> type, ProtectionDomain domain, byte[] bytes) {
                if (type == mouse || type == listener) {
                    transformed.put(type.getName(), bytes.clone());
                }
                return null;
            }
        };

        int mouseMethods = mouse.getDeclaredMethods().length;
        int listenerMethods = listener.getDeclaredMethods().length;

        instrumentation.addTransformer(observer, true);

        try {
            instrumentation.retransformClasses(mouse, listener);
        } finally {
            instrumentation.removeTransformer(observer);
        }

        require(mouse.getDeclaredMethods().length == mouseMethods && listener.getDeclaredMethods().length == listenerMethods, "Retransformation must preserve the real client schema, including existing Mixin methods.");
        require(
            transformed.size() == 2 &&
            captureReferences(transformed.get(mouse.getName())) == 2 &&
            captureReferences(transformed.get(listener.getName())) == 1,
            "Post-Mixin JVM bytes must contain each capture callback exactly once after retransformation."
        );

        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5);

        while (
            captureField("access") == null &&
            !(boolean)captureField("accessFailed") &&
            System.nanoTime() < deadline
        ) {
            Thread.sleep(25);
        }

        require(captureField("access") != null && !(boolean)captureField("accessFailed"), "The real render loop must reach the agent owner and initialize the mapped camera accessors.");
        require(captureField("clientLoader") == loader, "Camera access must use the real game loader.");

        return "Real " + (fabric == null ? "vanilla" : "Fabric " + fabric.namespace) + " Minecraft " + release + ": mouse/disconnect hooks, mapped camera access and schema-preserving retransformation passed. No authenticated clicks tested.";
    }

    public static void agentmain(String output, Instrumentation instrumentation) throws Exception {
        try {
            Files.writeString(Path.of(output), verify(instrumentation));
        } catch (Throwable failure) {
            Files.writeString(Path.of(output), "FAILED: " + failure);
            throw failure;
        }
    }
}
