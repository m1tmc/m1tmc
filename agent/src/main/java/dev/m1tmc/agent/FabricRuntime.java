// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.lang.reflect.Method;
import java.util.Arrays;
import java.util.Collection;

final class FabricRuntime {
    private final Object resolver;
    private final Method mapClass;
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
        if (!namespaces.contains("official") || !namespaces.contains(namespace)) {
            throw new UnsupportedOperationException("Fabric runtime mappings lack official -> " + namespace + " information");
        }
        mapClass = api.getMethod("mapClassName", String.class, String.class);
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
            return null;
        }
        Method rawVersion;
        try {
            rawVersion = fabric.getMethod("getRawGameVersion");
        } catch (NoSuchMethodException olderLoader) {
            rawVersion = null;
        }
        if (rawVersion != null && !release.equals(rawVersion.invoke(instance))) {
            throw new UnsupportedOperationException("Fabric game identity differs from the detected Minecraft release");
        }
        Object resolver = fabric.getMethod("getMappingResolver").invoke(instance);
        return new FabricRuntime(resolver, Class.forName("net.fabricmc.loader.api.MappingResolver", false, loader));
    }

    String type(String official) throws ReflectiveOperationException {
        return (String)mapClass.invoke(resolver, "official", official);
    }

    String member(String owner, String name, String descriptor, boolean method) throws ReflectiveOperationException {
        return (String)(method ? mapMethod : mapField).invoke(resolver, "official", owner, name, descriptor);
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
