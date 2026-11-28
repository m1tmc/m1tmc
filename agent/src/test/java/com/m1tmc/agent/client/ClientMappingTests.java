// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import static net.bytebuddy.matcher.ElementMatchers.hasDescriptor;
import static net.bytebuddy.matcher.ElementMatchers.named;

import com.google.gson.JsonObject;
import com.m1tmc.agent.artifact.ArtifactCache;
import java.io.InputStream;
import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.security.CodeSource;
import java.security.ProtectionDomain;
import java.security.cert.Certificate;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;
import java.util.jar.JarFile;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.description.type.TypeDescription;
import net.bytebuddy.dynamic.ClassFileLocator;
import net.bytebuddy.dynamic.scaffold.InstrumentedType;
import net.bytebuddy.jar.asm.ClassReader;
import net.bytebuddy.jar.asm.ClassVisitor;
import net.bytebuddy.jar.asm.ClassWriter;
import net.bytebuddy.jar.asm.MethodVisitor;
import net.bytebuddy.jar.asm.Opcodes;
import net.bytebuddy.matcher.ElementMatcher;
import net.bytebuddy.pool.TypePool;

public final class ClientMappingTests {
    public static void main(String[] arguments) throws Exception {
        ClientMappings mappings;
        String clientJar;

        if (arguments.length == 3 && arguments[0].equals("--automatic")) {
            clientJar = arguments[1];
            try (URLClassLoader loader = new URLClassLoader(new URL[] {Paths.get(clientJar).toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
                ClientMappingProvisioner.Resolved resolved = new ClientMappingProvisioner(Paths.get(arguments[2]), ArtifactCache::download).resolve(loader);

                if (resolved == null) {
                    throw new AssertionError("The real Minecraft client must supply its own release identity");
                }

                mappings = resolved.mappings();

                if (mappings.legacy()) {
                    LegacyMappingTests.verify(mappings, clientJar, resolved.release());
                    return;
                }

                JsonObject definition = FabricCatalogTests.releases().getAsJsonObject(resolved.release());
                if (definition != null && (mappings.preCamera() || definition.has("official_selection_bridge"))) {
                    ClientMappingProvisioner.verifyExpectedClient(loader, resolved.release());
                    EarlyGlfwMappingTests.verify(clientJar, resolved.release(), definition, mappings);
                    return;
                }

                System.out.println("Automatically resolved exact-release client names for " + resolved.release());
            }
        } else if (arguments.length == 5 && arguments[0].equals("--fabric")) {
            mappings = readMappings(arguments[1]);
            clientJar = arguments[2];
            try (URLClassLoader fabricLoader = new URLClassLoader(new URL[] {
                    Paths.get(arguments[3]).toUri().toURL(), Paths.get(arguments[4]).toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
                Class<?> configurationType = fabricLoader.loadClass("net.fabricmc.loader.impl.launch.MappingConfiguration");
                Object configuration = configurationType.getConstructor().newInstance();
                Object tree = configurationType.getMethod("getMappings").invoke(configuration);
                Class<?> treeType = fabricLoader.loadClass("net.fabricmc.loader.impl.lib.mappingio.tree.MappingTree");

                Constructor<?> constructor = fabricLoader.loadClass("net.fabricmc.loader.impl.MappingResolverImpl")
                    .getDeclaredConstructor(treeType, String.class);
                constructor.setAccessible(true);

                FabricRuntime runtime = new FabricRuntime(constructor.newInstance(tree, "intermediary"),
                    fabricLoader.loadClass("net.fabricmc.loader.api.MappingResolver"));

                mappings.enableClientTargets();

                try (URLClassLoader clientLoader = artifactLoader(clientJar,
                        runtime.type(mappings.type(ClientHooks.MOUSE)), ClientInputTestAgent.instrumentation != null)) {
                    mappings = mappings.remap(runtime, clientLoader);

                    if (!mappings.clientTargets()) {
                        throw new AssertionError("Exact remapped Fabric client must resolve its target accessors and ownership");
                    }

                    if (ClientInputTestAgent.instrumentation != null) {
                        verifyInstrumentation(clientLoader, mappings, true, true);
                    }
                }

                System.out.println("Resolved real Fabric mapping metadata with the installed Loader's MappingResolver (" + runtime.namespace + ").");
            }
        } else if (arguments.length == 2) {
            mappings = readMappings(arguments[0]);
            clientJar = arguments[1];
        } else {
            throw new IllegalArgumentException("Expected mappings client-JAR, --automatic client-JAR cache-directory, or --fabric mappings runtime-client-JAR loader-JAR intermediary-mappings-JAR");
        }

        verifyModernBindings(clientJar, mappings);
    }

    private static ClientMappings readMappings(String path) throws Exception {
        return ClientMappings.read(new String(Files.readAllBytes(Paths.get(path)), StandardCharsets.UTF_8));
    }

    private static URLClassLoader artifactLoader(String jar, String mouse, boolean transformed) throws Exception {
        URL source = Paths.get(jar).toUri().toURL();
        return new URLClassLoader(new URL[] {source}, ClientMappingTests.class.getClassLoader()) {
            @Override
            public URL getResource(String name) {
                return name.equals("version.json") ? findResource(name) : super.getResource(name);
            }

            @Override
            protected Class<?> findClass(String name) throws ClassNotFoundException {
                if (!transformed || !name.equals(mouse)) {
                    return super.findClass(name);
                }

                try (InputStream input = getResourceAsStream(name.replace('.', '/') + ".class")) {
                    ClassReader reader = new ClassReader(input);
                    ClassWriter writer = new ClassWriter(reader, 0);

                    reader.accept(writer, 0);

                    MethodVisitor method = writer.visitMethod(
                        Opcodes.ACC_PUBLIC | Opcodes.ACC_SYNTHETIC,
                        "m1tmc$fixture", "()V", null, null);
                    method.visitCode();
                    method.visitInsn(Opcodes.RETURN);
                    method.visitMaxs(0, 1);
                    method.visitEnd();

                    byte[] bytes = writer.toByteArray();
                    return defineClass(name, bytes, 0, bytes.length, new CodeSource(source, (Certificate[])null));
                } catch (Exception failure) {
                    throw new ClassNotFoundException(name, failure);
                }
            }
        };
    }

    static void verifyInstrumentation(ClassLoader loader, ClientMappings mappings, boolean loaderAddedMethod, boolean installHooks) throws Exception {
        Instrumentation instrumentation = ClientInputTestAgent.instrumentation;

        if (installHooks) {
            ClientInstrumentation.install(instrumentation, new ClientMappingProvisioner.Resolved(ClientMappingProvisioner.detectRelease(loader), mappings), loader);
        }

        ClientHooks hooks = new ClientHooks(mappings);
        Class<?> mouse = Class.forName(mappings.type(hooks.legacy ? "net.minecraft.client.Minecraft" : ClientHooks.MOUSE), false, loader);
        Class<?> listener = Class.forName(mappings.type(hooks.listener), false, loader);
        Class<?> renderer = hooks.legacy || mappings.preCamera()
            ? Class.forName(mappings.type(hooks.legacy ? "legacy.Renderer" : "net.minecraft.client.renderer.GameRenderer"), false, loader) : null;

        Map<Class<?>, Integer> references = new HashMap<>();

        ClassFileTransformer observer = new ClassFileTransformer() {
            @Override
            public byte[] transform(ClassLoader candidate, String name, Class<?> type, ProtectionDomain domain, byte[] bytes) {
                if (type == mouse || type == listener || type == renderer) {
                    references.put(type, adviceReferences(bytes, "com.m1tmc.agent.client.ClientInputCapture"));
                }
                return null;
            }
        };

        int mouseMethods = mouse.getDeclaredMethods().length;
        int listenerMethods = listener.getDeclaredMethods().length;
        int rendererMethods = renderer == null ? 0 : renderer.getDeclaredMethods().length;

        instrumentation.addTransformer(observer, true);

        try {
            instrumentation.retransformClasses(renderer == null ? new Class<?>[] {mouse, listener} : new Class<?>[] {mouse, listener, renderer});
        } finally {
            instrumentation.removeTransformer(observer);
        }

        if (
            !Integer.valueOf(2).equals(references.get(mouse)) ||
            !Integer.valueOf(1).equals(references.get(listener)) ||
            mouse.getDeclaredMethods().length != mouseMethods ||
            listener.getDeclaredMethods().length != listenerMethods ||
            (renderer != null &&
                (!Integer.valueOf(1).equals(references.get(renderer)) ||
                    renderer.getDeclaredMethods().length != rendererMethods))
        ) {
            throw new AssertionError("Real remapped hook bytes must contain each advice exactly once and preserve transformed class layouts");
        }

        if (loaderAddedMethod) {
            mouse.getDeclaredMethod("m1tmc$fixture");
        }

        for (String flag : renderer == null ? new String[] {"mouseHook", "disconnectHook"} : new String[] {"mouseHook", "disconnectHook", "targetHook"}) {
            Field field = ClientInputCapture.class.getDeclaredField(flag);
            field.setAccessible(true);

            if (!field.getBoolean(null)) {
                throw new AssertionError("The real remapped hook was not reported installed: " + flag);
            }
        }

        Object resolved;
        if (hooks.legacy) {
            resolved = new LegacyAccess(loader, mappings);
        } else {
            resolved = new ModernAccess(loader, mappings, ClientMappingProvisioner.detectRelease(loader));
        }

        if (hooks.buttonInfo) {
            verifyButtonCodes(loader, mappings, resolved);
        }

        System.out.println("Controlled JVM: remapped mouse/disconnect instrumentation, camera/target access and class schema preservation passed; no game entrypoint or input was run.");
    }

    private static void verifyButtonCodes(ClassLoader loader, ClientMappings mappings, Object access) throws Exception {
        String inputs = "com.mojang.blaze3d.platform.InputConstants";
        int primary = mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_LEFT");
        int secondary = mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_RIGHT");
        Class<?> info = Class.forName(mappings.type("net.minecraft.client.input.MouseButtonInfo"), false, loader);
        Constructor<?> button = info.getDeclaredConstructor(int.class, int.class);
        Method translate = access.getClass().getDeclaredMethod("button", Object.class);
        translate.setAccessible(true);

        int[][] cases = {
            {primary, 0},
            {secondary, 1},
            {-1, -1}
        };

        for (int[] value : cases) {
            Object event = button.newInstance(value[0], 0);

            if ((int)translate.invoke(access, event) != value[1]) {
                throw new AssertionError("Actual client button codes must normalize to logical primary/secondary input and reject unknown buttons");
            }
        }

        System.out.println("Actual client button records normalize " + primary + "/" + secondary + " to logical 0/1 and reject unknown buttons.");
    }

    static int adviceReferences(byte[] bytes, String advice) {
        int[] count = {0};
        new ClassReader(bytes).accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public MethodVisitor visitMethod(int access, String method, String descriptor, String signature, String[] exceptions) {
                return new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public void visitLdcInsn(Object value) {
                        if (value.equals(advice)) {
                            ++count[0];
                        }
                    }
                };
            }
        }, 0);

        return count[0];
    }

    static void verifyEncryptionInstrumentation(ClassLoader loader, Set<String> owners) throws Exception {
        Map<String, Integer> references = new HashMap<>();

        ClassFileTransformer observer = new ClassFileTransformer() {
            @Override
            public byte[] transform(ClassLoader candidate, String name, Class<?> type, ProtectionDomain domain, byte[] bytes) {
                if (candidate == loader && owners.contains(name)) {
                    references.put(name, adviceReferences(bytes, "com.m1tmc.agent.AgentLogin"));
                }
                return null;
            }
        };

        Instrumentation instrumentation = ClientInputTestAgent.instrumentation;

        instrumentation.addTransformer(observer);
        try {
            for (String owner : owners) {
                if (Class.forName(owner.replace('/', '.'), false, loader).getClassLoader() != loader) {
                    throw new AssertionError("Encryption observation must use the actual game loader: " + owner);
                }
            }
        } finally {
            instrumentation.removeTransformer(observer);
        }

        if (references.size() != owners.size() || references.values().stream().anyMatch(count -> count == 0)) {
            throw new AssertionError("Each actual remapped encryption class must receive login-observation advice");
        }

        System.out.println("Actual Knot encryption classes contain key-observation advice; no Minecraft client was constructed.");
    }

    static Set<String> verifyModernBindings(String clientJar, ClientMappings mappings) throws Exception {
        try (ClassFileLocator locator = new ClassFileLocator.Compound(
                new ClassFileLocator.ForJarFile(new JarFile(clientJar)), ClassFileLocator.ForClassLoader.ofSystemLoader())) {
            TypePool pool = TypePool.Default.of(locator);

            ClientHooks hooks = new ClientHooks(mappings);
            ByteBuddy byteBuddy = new ByteBuddy().with(InstrumentedType.Factory.Default.FROZEN);

            String mouse = ClientHooks.MOUSE;
            TypeDescription type = pool.describe(mappings.type(mouse)).resolve();
            ElementMatcher.Junction<MethodDescription> presses = named(mappings.member(mouse, hooks.press)).and(hasDescriptor(mappings.descriptor(mouse, hooks.press)));
            ElementMatcher.Junction<MethodDescription> frames = named(mappings.member(mouse, hooks.frame)).and(hasDescriptor(mappings.descriptor(mouse, hooks.frame)));

            if (type.getDeclaredMethods().filter(presses).size() != 1 || type.getDeclaredMethods().filter(frames).size() != 1) {
                throw new AssertionError("Client does not implement the mapped mouse API");
            }

            byteBuddy.redefine(type, locator)
                .visit(Advice.to(hooks.buttonInfo ? MouseInputAdvice.ButtonInfo.class : MouseInputAdvice.class).on(presses))
                .visit(Advice.to(MouseInputAdvice.Frame.class).on(frames))
                .make();

            String[][] fields = {
                {mouse, "minecraft"},
                {"net.minecraft.client.Minecraft", "level", "player", "gameRenderer"},
                mappings.hasMember("net.minecraft.client.Minecraft", "screen")
                    ? new String[] {"net.minecraft.client.Minecraft", "screen", "overlay"}
                    : new String[] {"net.minecraft.client.Minecraft", "gui"},
                {"net.minecraft.client.Camera", "level"},
                {"net.minecraft.world.phys.Vec3", "x", "y", "z"}
            };

            if (!mappings.hasMember("net.minecraft.client.Minecraft", "getWindow()")) {
                TypeDescription client = pool.describe(mappings.type("net.minecraft.client.Minecraft")).resolve();
                if (client.getDeclaredFields().filter(named(mappings.member("net.minecraft.client.Minecraft", "window"))).size() != 1) {
                    throw new AssertionError("Historical GLFW client must expose its mapped window field");
                }
            }

            for (String[] entry : fields) {
                TypeDescription owner = pool.describe(mappings.type(entry[0])).resolve();

                for (int index = 1; index < entry.length; ++index) {
                    if (owner.getDeclaredFields().filter(named(mappings.member(entry[0], entry[index])).and(hasDescriptor(mappings.descriptor(entry[0], entry[index])))).size() != 1) {
                        throw new AssertionError("Missing mapped field " + entry[0] + "." + entry[index]);
                    }
                }
            }

            ArrayList<String[]> methods = new ArrayList<String[]>();
            methods.add(new String[] {mouse, "isMouseGrabbed()"});
            methods.add(new String[] {"net.minecraft.client.Minecraft", "getConnection()", "isWindowActive()"});
            if (mappings.hasMember("net.minecraft.client.Minecraft", "getWindow()")) {
                methods.add(new String[] {"net.minecraft.client.Minecraft", "getWindow()"});
            }

            methods.add(new String[] {
                "net.minecraft.client.Camera",
                mappings.firstMember("net.minecraft.client.Camera", "getPosition()", "position()"),
                mappings.firstMember("net.minecraft.client.Camera", "getLookVector()", "forwardVector()")
            });
            methods.add(new String[] {
                "net.minecraft.client.renderer.GameRenderer",
                mappings.firstMember("net.minecraft.client.renderer.GameRenderer", "getMainCamera()", "mainCamera()")
            });
            methods.add(new String[] {
                "com.mojang.blaze3d.platform.Window",
                mappings.firstMember("com.mojang.blaze3d.platform.Window", "getWindow()", "handle()")
            });

            if (hooks.buttonInfo) {
                methods.add(new String[] {"net.minecraft.client.input.MouseButtonInfo", "button()"});
            }

            if (!mappings.hasMember("net.minecraft.client.Minecraft", "screen")) {
                methods.add(new String[] {"net.minecraft.client.gui.Gui", "screen()", "overlay()"});
            }
            if (mappings.hasType("com.mojang.math.Vector3f")) {
                methods.add(new String[] {"com.mojang.math.Vector3f", "x()", "y()", "z()"});
            }

            for (String[] entry : methods) {
                TypeDescription owner = pool.describe(mappings.type(entry[0])).resolve();

                for (int index = 1; index < entry.length; ++index) {
                    if (owner.getDeclaredMethods().filter(named(mappings.member(entry[0], entry[index])).and(hasDescriptor(mappings.descriptor(entry[0], entry[index])))).isEmpty()) {
                        throw new AssertionError("Missing mapped method " + entry[0] + "." + entry[index]);
                    }
                }
            }

            if (mappings.clientTargets()) {
                String[][] targets = {
                    {"net.minecraft.world.entity.Entity", "getId()"},
                    {"net.minecraft.world.level.Level", "getEntity(int)"},
                    {"net.minecraft.world.phys.HitResult", "getType()", "getLocation()"},
                    {"net.minecraft.world.phys.BlockHitResult", "getBlockPos()"},
                    {"net.minecraft.world.phys.EntityHitResult", "getEntity()"},
                    {"net.minecraft.core.Vec3i", "getX()", "getY()", "getZ()"},
                    mappings.hasMember("net.minecraft.world.level.Level", "dimension()")
                        ? new String[] {"net.minecraft.world.level.Level", "dimension()"}
                        : new String[] {"net.minecraft.world.level.dimension.DimensionType", "getId()"}
                };

                for (String[] entry : targets) {
                    TypeDescription owner = pool.describe(mappings.type(entry[0])).resolve();

                    for (int index = 1; index < entry.length; ++index) {
                        if (owner.getDeclaredMethods().filter(named(mappings.member(entry[0], entry[index]))
                                .and(hasDescriptor(mappings.descriptor(entry[0], entry[index])))).size() != 1) {
                            throw new AssertionError("Missing exact client target method " + entry[0] + "." + entry[index]);
                        }
                    }
                }
                if (mappings.hasMember("net.minecraft.world.level.Level", "dimension()")) {
                    String key = "net.minecraft.resources.ResourceKey";
                    String identifier = mappings.firstMember(key, "location()", "identifier()");
                    if (pool.describe(mappings.type(key)).resolve().getDeclaredMethods().filter(named(mappings.member(key, identifier))
                            .and(hasDescriptor(mappings.descriptor(key, identifier)))).size() != 1) {
                        throw new AssertionError("Missing exact dimension identifier accessor");
                    }
                }

                for (String[] field : new String[][] {{"net.minecraft.client.Minecraft", "hitResult"}, {"net.minecraft.world.entity.Entity", "level"}}) {
                    if (pool.describe(mappings.type(field[0])).resolve().getDeclaredFields().filter(named(mappings.member(field[0], field[1]))
                            .and(hasDescriptor(mappings.descriptor(field[0], field[1])))).size() != 1) {
                        throw new AssertionError("Missing exact client target field " + field[0] + "." + field[1]);
                    }
                }
            }

            String listener = hooks.listener;
            String disconnect = hooks.disconnect;
            TypeDescription listenerType = pool.describe(mappings.type(listener)).resolve();
            ElementMatcher.Junction<MethodDescription> disconnects = named(mappings.member("net.minecraft.network.PacketListener", disconnect))
                .and(hasDescriptor(mappings.descriptor("net.minecraft.network.PacketListener", disconnect)));

            if (listenerType.getDeclaredMethods().filter(disconnects).size() != 1) {
                throw new AssertionError("Concrete client listener must implement the mapped PacketListener disconnect callback");
            }

            byteBuddy.redefine(listenerType, locator)
                .visit(Advice.to(MouseInputAdvice.Disconnect.class).on(disconnects)).make();
        }

        Set<String> encryptionOwners = ClientInputBytecodeTests.verify(mappings, clientJar);

        System.out.println("Real client JAR mapping and mouse bytecode transformation passed; no live mouse input was exercised.");
        return encryptionOwners;
    }
}
