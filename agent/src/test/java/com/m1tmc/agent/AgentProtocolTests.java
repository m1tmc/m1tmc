// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent;

import com.m1tmc.agent.client.ClientInputTestAgent;
import com.m1tmc.agent.client.ClientMappingProvisioner;
import com.m1tmc.agent.fixture.IsolatedEncryption;
import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.PrintStream;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.attribute.PosixFilePermissions;
import java.security.Key;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Collections;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.stream.Stream;
import javax.crypto.Cipher;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.dynamic.loading.ClassLoadingStrategy;

public final class AgentProtocolTests {
    private static final int SHARED_SECRET_BYTES = 16;
    private static final int TEST_RSA_KEY_BITS = 1024;
    private static final int REGISTRATION_BYTES = 60;
    private static final int PROCESS_IDENTIFIER_OFFSET = 4;
    private static final int FINGERPRINT_OFFSET = 12;
    private static final int SHARED_SECRET_OFFSET = 44;

    public static void main(String[] arguments) throws Exception {
        testMatcher();

        Method encrypt = EncryptionFixture.class.getMethod("encrypt", Key.class, byte[].class);
        Method isolated = isolatedEncryptionMethod();

        if (arguments.length == 1 && arguments[0].equals("--attach")) {
            Path directory = Files.createTempDirectory("m1tmc-attach-");
            Path cache = directory.resolve("cache");
            CountDownLatch resolving = new CountDownLatch(1);
            try {
                M1tmcAgent.install(ClientInputTestAgent.instrumentation, new ClientMappingProvisioner(cache, (uri, limit) -> {
                    resolving.countDown();
                    throw new UnsupportedOperationException("No Minecraft runtime in the attachment fixture");
                }));
                require(resolving.await(3, TimeUnit.SECONDS), "Attachment must start mapping discovery.");
            } finally {
                Files.deleteIfExists(cache);
                Files.delete(directory);
            }
        }

        KeyPair keys = keyPair();

        testInstrumentationAndFailureIsolation(encrypt, keys);

        if (arguments.length == 2 && arguments[0].equals("--native-receiver")) {
            testNativeReceiver(encrypt, keys, arguments[1], false);
        } else if (arguments.length == 2 && arguments[0].equals("--native-default-receiver")) {
            String os = System.getProperty("os.name", "");
            require(os.startsWith("Windows") || os.startsWith("Mac") || os.startsWith("Linux"), "The default endpoint fixture requires Windows, macOS or Linux.");
            testNativeReceiver(encrypt, keys, arguments[1], true);
        } else if (arguments.length == 0 || !arguments[0].equals("--without-sockets")) {
            testSocketPathBudget();
            testWireProtocolAndAcknowledgement(encrypt, keys, (byte)1);
            testWireProtocolAndAcknowledgement(encrypt, keys, (byte)0);
            testWireProtocolAndAcknowledgement(encrypt, keys, (byte)-1);
            testWireProtocolAndAcknowledgement(encrypt, keys, (byte)-2);
            testConcurrentRegistrations(encrypt, keys);
            testWireProtocolAndAcknowledgement(isolated, keys, (byte)1);
        }

        System.out.println("Agent protocol tests passed.");
    }

