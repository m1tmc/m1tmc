// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import static net.bytebuddy.matcher.ElementMatchers.hasDescriptor;
import static net.bytebuddy.matcher.ElementMatchers.named;

import java.lang.reflect.Constructor;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.description.method.MethodDescription;
import net.bytebuddy.description.type.TypeDescription;
import net.bytebuddy.dynamic.ClassFileLocator;
import net.bytebuddy.matcher.ElementMatcher;
import net.bytebuddy.pool.TypePool;

public final class ClientMappingTests {
    public static void main(String[] arguments) throws Exception {
        ClientMappings mappings;
        String clientJar;
        if (arguments.length == 3 && arguments[0].equals("--automatic")) {
            clientJar = arguments[1];
            try (URLClassLoader loader = new URLClassLoader(new URL[] {Paths.get(clientJar).toUri().toURL()}, ClassLoader.getSystemClassLoader().getParent())) {
                ClientMappingProvisioner.Resolved resolved = new ClientMappingProvisioner(Paths.get(arguments[2]), ClientMappingProvisioner::download).resolve(loader);
                if (resolved == null) {
                    throw new AssertionError("The real Minecraft client must supply its own release identity");
                }
                mappings = resolved.mappings();
                if (mappings.legacy()) {
                    LegacyMappingTests.verify(mappings, clientJar, resolved.release());
                    return;
                }
                if (mappings.preCamera()) {
                    EarlyGlfwMappingTests.verify(clientJar, resolved.release());
                    return;
                }
                System.out.println("Automatically resolved exact-release client names for " + resolved.release());
            }
        } else if (arguments.length == 5 && arguments[0].equals("--fabric")) {
            mappings = ClientMappings.read(Paths.get(arguments[1]));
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
                mappings = mappings.remap(runtime);
                System.out.println("Resolved real Fabric mapping metadata with the installed Loader's MappingResolver (" + runtime.namespace + ").");
            }
        } else if (arguments.length == 2) {
            mappings = ClientMappings.read(Paths.get(arguments[0]));
            clientJar = arguments[1];
        } else {
            throw new IllegalArgumentException("Expected mappings client-JAR, --automatic client-JAR cache-directory, or --fabric mappings runtime-client-JAR loader-JAR intermediary-mappings-JAR");
        }
        try (ClassFileLocator locator = new ClassFileLocator.Compound(
                new ClassFileLocator.ForJarFile(new java.util.jar.JarFile(clientJar)),
                ClassFileLocator.ForClassLoader.ofSystemLoader())) {
            TypePool pool = TypePool.Default.of(locator);
            ClientHooks hooks = new ClientHooks(mappings);
            String mouse = ClientHooks.MOUSE;
            TypeDescription type = pool.describe(mappings.type(mouse)).resolve();
            ElementMatcher.Junction<MethodDescription> presses = named(mappings.member(mouse, hooks.press)).and(hasDescriptor(mappings.descriptor(mouse, hooks.press)));
            ElementMatcher.Junction<MethodDescription> frames = named(mappings.member(mouse, hooks.frame)).and(hasDescriptor(mappings.descriptor(mouse, hooks.frame)));
            if (type.getDeclaredMethods().filter(presses).size() != 1 || type.getDeclaredMethods().filter(frames).size() != 1) {
                throw new AssertionError("Client does not implement the mapped mouse API");
            }
            new ByteBuddy().redefine(type, locator)
                .visit(Advice.to(hooks.buttonInfo ? MouseInputAdvice.ButtonInfo.class : MouseInputAdvice.class).on(presses))
                .visit(Advice.to(MouseInputAdvice.Frame.class).on(frames))
                .make();
            String[][] fields = {
                {mouse, "minecraft"}, {"net.minecraft.client.Minecraft", "level", "player", "gameRenderer"},
                mappings.hasMember("net.minecraft.client.Minecraft", "screen")
                    ? new String[] {"net.minecraft.client.Minecraft", "screen", "overlay"}
                    : new String[] {"net.minecraft.client.Minecraft", "gui"},
                {"net.minecraft.client.Camera", "level"}, {"net.minecraft.world.phys.Vec3", "x", "y", "z"}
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
            methods.add(new String[] {"net.minecraft.client.Camera",
                mappings.firstMember("net.minecraft.client.Camera", "getPosition()", "position()"),
                mappings.firstMember("net.minecraft.client.Camera", "getLookVector()", "forwardVector()")});
            methods.add(new String[] {"net.minecraft.client.renderer.GameRenderer",
                mappings.firstMember("net.minecraft.client.renderer.GameRenderer", "getMainCamera()", "mainCamera()")});
            methods.add(new String[] {"com.mojang.blaze3d.platform.Window",
                mappings.firstMember("com.mojang.blaze3d.platform.Window", "getWindow()", "handle()")});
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
            new ByteBuddy().redefine(listenerType, locator)
                .visit(Advice.to(MouseInputAdvice.Disconnect.class).on(disconnects)).make();
        }
        ClientInputBytecodeTests.verify(mappings, clientJar);
        System.out.println("Real client JAR mapping and mouse bytecode transformation passed; no live mouse input was exercised.");
    }
}
