// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonObject;
import com.m1tmc.agent.AgentRuntime;
import java.io.InputStream;
import java.lang.reflect.Method;
import java.net.JarURLConnection;
import java.net.URL;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.security.CodeSource;
import java.security.MessageDigest;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.Collection;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

final class FabricRuntime {
    private final Object resolver;
    private final Method mapClass;
    private final Method unmapClass;
    private final Method mapField;
    private final Method mapMethod;
    final String namespace;

    FabricRuntime(Object resolver, Class<?> api) throws ReflectiveOperationException {
        this.resolver = resolver;
        namespace = (String)api.getMethod("getCurrentRuntimeNamespace").invoke(resolver);

        Collection<?> namespaces = (Collection<?>)api.getMethod("getNamespaces").invoke(resolver);

        if (namespace == null || !Arrays.asList("official", "intermediary", "named").contains(namespace)) {
            throw new UnsupportedOperationException("Unsupported Fabric runtime namespace: " + namespace);
        }

        if (!namespace.equals("official") &&
                (namespaces == null || !namespaces.contains("official") || !namespaces.contains(namespace))) {
            throw new UnsupportedOperationException("Fabric runtime mappings lack official -> " + namespace + " information");
        }

        mapClass = api.getMethod("mapClassName", String.class, String.class);
        unmapClass = api.getMethod("unmapClassName", String.class, String.class);
        mapField = api.getMethod("mapFieldName", String.class, String.class, String.class, String.class);
        mapMethod = api.getMethod("mapMethodName", String.class, String.class, String.class, String.class);
    }

    static FabricRuntime detect(ClassLoader loader, String release) throws ReflectiveOperationException {
        Class<?> fabric;

        try {
            fabric = Class.forName("net.fabricmc.loader.api.FabricLoader", false, loader);
        } catch (ClassNotFoundException absent) {
            return null;
        }

        Object instance = fabric.getMethod("getInstance").invoke(null);

        if (!(boolean)fabric.getMethod("isModLoaded", String.class).invoke(instance, "minecraft")) {
            throw new UnsupportedOperationException("Fabric has no Minecraft runtime identity");
        }

        String rawVersion = rawVersion(fabric, instance, loader);

        if (!release.equals(rawVersion)) {
            throw new UnsupportedOperationException("Fabric game identity differs from the detected Minecraft release");
        }

        if (!"CLIENT".equals(String.valueOf(fabric.getMethod("getEnvironmentType").invoke(instance)))) {
            throw new UnsupportedOperationException("Fabric selection requires a client runtime");
        }

        Class<?> launch = Class.forName("net.fabricmc.loader.impl.launch.FabricLauncherBase", false, loader);
        Object launcher = launch.getMethod("getLauncher").invoke(null);
        Class<?> api = Class.forName("net.fabricmc.loader.impl.launch.FabricLauncher", false, loader);

        if (launcher == null || api.getMethod("getTargetClassLoader").invoke(launcher) != loader) {
            throw new UnsupportedOperationException("Could not identify the Fabric class loader that transforms client classes");
        }

        Object configuration = api.getMethod("getMappingConfiguration").invoke(launcher);
        Class<?> configurationApi = Class.forName("net.fabricmc.loader.impl.launch.MappingConfiguration", false, loader);
        String game = (String)configurationApi.getMethod("getGameId").invoke(configuration);
        String version = (String)configurationApi.getMethod("getGameVersion").invoke(configuration);

        if ((game != null && !game.equals("minecraft")) || (version != null && !version.equals(release))) {
            throw new UnsupportedOperationException("Fabric mapping source identity differs from the Minecraft release");
        }

        Object resolver = fabric.getMethod("getMappingResolver").invoke(instance);
        FabricRuntime runtime = new FabricRuntime(resolver, Class.forName("net.fabricmc.loader.api.MappingResolver", false, loader));

        Method runtimeNamespace;

        try {
            runtimeNamespace = configurationApi.getMethod("getRuntimeNamespace");
        } catch (NoSuchMethodException olderLoader) {
            runtimeNamespace = configurationApi.getMethod("getTargetNamespace");
        }

        String namespace = (String)runtimeNamespace.invoke(configuration);

        if (!runtime.namespace.equals(namespace)) {
            throw new UnsupportedOperationException("Fabric launcher and resolver runtime namespaces differ");
        }

        return runtime;
    }

    static String release(ClassLoader loader) throws ReflectiveOperationException {
        Class<?> fabric;

        try {
            fabric = Class.forName("net.fabricmc.loader.api.FabricLoader", false, loader);
        } catch (ClassNotFoundException absent) {
            return null;
        }

        Object instance = fabric.getMethod("getInstance").invoke(null);

        if (!(boolean)fabric.getMethod("isModLoaded", String.class).invoke(instance, "minecraft")) {
            throw new UnsupportedOperationException("Fabric has no Minecraft runtime identity");
        }

        return rawVersion(fabric, instance, loader);
    }

    private static String rawVersion(Class<?> fabric, Object instance, ClassLoader loader) throws ReflectiveOperationException {
        try {
            return (String)fabric.getMethod("getRawGameVersion").invoke(instance);
        } catch (NoSuchMethodException olderLoader) {
            Class<?> implementation = Class.forName("net.fabricmc.loader.impl.FabricLoaderImpl", false, loader);
            Object provider = implementation.getMethod("getGameProvider").invoke(instance);
            Class<?> providerApi = Class.forName("net.fabricmc.loader.impl.game.GameProvider", false, loader);

            if (!"minecraft".equals(providerApi.getMethod("getGameId").invoke(provider))) {
                throw new UnsupportedOperationException("Fabric game provider is not Minecraft");
            }

            return (String)providerApi.getMethod("getRawGameVersion").invoke(provider);
        }
    }

