// SPDX-License-Identifier: MPL-2.0

import com.google.gson.Gson;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.lang.reflect.Proxy;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.security.MessageDigest;
import java.util.HexFormat;
import java.util.zip.GZIPOutputStream;

public class ExtractGeometry {
    private static final List<Object> shapes = new ArrayList<>();
    private static final Map<String, Integer> shapeIds = new LinkedHashMap<>();
    private static final Gson json = new Gson();
    private static boolean contextual;

    private static int shape(Object value, double[] offset) throws Exception {
        List<double[]> boxes = new ArrayList<>();
        for (Object box : (List<?>) value.getClass().getMethod("e").invoke(value)) {
            double[] coordinates = new double[6];
            for (int index = 0; index < 6; ++index) {
                coordinates[index] = box.getClass().getField(String.valueOf((char) ('a' + index))).getDouble(box) - offset[index % 3];
            }
            boxes.add(coordinates);
        }
        String key = json.toJson(boxes);
        if (!shapeIds.containsKey(key)) {
            shapeIds.put(key, shapes.size());
            shapes.add(boxes);
        }
        return shapeIds.get(key);
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 2 || !args[0].equals("1.21.8")) {
            throw new IllegalArgumentException("Expected 1.21.8 and the output .json.gz path; this adapter requires the unmodified 1.21.8 server runtime.");
        }
        if (!Class.forName("ac").getField("d").get(null).equals("1.21.8") || Class.forName("ac").getField("e").getInt(null) != 772) {
            throw new IllegalArgumentException("The runtime is not Minecraft 1.21.8 / protocol 772.");
        }
        Class.forName("ac").getMethod("a").invoke(null);
        Class.forName("amg").getMethod("a").invoke(null);
        Class<?> stateType = Class.forName("eeb");
        Class<?> positionType = Class.forName("jb");
        Class<?> getterType = Class.forName("dly");
        Iterable<?> states = (Iterable<?>) Class.forName("dpz").getField("k").get(null);
        Object air = states.iterator().next();
        Object zero = positionType.getConstructor(int.class, int.class, int.class).newInstance(0, 0, 0);
        Object view = Proxy.newProxyInstance(getterType.getClassLoader(), new Class<?>[]{getterType}, (object, method, values) -> {
            if (method.getReturnType() == stateType) {
                contextual = true;
                return air;
            }
            if (method.getReturnType() == Class.forName("fal")) {
                contextual = true;
                return stateType.getMethod("y").invoke(air);
            }
            if (method.getReturnType() == int.class) {
                contextual = true;
                return method.getName().equals("L_") ? 384 : -64;
            }
            if (method.isDefault()) {
                return InvocationHandler.invokeDefault(object, method, values);
            }
            contextual = true;
            return null;
        });
        Method outline = stateType.getMethod("f", getterType, positionType);
        Method collision = stateType.getMethod("g", getterType, positionType);
        Class<?> waterType = null;
        Class<?> lavaType = null;
        for (Object state : states) {
            if (state.toString().startsWith("Block{minecraft:water}")) {
                Object fluid = stateType.getMethod("y").invoke(state);
                waterType = fluid.getClass().getMethod("a").invoke(fluid).getClass().getSuperclass();
            }
            if (state.toString().startsWith("Block{minecraft:lava}")) {
                Object fluid = stateType.getMethod("y").invoke(state);
                lavaType = fluid.getClass().getMethod("a").invoke(fluid).getClass().getSuperclass();
            }
        }
        Object probe = positionType.getConstructor(int.class, int.class, int.class).newInstance(1, 0, 1);
        List<Object> blocks = new ArrayList<>();
        List<String> identities = new ArrayList<>();
        for (Object state : states) {
            double[] offset = new double[3];
            Object displacement = stateType.getMethod("a", positionType).invoke(state, zero);
            for (int axis = 0; axis < 3; ++axis) {
                offset[axis] = displacement.getClass().getField(String.valueOf((char) ('d' + axis))).getDouble(displacement);
            }
            List<Integer> ids = new ArrayList<>();
            int flags = 0;
            int shapeOffsets = 0;
            for (Method method : new Method[]{outline, collision}) {
                contextual = false;
                try {
                    Object first = method.invoke(state, view, zero);
                    Object second = method.invoke(state, view, probe);
                    Object probeDisplacement = stateType.getMethod("a", positionType).invoke(state, probe);
                    double[] probeOffset = new double[3];
                    for (int axis = 0; axis < 3; ++axis) {
                        probeOffset[axis] = probeDisplacement.getClass().getField(String.valueOf((char) ('d' + axis))).getDouble(probeDisplacement);
                    }
                    int firstShape = shape(first, new double[3]);
                    int secondShape = shape(second, new double[3]);
                    if (firstShape != secondShape && shape(first, offset) == shape(second, probeOffset)) {
                        shapeOffsets |= 1 << ids.size();
                        ids.add(shape(first, offset));
                    } else {
                        contextual = contextual || firstShape != secondShape;
                        ids.add(firstShape);
                    }
                } catch (ReflectiveOperationException | RuntimeException error) {
                    contextual = true;
                    ids.add(-1);
                }
                if (contextual) {
                    flags |= 1 << (ids.size() - 1);
                }
            }
            int occlusion = shape(stateType.getMethod("h").invoke(state), new double[3]);
            boolean opaque = (boolean) stateType.getMethod("s").invoke(state);
            boolean hasOffset = (boolean) stateType.getMethod("u").invoke(state);
            Object fluid = stateType.getMethod("y").invoke(state);
            boolean emptyFluid = (boolean) fluid.getClass().getMethod("c").invoke(fluid);
            Object fluidType = fluid.getClass().getMethod("a").invoke(fluid);
            int fluidKind = emptyFluid ? 0 : lavaType.isInstance(fluidType) ? 2 : waterType.isInstance(fluidType) ? 1 : 0;
            double fluidHeight = fluidKind == 0 ? 0 : ((Number) fluid.getClass().getMethod("d").invoke(fluid)).doubleValue();
            blocks.add(Arrays.asList(ids.get(0), ids.get(1), occlusion, flags, opaque, hasOffset ? offset : new double[0], fluidKind, fluidHeight, shapeOffsets));
            identities.add(state.toString());
        }
        Map<String, Object> entities = new LinkedHashMap<>();
        Class<?> entityType = Class.forName("bzv");
        for (Field field : entityType.getFields()) {
            if (field.getType() != entityType || !Modifier.isStatic(field.getModifiers())) {
                continue;
            }
            Object type = field.get(null);
            String name = (String) entityType.getMethod("i").invoke(type);
            Object dimensions = entityType.getMethod("n").invoke(type);
            entities.put(name, Arrays.asList(dimensions.getClass().getMethod("a").invoke(dimensions), dimensions.getClass().getMethod("b").invoke(dimensions)));
        }
        Map<String, Object> result = new LinkedHashMap<>();
        Path runtime = Path.of(Class.forName("dpz").getProtectionDomain().getCodeSource().getLocation().toURI());
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        try (var input = Files.newInputStream(runtime)) {
            byte[] buffer = new byte[65536];
            int size;
            while ((size = input.read(buffer)) != -1) {
                digest.update(buffer, 0, size);
            }
        }
        result.put("runtime_sha256", HexFormat.of().formatHex(digest.digest()));
        result.put("format", 2);
        result.put("release", "1.21.8");
        result.put("protocol", 772);
        result.put("context", "vanilla empty collision context; neighbor-reading shapes are flagged");
        result.put("shapes", shapes);
        result.put("states", blocks);
        result.put("identities", identities);
        Map<String, Object> entityReport = new LinkedHashMap<>();
        entityReport.put("format", 1);
        entityReport.put("release", "1.21.8");
        entityReport.put("protocol", 772);
        entityReport.put("runtime_sha256", result.get("runtime_sha256"));
        entityReport.put("dimensions", entities);
        Files.writeString(Path.of(args[1]).resolveSibling("EntityGeometry772.json"), json.toJson(entityReport));
        try (GZIPOutputStream output = new GZIPOutputStream(Files.newOutputStream(Path.of(args[1])))) {
            output.write(json.toJson(result).getBytes(java.nio.charset.StandardCharsets.UTF_8));
        }
        System.err.println(blocks.size() + " block states, " + shapes.size() + " unique shapes, " + entities.size() + " entity types");
    }
}
