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

    private static final String STATE = "net.minecraft.world.level.block.state.BlockBehaviour$BlockStateBase";
    private static final String POSITION = "net.minecraft.core.BlockPos";
    private static final String GETTER = "net.minecraft.world.level.BlockGetter";
    private static final String FLUID = "net.minecraft.world.level.material.FluidState";
    private static final Map<String, String> classes = new LinkedHashMap<>();
    private static final Map<String, String> members = new LinkedHashMap<>();

    private static void mappings(Path path) throws Exception {
        String owner = null;
        for (String line : Files.readAllLines(path)) {
            if (line.isBlank() || line.startsWith("#")) {
                continue;
            }
            String[] parts = line.strip().split(" -> ");
            if (parts.length != 2) {
                throw new IllegalArgumentException("Invalid official mappings line");
            }
            if (!line.startsWith(" ")) {
                owner = parts[0];
                classes.put(owner, parts[1].substring(0, parts[1].length() - 1));
            } else {
                String signature = parts[0].replaceFirst("^(\\d+:\\d+:)+", "");
                signature = signature.substring(signature.indexOf(' ') + 1).replaceFirst(":\\d+(:\\d+)?$", "");
                members.put(owner + '/' + signature, parts[1]);
            }
        }
    }

    private static Class<?> type(String name) throws Exception {
        return Class.forName(classes.getOrDefault(name, name));
    }

    private static Method method(String owner, String name, String... arguments) throws Exception {
        String key = owner + '/' + name + '(' + String.join(",", arguments) + ')';
        String runtime = members.get(key);
        if (runtime == null && classes.containsKey(owner)) {
            throw new NoSuchMethodException(key);
        }
        Class<?>[] parameters = new Class<?>[arguments.length];
        for (int i = 0; i < arguments.length; ++i) {
            parameters[i] = type(arguments[i]);
        }
        return type(owner).getMethod(runtime == null ? name : runtime, parameters);
    }

    private static Field field(String owner, String name) throws Exception {
        String runtime = members.get(owner + '/' + name);
        if (runtime == null && classes.containsKey(owner)) {
            throw new NoSuchFieldException(owner + '/' + name);
        }
        Field result = type(owner).getDeclaredField(runtime == null ? name : runtime);
        result.setAccessible(true);
        return result;
    }

    private static Method contextualMethod(String name) throws Exception {
        try {
            return method(STATE, name);
        } catch (NoSuchMethodException error) {
            return method(STATE, name, GETTER, POSITION);
        }
    }

    private static Object invokeContext(Method method, Object state, Object view, Object position) throws Exception {
        return method.getParameterCount() == 0 ? method.invoke(state) : method.invoke(state, view, position);
    }

    private static Object offset(Object state, Object view, Object position) throws Exception {
        try {
            return method(STATE, "getOffset", POSITION).invoke(state, position);
        } catch (NoSuchMethodException error) {
            return method(STATE, "getOffset", GETTER, POSITION).invoke(state, view, position);
        }
    }

    private static Number dimension(Object dimensions, String name) throws Exception {
        String owner = "net.minecraft.world.entity.EntityDimensions";
        try {
            return (Number) method(owner, name).invoke(dimensions);
        } catch (NoSuchMethodException error) {
            return field(owner, name).getFloat(dimensions);
        }
    }

    private static int shape(Object value, double[] offset) throws Exception {
        List<double[]> boxes = new ArrayList<>();
        for (Object box : (List<?>) method("net.minecraft.world.phys.shapes.VoxelShape", "toAabbs").invoke(value)) {
            double[] coordinates = new double[6];
            for (int index = 0; index < 6; ++index) {
                coordinates[index] = field("net.minecraft.world.phys.AABB", new String[]{"minX", "minY", "minZ", "maxX", "maxY", "maxZ"}[index]).getDouble(box) - offset[index % 3];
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
        if (args.length != 5) {
            throw new IllegalArgumentException("Expected release, protocol, official mappings, provenance JSON and output path");
        }
        String release = args[0];
        int protocol = Integer.parseInt(args[1]);
        mappings(Path.of(args[2]));
        Map<?, ?> provenance = json.fromJson(Files.readString(Path.of(args[3])), Map.class);
        try (var input = ExtractGeometry.class.getClassLoader().getResourceAsStream("version.json")) {
            if (input == null) {
                throw new IllegalArgumentException("Runtime has no authoritative version identity");
            }
            Map<?, ?> version = json.fromJson(new String(input.readAllBytes(), java.nio.charset.StandardCharsets.UTF_8), Map.class);
            if (!release.equals(version.get("id")) || ((Number) version.get("protocol_version")).intValue() != protocol) {
                throw new IllegalArgumentException("Runtime release or protocol mismatch");
            }
        }
        method("net.minecraft.SharedConstants", "tryDetectVersion").invoke(null);
        method("net.minecraft.server.Bootstrap", "bootStrap").invoke(null);
        Class<?> stateType = type(STATE);
        Class<?> positionType = type(POSITION);
        Class<?> getterType = type(GETTER);
        Iterable<?> states = (Iterable<?>) field("net.minecraft.world.level.block.Block", "BLOCK_STATE_REGISTRY").get(null);
        Object air = states.iterator().next();
        Object zero = positionType.getConstructor(int.class, int.class, int.class).newInstance(0, 0, 0);
        Object view = Proxy.newProxyInstance(getterType.getClassLoader(), new Class<?>[]{getterType}, (object, method, values) -> {
            if (method.getReturnType() == stateType) {
                contextual = true;
                return air;
            }
            if (method.getReturnType() == type(FLUID)) {
                contextual = true;
                return method(STATE, "getFluidState").invoke(air);
            }
            if (method.getReturnType() == int.class) {
                contextual = true;
                return method.getName().equals(members.get("net.minecraft.world.level.LevelHeightAccessor/getHeight()")) ? 384 : -64;
            }
            if (method.isDefault()) {
                return InvocationHandler.invokeDefault(object, method, values);
            }
            contextual = true;
            return null;
        });
        Method outline = method(STATE, "getShape", GETTER, POSITION);
        Method collision = method(STATE, "getCollisionShape", GETTER, POSITION);
        Class<?> waterType = null;
        Class<?> lavaType = null;
        for (Object state : states) {
            if (state.toString().startsWith("Block{minecraft:water}")) {
                Object fluid = method(STATE, "getFluidState").invoke(state);
                waterType = method(FLUID, "getType").invoke(fluid).getClass().getSuperclass();
            }
            if (state.toString().startsWith("Block{minecraft:lava}")) {
                Object fluid = method(STATE, "getFluidState").invoke(state);
                lavaType = method(FLUID, "getType").invoke(fluid).getClass().getSuperclass();
            }
        }
        Object probe = positionType.getConstructor(int.class, int.class, int.class).newInstance(1, 0, 1);
        List<Object> blocks = new ArrayList<>();
        List<String> identities = new ArrayList<>();
        for (Object state : states) {
            double[] offset = new double[3];
            Object displacement = offset(state, view, zero);
            for (int axis = 0; axis < 3; ++axis) {
                offset[axis] = field("net.minecraft.world.phys.Vec3", new String[]{"x", "y", "z"}[axis]).getDouble(displacement);
            }
            List<Integer> ids = new ArrayList<>();
            int flags = 0;
            int shapeOffsets = 0;
            for (Method method : new Method[]{outline, collision}) {
                contextual = false;
                try {
                    Object first = method.invoke(state, view, zero);
                    Object second = method.invoke(state, view, probe);
                    Object probeDisplacement = offset(state, view, probe);
                    double[] probeOffset = new double[3];
                    for (int axis = 0; axis < 3; ++axis) {
                        probeOffset[axis] = field("net.minecraft.world.phys.Vec3", new String[]{"x", "y", "z"}[axis]).getDouble(probeDisplacement);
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
            int occlusion = shape(invokeContext(contextualMethod("getOcclusionShape"), state, view, zero), new double[3]);
            boolean opaque = (boolean) invokeContext(contextualMethod("isSolidRender"), state, view, zero);
            boolean hasOffset = (boolean) method(STATE, "hasOffsetFunction").invoke(state);
            Object fluid = method(STATE, "getFluidState").invoke(state);
            boolean emptyFluid = (boolean) method(FLUID, "isEmpty").invoke(fluid);
            Object fluidType = method(FLUID, "getType").invoke(fluid);
            int fluidKind = emptyFluid ? 0 : lavaType.isInstance(fluidType) ? 2 : waterType.isInstance(fluidType) ? 1 : 0;
            double fluidHeight = fluidKind == 0 ? 0 : ((Number) method(FLUID, "getOwnHeight").invoke(fluid)).doubleValue();
            blocks.add(Arrays.asList(ids.get(0), ids.get(1), occlusion, flags, opaque, hasOffset ? offset : new double[0], fluidKind, fluidHeight, shapeOffsets));
            identities.add(state.toString());
        }
        Map<String, Object> entities = new LinkedHashMap<>();
        Class<?> entityType = type("net.minecraft.world.entity.EntityType");
        for (Field field : entityType.getFields()) {
            if (field.getType() != entityType || !Modifier.isStatic(field.getModifiers())) {
                continue;
            }
            Object type = field.get(null);
            String name = (String) method("net.minecraft.world.entity.EntityType", "toShortString").invoke(type);
            Object dimensions = method("net.minecraft.world.entity.EntityType", "getDimensions").invoke(type);
            entities.put(name, Arrays.asList(dimension(dimensions, "width"), dimension(dimensions, "height")));
        }
        Map<String, Object> result = new LinkedHashMap<>();
        Path runtime = Path.of(type("net.minecraft.world.level.block.Block").getProtectionDomain().getCodeSource().getLocation().toURI());
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        try (var input = Files.newInputStream(runtime)) {
            byte[] buffer = new byte[65536];
            int size;
            while ((size = input.read(buffer)) != -1) {
                digest.update(buffer, 0, size);
            }
        }
        String runtimeDigest = HexFormat.of().formatHex(digest.digest());
        if (!runtimeDigest.equals(provenance.get("runtime_sha256"))) {
            throw new IllegalArgumentException("Runtime provenance mismatch");
        }
        result.put("runtime_sha256", runtimeDigest);
        result.put("format", 3);
        result.put("release", release);
        result.put("protocol", protocol);
        result.put("provenance", provenance);
        result.put("context", "vanilla empty collision context; neighbor-reading shapes are flagged");
        result.put("shapes", shapes);
        result.put("states", blocks);
        result.put("identities", identities);
        Map<String, Object> entityReport = new LinkedHashMap<>();
        entityReport.put("format", 2);
        entityReport.put("release", release);
        entityReport.put("protocol", protocol);
        entityReport.put("runtime_sha256", result.get("runtime_sha256"));
        entityReport.put("provenance", provenance);
        entityReport.put("dimensions", entities);
        Files.writeString(Path.of(args[4]).resolveSibling("EntityGeometry.json"), json.toJson(entityReport));
        try (GZIPOutputStream output = new GZIPOutputStream(Files.newOutputStream(Path.of(args[4])))) {
            output.write(json.toJson(result).getBytes(java.nio.charset.StandardCharsets.UTF_8));
        }
        System.err.println(blocks.size() + " block states, " + shapes.size() + " unique shapes, " + entities.size() + " entity types");
    }
}