    private AgentProtocolTests() {
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    private static KeyPair keyPair() throws Exception {
        KeyPairGenerator generator = KeyPairGenerator.getInstance("RSA");
        generator.initialize(TEST_RSA_KEY_BITS);

        return generator.generateKeyPair();
    }

    private static void testMatcher() {
        for (Method method : EncryptionFixture.class.getDeclaredMethods()) {
            boolean expected = method.getParameterCount() == 2;

            require(M1tmcAgent.secretEncryptionMethods().matches(new MethodDescription.ForLoadedMethod(method)) == expected, "Encryption matcher selected the wrong method: " + method);
        }
    }

    private static void testInstrumentationAndFailureIsolation(Method encrypt, KeyPair keys) throws Exception {
        String previous = System.getProperty("m1tmc.agent.socket");
        Path missingDirectory = TestSockets.createDirectory("missing.sock");
        Path missingSocket = missingDirectory.resolve("missing.sock");

        System.setProperty("m1tmc.agent.socket", missingSocket.toString());

        PrintStream originalError = System.err;
        ByteArrayOutputStream output = new ByteArrayOutputStream();

        try (PrintStream capture = new PrintStream(output)) {
            System.setErr(capture);

            byte[] token = {1, 2, 3, 4};

            encrypt.invoke(null, keys.getPublic(), token);

            require(output.size() == 0, "Verify-token encryption must not publish a secret.");

            byte[] secret = new byte[SHARED_SECRET_BYTES];
            Arrays.fill(secret, (byte)0xA5);

            byte[] result = (byte[])encrypt.invoke(null, keys.getPublic(), secret);

            Cipher decrypt = Cipher.getInstance("RSA/ECB/PKCS1Padding");
            decrypt.init(Cipher.DECRYPT_MODE, keys.getPrivate());

            require(Arrays.equals(decrypt.doFinal(result), secret), "Agent failures must not alter the encrypted login bytes.");

            long failures = Arrays.stream(output.toString().split("\\R")).filter(line -> line.contains("Could not register login secret")).count();

            require(failures == 1, "One encryption must attempt exactly one registration; received " + failures + " failure diagnostics.");
        } finally {
            System.setErr(originalError);
            Files.delete(missingDirectory);
            restoreSocketProperty(previous);
        }
    }

    private static void restoreSocketProperty(String previous) {
        if (previous == null) {
            System.clearProperty("m1tmc.agent.socket");
        } else {
            System.setProperty("m1tmc.agent.socket", previous);
        }
    }

    private static Method isolatedEncryptionMethod() throws Exception {
        Class<?> type = new ByteBuddy().redefine(IsolatedEncryption.class)
            .make()
            .load(ClassLoader.getSystemClassLoader().getParent(), ClassLoadingStrategy.Default.WRAPPER)
            .getLoaded();

        return type.getMethod("encrypt", Key.class, byte[].class);
    }

    private static byte[] readRegistration(SocketChannel connection, String incompleteMessage) throws IOException {
        ByteBuffer message = ByteBuffer.allocate(REGISTRATION_BYTES);

        while (message.hasRemaining()) {
            if (connection.read(message) < 0) {
                throw new AssertionError(incompleteMessage);
            }
        }

        return message.array();
    }

    private static void acknowledgeRegistration(SocketChannel connection, byte acknowledgement) throws IOException {
        ByteBuffer reply = ByteBuffer.wrap(new byte[] {acknowledgement});

        while (reply.hasRemaining()) {
            connection.write(reply);
        }
    }

    private static void testSocketPathBudget() throws IOException {
        String socketName = "agent.sock";
        Path multibyte = Paths.get(String.join("", Collections.nCopies(40, "\u754c")) + ".sock");
        require(multibyte.toString().length() < TestSockets.PORTABLE_PATH_BYTES &&
            LocalSocket.pathnameBytes(multibyte) > TestSockets.PORTABLE_PATH_BYTES,
            "The pathname budget must count encoded bytes, including multibyte characters.");

        Path root = TestSockets.createDirectory(socketName);
        Path preferred = root.resolve(String.join("", Collections.nCopies(112, "x")));

        try {
            Files.createDirectory(preferred);
            Path oversized = preferred.resolve(socketName);

            try {
                LocalSocket.exchange(oversized, ByteBuffer.allocate(0), 1, 2000);
                throw new AssertionError("An oversized agent socket path must fail.");
            } catch (IOException failure) {
                require(failure.getMessage().contains("-Dm1tmc.agent.socket") &&
                    failure.getMessage().contains(LocalSocket.pathnameBytes(oversized) + " bytes"),
                    "The oversized agent endpoint must report its byte length and how to set a shorter path. Got " + failure);
            }

            Path first = TestSockets.createDirectory(preferred, socketName);
            Path firstSocket = first.resolve(socketName);

            try (ServerSocketChannel firstServer = TestSockets.open()) {
                TestSockets.bind(firstServer, firstSocket);
                Path second = TestSockets.createDirectory(preferred, socketName);
                Path secondSocket = second.resolve(socketName);

                try (ServerSocketChannel secondServer = TestSockets.open()) {
                    TestSockets.bind(secondServer, secondSocket);
                    require(!first.equals(second), "Repeated fixture creation must isolate active sockets.");

                    for (Path socket : Arrays.asList(firstSocket, secondSocket)) {
                        require(LocalSocket.pathnameBytes(socket) <= TestSockets.PORTABLE_PATH_BYTES, "The bound endpoint must fit the Darwin pathname budget.");
                        if (Files.getFileStore(socket.getParent()).supportsFileAttributeView("posix")) {
                            require(Files.getPosixFilePermissions(socket.getParent()).equals(PosixFilePermissions.fromString("rwx------")),
                                "POSIX socket fixture directories must be accessible only to their owner.");
                        }
                    }
                } finally {
                    Files.deleteIfExists(secondSocket);
                    Files.delete(second);
                }
            } finally {
                Files.deleteIfExists(firstSocket);
                Files.delete(first);
            }

            try (Stream<Path> entries = Files.list(preferred)) {
                require(!entries.findAny().isPresent(), "Rejected temporary socket directories must be removed.");
            }
        } finally {
            Files.deleteIfExists(preferred);
            Files.delete(root);
        }
    }

    private static void testWireProtocolAndAcknowledgement(Method encrypt, KeyPair keys, byte acknowledgement) throws Exception {
        Path directory = TestSockets.createDirectory("agent.sock");
        Path socketPath = directory.resolve("agent.sock");
        String previous = System.getProperty("m1tmc.agent.socket");

        System.setProperty("m1tmc.agent.socket", socketPath.toString());

        ExecutorService executor = Executors.newFixedThreadPool(2);
        CompletableFuture<byte[]> received = new CompletableFuture<>();
        CompletableFuture<Void> releaseAcknowledgement = new CompletableFuture<>();

        try (ServerSocketChannel server = TestSockets.open()) {
            TestSockets.bind(server, socketPath);

            Future<?> serverTask = executor.submit(() -> {
                try (SocketChannel connection = server.accept()) {
                    byte[] message = readRegistration(connection, "Incomplete agent message");
                    received.complete(message);

                    releaseAcknowledgement.get(3, TimeUnit.SECONDS);

                    if (acknowledgement == -1) {
                        require(connection.read(ByteBuffer.allocate(1)) < 0, "Agent must close when acknowledgement times out.");
                    } else if (acknowledgement >= 0) {
                        acknowledgeRegistration(connection, acknowledgement);
                    }
                } catch (Exception exception) {
                    received.completeExceptionally(exception);
                    throw new RuntimeException(exception);
                }
            });

            byte[] secret = new byte[SHARED_SECRET_BYTES];
            Arrays.fill(secret, (byte)0x5A);

            Future<byte[]> encrypted = executor.submit(() -> (byte[])encrypt.invoke(null, keys.getPublic(), secret));

            byte[] message = received.get(3, TimeUnit.SECONDS);

            require(!encrypted.isDone(), "Login must wait until the proxy acknowledges registration.");

            releaseAcknowledgement.complete(null);

            byte[] ciphertext = encrypted.get(3, TimeUnit.SECONDS);
            serverTask.get(3, TimeUnit.SECONDS);

            require(
                Arrays.equals(Arrays.copyOfRange(message, 0, PROCESS_IDENTIFIER_OFFSET), new byte[] {'M', '1', 'K', '2'}), "Agent protocol must be versioned.");
            require(ByteBuffer.wrap(message).getLong(PROCESS_IDENTIFIER_OFFSET) == AgentRuntime.processId(), "Agent PID must use big-endian encoding.");

            require(
                Arrays.equals(Arrays.copyOfRange(message, FINGERPRINT_OFFSET, SHARED_SECRET_OFFSET), MessageDigest.getInstance("SHA-256").digest(ciphertext)),
                "Fingerprint must identify the actual RSA ciphertext.");

            require(
                Arrays.equals(Arrays.copyOfRange(message, SHARED_SECRET_OFFSET, REGISTRATION_BYTES), secret), "Agent message must preserve the AES secret.");

            Cipher decrypt = Cipher.getInstance("RSA/ECB/PKCS1Padding");
            decrypt.init(Cipher.DECRYPT_MODE, keys.getPrivate());

            require(Arrays.equals(decrypt.doFinal(ciphertext), secret), "Acknowledgement outcome must not modify the Minecraft packet.");
        } finally {
            releaseAcknowledgement.complete(null);
            executor.shutdownNow();
            executor.awaitTermination(4, TimeUnit.SECONDS);

            Files.deleteIfExists(socketPath);
            Files.delete(directory);
            restoreSocketProperty(previous);
        }
    }

    private static void testConcurrentRegistrations(Method encrypt, KeyPair keys) throws Exception {
        Path directory = TestSockets.createDirectory("agent.sock");
        Path socketPath = directory.resolve("agent.sock");
        String previous = System.getProperty("m1tmc.agent.socket");

        System.setProperty("m1tmc.agent.socket", socketPath.toString());

        ExecutorService executor = Executors.newFixedThreadPool(3);
        CompletableFuture<byte[][]> received = new CompletableFuture<>();
        CompletableFuture<Void> releaseAcknowledgements = new CompletableFuture<>();

        try (ServerSocketChannel server = TestSockets.open()) {
            TestSockets.bind(server, socketPath);

            Future<?> serverTask = executor.submit(() -> {
                SocketChannel[] connections = new SocketChannel[2];

                try {
                    byte[][] messages = new byte[2][];

                    for (int index = 0; index < connections.length; ++index) {
                        connections[index] = server.accept();
                        messages[index] = readRegistration(connections[index], "Incomplete concurrent registration");
                    }

                    received.complete(messages);

                    releaseAcknowledgements.get(3, TimeUnit.SECONDS);

                    for (int index = connections.length - 1; index >= 0; --index) {
                        acknowledgeRegistration(connections[index], (byte)1);
                    }
                } catch (Exception exception) {
                    received.completeExceptionally(exception);
                    throw new RuntimeException(exception);
                } finally {
                    for (SocketChannel connection : connections) {
                        if (connection != null) {
                            try {
                                connection.close();
                            } catch (IOException exception) {
                                throw new RuntimeException(exception);
                            }
                        }
                    }
                }
            });
            byte[] firstSecret = new byte[SHARED_SECRET_BYTES];
            byte[] secondSecret = new byte[SHARED_SECRET_BYTES];
            Arrays.fill(firstSecret, (byte)0x11);
            Arrays.fill(secondSecret, (byte)0x22);

            Future<byte[]> first = executor.submit(() -> (byte[])encrypt.invoke(null, keys.getPublic(), firstSecret));
            Future<byte[]> second = executor.submit(() -> (byte[])encrypt.invoke(null, keys.getPublic(), secondSecret));

            byte[][] messages = received.get(3, TimeUnit.SECONDS);

            require(!first.isDone() && !second.isDone(), "Both logins must await their own acknowledgement.");

            releaseAcknowledgements.complete(null);

            byte[][] ciphertexts = {first.get(3, TimeUnit.SECONDS), second.get(3, TimeUnit.SECONDS)};
            byte[][] secrets = {firstSecret, secondSecret};
            serverTask.get(3, TimeUnit.SECONDS);

            for (int index = 0; index < ciphertexts.length; ++index) {
                byte[] fingerprint = MessageDigest.getInstance("SHA-256").digest(ciphertexts[index]);
                int matches = 0;

                for (byte[] message : messages) {
                    require(ByteBuffer.wrap(message).getLong(PROCESS_IDENTIFIER_OFFSET) == AgentRuntime.processId(), "Concurrent registrations must retain their shared JVM PID.");

                    if (Arrays.equals(Arrays.copyOfRange(message, FINGERPRINT_OFFSET, SHARED_SECRET_OFFSET), fingerprint)) {
                        require(Arrays.equals(Arrays.copyOfRange(message, SHARED_SECRET_OFFSET, REGISTRATION_BYTES), secrets[index]), "Concurrent logins must not exchange secrets.");
                        ++matches;
                    }
                }

                require(matches == 1, "Each ciphertext must identify exactly one registration.");

                Cipher decrypt = Cipher.getInstance("RSA/ECB/PKCS1Padding");
                decrypt.init(Cipher.DECRYPT_MODE, keys.getPrivate());

                require(Arrays.equals(decrypt.doFinal(ciphertexts[index]), secrets[index]), "Concurrent registration must preserve the outgoing ciphertext.");
            }
        } finally {
            releaseAcknowledgements.complete(null);
            executor.shutdownNow();
            executor.awaitTermination(4, TimeUnit.SECONDS);

            Files.deleteIfExists(socketPath);
            Files.delete(directory);
            restoreSocketProperty(previous);
        }
    }

    private static void testNativeReceiver(Method encrypt, KeyPair keys, String executable, boolean defaultSocket) throws Exception {
        Path directory = defaultSocket ? null : TestSockets.createDirectory("ipc/agent.sock");
        String os = System.getProperty("os.name", "");
        Path socket;
        if (defaultSocket && os.startsWith("Windows")) {
            Path local = Paths.get(System.getenv("LOCALAPPDATA")).toAbsolutePath().normalize();
            Path temporary = Paths.get(System.getProperty("java.io.tmpdir")).toAbsolutePath().normalize();
            require(temporary.equals(local.getParent()) && !Files.exists(local.resolve("m1tmc")), "Use a fresh LOCALAPPDATA under java.io.tmpdir for the Windows default endpoint test.");
            socket = local.resolve("m1tmc/run/agent.sock");
        } else if (defaultSocket) {
            require(System.getenv("XDG_RUNTIME_DIR") == null, "Run the native fallback fixture with XDG_RUNTIME_DIR unset.");
            String subdirectory = os.startsWith("Mac") ? "Library/Caches/m1tmc" : ".m1tmc-run";
            socket = Paths.get(System.getenv("HOME"), subdirectory, "agent.sock");
        } else {
            socket = directory.resolve("ipc/agent.sock");
        }

        if (!defaultSocket && !os.startsWith("Windows")) {
            Files.createDirectory(socket.getParent(), PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rwx------")));
        }

        String previous = System.getProperty("m1tmc.agent.socket");
        Process receiver = new ProcessBuilder(executable, defaultSocket ? "--default" : socket.toString()).redirectError(ProcessBuilder.Redirect.INHERIT).start();

        ExecutorService executor = Executors.newSingleThreadExecutor();
        BufferedReader output = new BufferedReader(new InputStreamReader(receiver.getInputStream()));

        try {
            require("READY".equals(executor.submit(output::readLine).get(5, TimeUnit.SECONDS)), "The native receiver must start.");

            if (defaultSocket) {
                System.clearProperty("m1tmc.agent.socket");
            } else {
                System.setProperty("m1tmc.agent.socket", socket.toString());
            }

            byte[] secret = new byte[SHARED_SECRET_BYTES];
            Arrays.fill(secret, (byte)0x5A);

            PrintStream originalError = System.err;
            if (defaultSocket && os.startsWith("Linux")) {
                ByteArrayOutputStream rejected = new ByteArrayOutputStream();
                Path parent = socket.getParent();
                Files.setPosixFilePermissions(parent, PosixFilePermissions.fromString("rwx--x---"));

                try (PrintStream capture = new PrintStream(rejected)) {
                    System.setErr(capture);
                    encrypt.invoke(null, keys.getPublic(), secret);
                } finally {
                    System.setErr(originalError);
                    Files.setPosixFilePermissions(parent, PosixFilePermissions.fromString("rwx------"));
                }

                require(rejected.toString().contains("socket directory must be private"), "The agent must refuse to send a secret through an unsafe fallback directory.");
            }

            ByteArrayOutputStream diagnostics = new ByteArrayOutputStream();
            byte[] ciphertext;

            try (PrintStream capture = new PrintStream(diagnostics)) {
                System.setErr(capture);
                ciphertext = (byte[])encrypt.invoke(null, keys.getPublic(), secret);
            } finally {
                System.setErr(originalError);
            }

            require(
                Arrays.stream(diagnostics.toString().split("\\R")).filter(line -> line.contains("Login secret registered with m1tmc.")).count() == 1 &&
                !diagnostics.toString().contains("Could not register"),
                "The native receiver must acknowledge exactly one real agent registration."
            );

            String fingerprint = executor.submit(output::readLine).get(5, TimeUnit.SECONDS);

            require(AgentRuntime.hex(MessageDigest.getInstance("SHA-256").digest(ciphertext)).equalsIgnoreCase(fingerprint), "The native receiver must correlate the actual encrypted login bytes.");

            Cipher decrypt = Cipher.getInstance("RSA/ECB/PKCS1Padding");
            decrypt.init(Cipher.DECRYPT_MODE, keys.getPrivate());

            require(Arrays.equals(decrypt.doFinal(ciphertext), secret), "Native registration must preserve the encrypted login output.");

            receiver.getOutputStream().write("STOP\n".getBytes(StandardCharsets.UTF_8));
            receiver.getOutputStream().flush();

            require(receiver.waitFor(5, TimeUnit.SECONDS) && receiver.exitValue() == 0, "The native receiver must cleanly finish one registration.");
        } finally {
            receiver.destroyForcibly();
            receiver.waitFor(5, TimeUnit.SECONDS);
            executor.shutdownNow();
            output.close();

            Files.deleteIfExists(socket);
            Files.deleteIfExists(socket.resolveSibling(socket.getFileName() + ".lock"));
            Files.deleteIfExists(socket.resolveSibling(socket.getFileName() + ".owner"));
            Files.deleteIfExists(socket.getParent());
            if (directory != null) {
                Files.delete(directory);
            }
            restoreSocketProperty(previous);
        }
    }

    public static class EncryptionFixture {
        public static byte[] encrypt(Key key, byte[] plaintext) throws Exception {
            Cipher cipher = Cipher.getInstance("RSA/ECB/PKCS1Padding");
            cipher.init(Cipher.ENCRYPT_MODE, key);
            return cipher.doFinal(plaintext);
        }

        public static byte[] a(Key key, byte[] plaintext) {
            return plaintext;
        }

        public static byte[] method_15238(Key key, byte[] plaintext) {
            return plaintext;
        }

        public static byte[] encryptUsingKey(Key key, byte[] plaintext) {
            return plaintext;
        }

        public static byte[] decrypt(Key key, byte[] plaintext) {
            return plaintext;
        }

        public static byte[] anotherMappedName(Key key, byte[] plaintext) {
            return plaintext;
        }

        public static byte[] encrypt(byte[] plaintext) {
            return plaintext;
        }

        public static byte[] generateSecretKey() {
            return new byte[SHARED_SECRET_BYTES];
        }
    }
}