    void verifyConfiguration(ClassLoader loader, JsonObject pin) throws Exception {
        if (!namespace.equals(pin.get("runtime_namespace").getAsString())) {
            throw new UnsupportedOperationException("Legacy Fabric runtime namespace differs from its verified configuration");
        }

        Class<?> fabric = Class.forName("net.fabricmc.loader.api.FabricLoader", false, loader);
        CodeSource source = fabric.getProtectionDomain().getCodeSource();

        if (source == null || !source.getLocation().getProtocol().equals("file")) {
            throw new UnsupportedOperationException("Legacy Fabric Loader has no verifiable local artifact");
        }

        String[] implementationClasses = {
            "net.fabricmc.loader.impl.FabricLoaderImpl",
            "net.fabricmc.loader.impl.launch.MappingConfiguration",
            "net.fabricmc.loader.impl.launch.knot.Knot"
        };

        for (String name : implementationClasses) {
            if (!source.equals(Class.forName(name, false, loader).getProtectionDomain().getCodeSource())) {
                throw new UnsupportedOperationException("Legacy Fabric implementation classes have different owners");
            }
        }

        verifyArtifact(Paths.get(source.getLocation().toURI()), pin.getAsJsonObject("loader"));

        URL mappings = Class.forName("net.fabricmc.loader.impl.launch.MappingConfiguration", false, loader)
            .getClassLoader().getResource("mappings/mappings.tiny");

        if (mappings == null || !mappings.getProtocol().equals("jar")) {
            throw new UnsupportedOperationException("Legacy Fabric runtime mapping source is unavailable");
        }

        URL jar = ((JarURLConnection)mappings.openConnection()).getJarFileURL();

        if (!jar.getProtocol().equals("file")) {
            throw new UnsupportedOperationException("Legacy Fabric mappings have no verifiable local artifact");
        }

        verifyArtifact(Paths.get(jar.toURI()), pin.getAsJsonObject("intermediary"));
    }

    static Path originalClient(ClassLoader loader) throws ReflectiveOperationException {
        Class<?> fabric = Class.forName("net.fabricmc.loader.api.FabricLoader", false, loader);

        Object instance = fabric.getMethod("getInstance").invoke(null);
        Object share = fabric.getMethod("getObjectShare").invoke(instance);
        Object value = Class.forName("net.fabricmc.loader.api.ObjectShare", false, loader)
            .getMethod("get", String.class).invoke(share, "fabric-loader:inputGameJars");

        if (!(value instanceof List<?>) || ((List<?>)value).size() != 1 || !(((List<?>)value).get(0) instanceof Path)) {
            throw new UnsupportedOperationException("Legacy Fabric did not expose a single original Minecraft client artifact");
        }

        return (Path)((List<?>)value).get(0);
    }

    private static void verifyArtifact(Path path, JsonObject artifact) throws Exception {
        if (!Files.isRegularFile(path) || Files.size(path) > 32 * 1024 * 1024) {
            throw new UnsupportedOperationException("Legacy Fabric artifact is unavailable or exceeds its size limit");
        }

        MessageDigest sha1 = MessageDigest.getInstance("SHA-1");
        MessageDigest sha256 = MessageDigest.getInstance("SHA-256");

        try (InputStream input = Files.newInputStream(path)) {
            byte[] buffer = new byte[65536];
            int count;

            while ((count = input.read(buffer)) >= 0) {
                sha1.update(buffer, 0, count);
                sha256.update(buffer, 0, count);
            }
        }

        if (!AgentRuntime.hex(sha1.digest()).equals(artifact.get("source_sha1").getAsString()) ||
                !AgentRuntime.hex(sha256.digest()).equals(artifact.get("source_sha256").getAsString())) {
            throw new UnsupportedOperationException("Legacy Fabric Loader or mappings do not match the verified configuration for this release");
        }
    }

    String type(String official) throws ReflectiveOperationException {
        return (String)mapClass.invoke(resolver, "official", official);
    }

    String member(String owner, String name, String descriptor, boolean method) throws ReflectiveOperationException {
        return (String)(method ? mapMethod : mapField).invoke(resolver, "official", owner, name, descriptor);
    }

    String inheritedMember(Class<?> type, String name, String descriptor) throws ReflectiveOperationException {
        Set<Class<?>> checked = new HashSet<>();
        ArrayDeque<Class<?>> pending = new ArrayDeque<>();
        pending.add(type);
        String resolved = null;

        while (!pending.isEmpty()) {
            Class<?> current = pending.removeFirst();

            if (!checked.add(current)) {
                continue;
            }

            String source = (String)unmapClass.invoke(resolver, "official", current.getName());
            String candidate = member(source, name, descriptor, true);

            if (!candidate.equals(name)) {
                if (resolved != null && !resolved.equals(candidate)) {
                    throw new NoSuchMethodException("Conflicting Fabric inherited method mappings for " + type.getName() + "." + name);
                }

                resolved = candidate;
            }

            if (current.getSuperclass() != null) {
                pending.add(current.getSuperclass());
            }

            pending.addAll(Arrays.asList(current.getInterfaces()));
        }

        return resolved == null ? name : resolved;
    }

    String descriptor(String official) throws ReflectiveOperationException {
        StringBuilder result = new StringBuilder();

        for (int index = 0; index < official.length(); ++index) {
            char token = official.charAt(index);
            result.append(token);

            if (token == 'L') {
                int end = official.indexOf(';', index);

                if (end < 0) {
                    throw new IllegalArgumentException("Invalid mapped JVM descriptor");
                }

                result.append(type(official.substring(index + 1, end).replace('/', '.')).replace('.', '/')).append(';');
                index = end;
            }
        }

        return result.toString();
    }
}
