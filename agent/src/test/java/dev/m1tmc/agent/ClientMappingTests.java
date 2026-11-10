// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import static net.bytebuddy.matcher.ElementMatchers.hasDescriptor;
import static net.bytebuddy.matcher.ElementMatchers.named;

import java.nio.file.Path;
import net.bytebuddy.ByteBuddy;
import net.bytebuddy.asm.Advice;
import net.bytebuddy.dynamic.ClassFileLocator;
import net.bytebuddy.pool.TypePool;

public final class ClientMappingTests {
    public static void main(String[] arguments) throws Exception {
        ClientMappings mappings;
        String clientJar;
        if (arguments.length == 3 && arguments[0].equals("--automatic")) {
            clientJar = arguments[1];
            try (var loader = new java.net.URLClassLoader(new java.net.URL[] {Path.of(clientJar).toUri().toURL()}, ClassLoader.getPlatformClassLoader())) {
                var resolved = new ClientMappingProvisioner(Path.of(arguments[2]), ClientMappingProvisioner::download).resolve(loader);
                if (resolved == null) {
                    throw new AssertionError("The real Minecraft client must supply its own release identity");
                }
                mappings = resolved.mappings();
                System.out.println("Automatically detected and provisioned official client mappings for " + resolved.release());
            }
        } else if (arguments.length == 5 && arguments[0].equals("--fabric")) {
            mappings = ClientMappings.read(Path.of(arguments[1]));
            clientJar = arguments[2];
            try (var fabricLoader = new java.net.URLClassLoader(new java.net.URL[] {
                    Path.of(arguments[3]).toUri().toURL(), Path.of(arguments[4]).toUri().toURL()}, ClassLoader.getPlatformClassLoader())) {
                Class<?> configurationType = fabricLoader.loadClass("net.fabricmc.loader.impl.launch.MappingConfiguration");
                Object configuration = configurationType.getConstructor().newInstance();
                Object tree = configurationType.getMethod("getMappings").invoke(configuration);
                Class<?> treeType = fabricLoader.loadClass("net.fabricmc.loader.impl.lib.mappingio.tree.MappingTree");
                var constructor = fabricLoader.loadClass("net.fabricmc.loader.impl.MappingResolverImpl")
                    .getDeclaredConstructor(treeType, String.class);
                constructor.setAccessible(true);
                var runtime = new FabricRuntime(constructor.newInstance(tree, "intermediary"),
                    fabricLoader.loadClass("net.fabricmc.loader.api.MappingResolver"));
                mappings = mappings.remap(runtime);
                System.out.println("Resolved real Fabric mapping metadata with the installed Loader's MappingResolver (" + runtime.namespace + ").");
            }
        } else if (arguments.length == 2) {
            mappings = ClientMappings.read(Path.of(arguments[0]));
            clientJar = arguments[1];
        } else {
            throw new IllegalArgumentException("Expected mappings client-JAR, --automatic client-JAR cache-directory, or --fabric mappings runtime-client-JAR loader-JAR intermediary-mappings-JAR");
        }
        try (var locator = new ClassFileLocator.Compound(
                new ClassFileLocator.ForJarFile(new java.util.jar.JarFile(clientJar)),
                ClassFileLocator.ForClassLoader.ofSystemLoader())) {
            TypePool pool = TypePool.Default.of(locator);
            String mouse = "net.minecraft.client.MouseHandler";
            var type = pool.describe(mappings.type(mouse)).resolve();
            var presses = named(mappings.member(mouse, "onPress(long,int,int,int)")).and(hasDescriptor(mappings.descriptor(mouse, "onPress(long,int,int,int)")));
            var frames = named(mappings.member(mouse, "turnPlayer(double)")).and(hasDescriptor(mappings.descriptor(mouse, "turnPlayer(double)")));
            if (type.getDeclaredMethods().filter(presses).size() != 1 || type.getDeclaredMethods().filter(frames).size() != 1) {
                throw new AssertionError("Client does not implement the mapped mouse API");
            }
            new ByteBuddy().redefine(type, locator)
                .visit(Advice.to(MouseInputAdvice.class).on(presses))
                .visit(Advice.to(MouseInputAdvice.Frame.class).on(frames))
                .make();
            String[][] fields = {
                {mouse, "minecraft"}, {"net.minecraft.client.Minecraft", "screen", "overlay", "level", "player", "gameRenderer"},
                {"net.minecraft.client.Camera", "level"}, {"net.minecraft.world.phys.Vec3", "x", "y", "z"}
            };
            for (String[] entry : fields) {
                var owner = pool.describe(mappings.type(entry[0])).resolve();
                for (int index = 1; index < entry.length; ++index) {
                    if (owner.getDeclaredFields().filter(named(mappings.member(entry[0], entry[index])).and(hasDescriptor(mappings.descriptor(entry[0], entry[index])))).size() != 1) {
                        throw new AssertionError("Missing mapped field " + entry[0] + "." + entry[index]);
                    }
                }
            }
            String[][] methods = {
                {mouse, "isMouseGrabbed()"}, {"net.minecraft.client.Minecraft", "getConnection()", "isWindowActive()", "getWindow()"},
                {"net.minecraft.client.Camera", "getPosition()", "getLookVector()"},
                {"net.minecraft.client.renderer.GameRenderer", "getMainCamera()"},
                {"com.mojang.blaze3d.platform.Window", "getWindow()"}
            };
            for (String[] entry : methods) {
                var owner = pool.describe(mappings.type(entry[0])).resolve();
                for (int index = 1; index < entry.length; ++index) {
                    if (owner.getDeclaredMethods().filter(named(mappings.member(entry[0], entry[index])).and(hasDescriptor(mappings.descriptor(entry[0], entry[index])))).isEmpty()) {
                        throw new AssertionError("Missing mapped method " + entry[0] + "." + entry[index]);
                    }
                }
            }
            String listener = "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl";
            String disconnect = "onDisconnect(net.minecraft.network.DisconnectionDetails)";
            var listenerType = pool.describe(mappings.type(listener)).resolve();
            var disconnects = named(mappings.member("net.minecraft.network.PacketListener", disconnect))
                .and(hasDescriptor(mappings.descriptor("net.minecraft.network.PacketListener", disconnect)));
            if (listenerType.getDeclaredMethods().filter(disconnects).size() != 1) {
                throw new AssertionError("Concrete client listener must implement the mapped PacketListener disconnect callback");
            }
            new ByteBuddy().redefine(listenerType, locator)
                .visit(Advice.to(MouseInputAdvice.Disconnect.class).on(disconnects)).make();
        }
        System.out.println("Real client JAR mapping and mouse bytecode transformation passed; no live mouse input was exercised.");
    }
}
