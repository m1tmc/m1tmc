// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.geometry;

import com.google.gson.Gson;
import com.google.gson.JsonObject;
import java.lang.invoke.MethodType;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.lang.reflect.ParameterizedType;
import java.lang.reflect.Proxy;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HexFormat;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.IntFunction;
import java.util.zip.GZIPOutputStream;

public class ExtractGeometry {
    private static final String POSITION = "net.minecraft.core.BlockPos";
    private static final String GETTER = "net.minecraft.world.level.BlockGetter";
    private static final String FLUID = "net.minecraft.world.level.material.FluidState";
    private static final String ENTITY = "net.minecraft.world.entity.Entity";
    private static final String ENTITY_TYPE = "net.minecraft.world.entity.EntityType";
    private static final String DIMENSIONS = "net.minecraft.world.entity.EntityDimensions";
    private static final String LIVING = "net.minecraft.world.entity.LivingEntity";
    private static final String PLAYER = "net.minecraft.world.entity.player.Player";
    private static final String POSE = "net.minecraft.world.entity.Pose";
    private static final String SALMON = "net.minecraft.world.entity.animal.Salmon";
    private static final String ZOMBIE = "net.minecraft.world.entity.monster.Zombie";
    private static final String AGEABLE = "net.minecraft.world.entity.AgeableMob";
    private static final String ZOGLIN = "net.minecraft.world.entity.monster.Zoglin";
    private static final int MAXIMUM_ENTITY_REPORT_BYTES = 128 * 1024;
    private static final String[] BOX_AXES = {"min_x", "min_y", "min_z", "max_x", "max_y", "max_z"};

    private static final List<Object> shapes = new ArrayList<>();
    private static final Map<String, Integer> shapeIds = new LinkedHashMap<>();
    private static final Gson json = new Gson();
    private static boolean contextual;
    private static String stateOwner = "net.minecraft.world.level.block.state.BlockBehaviour$BlockStateBase";
    private static final Map<String, String> classes = new LinkedHashMap<>();
    private static final Map<String, String> members = new LinkedHashMap<>();
    private static final Map<String, Object> eyeHeights = new LinkedHashMap<>();
    private static JsonObject legacy;

    public static void main(String[] args) throws Exception {
        boolean entitiesOnly = args.length > 0 && args[args.length - 1].equals("--entities");

        if (entitiesOnly) {
            args = Arrays.copyOf(args, args.length - 1);
        }

        if (args.length != 5 && args.length != 6) {
            throw new IllegalArgumentException("Expected release, protocol, official mappings, provenance JSON and output path");
        }

        String release = args[0];
        int protocol = Integer.parseInt(args[1]);
        Map<?, ?> provenance = json.fromJson(Files.readString(Path.of(args[3])), Map.class);

        JsonObject request = null;

        if (args.length == 6) {
            request = historicalAdapter(args, provenance);

            if (!legacy.has("flattened") || !legacy.get("flattened").getAsBoolean()) {
                if (entitiesOnly) {
                    bootstrap();
                    writeEntityReport(release, protocol, provenance, legacyEntities(request), Path.of(args[4]), legacyClass("entity"));
                    return;
                }

                extractLegacy(args, request, provenance);
                return;
            }

            for (var entry : legacy.getAsJsonObject("classes").entrySet()) {
                classes.put(entry.getKey(), entry.getValue().getAsString());
            }

            for (var entry : legacy.getAsJsonObject("members").entrySet()) {
                members.put(entry.getKey(), entry.getValue().getAsString());
            }
        } else {
            mappings(Path.of(args[2]));
        }

        if (!classes.isEmpty() && !classes.containsKey(stateOwner)) {
            stateOwner = "net.minecraft.world.level.block.state.BlockState";
        }

        if (legacy == null && !entitiesOnly) {
            try (var input = ExtractGeometry.class.getClassLoader().getResourceAsStream("version.json")) {
                if (input == null) {
                    throw new IllegalArgumentException("Runtime has no authoritative version identity");
                }

                Map<?, ?> version = json.fromJson(new String(input.readAllBytes(), StandardCharsets.UTF_8), Map.class);

                if (!release.equals(version.get("id")) || ((Number) version.get("protocol_version")).intValue() != protocol) {
                    throw new IllegalArgumentException("Runtime release or protocol mismatch");
                }
            }
        }

        bootstrap();

        if (entitiesOnly) {
            Class<?> runtimeClass = legacy == null ? type("net.minecraft.world.entity.EntityType")
                : legacyMethod("entity_create").getDeclaringClass();
            writeEntityReport(release, protocol, provenance, registryEntities(request), Path.of(args[4]), runtimeClass);
            return;
        }

        extractModern(release, protocol, request, provenance, Path.of(args[4]));
    }

    private static void extractModern(String release, int protocol, JsonObject request, Map<?, ?> provenance, Path destination) throws Exception {
        Class<?> stateType = type(stateOwner);
        Class<?> positionType = type(POSITION);
        Class<?> getterType = type(GETTER);

        Iterable<?> states = (Iterable<?>) field("net.minecraft.world.level.block.Block", "BLOCK_STATE_REGISTRY").get(null);
        Object air = states.iterator().next();
        Object zero = positionType.getConstructor(int.class, int.class, int.class).newInstance(0, 0, 0);

        Object view = Proxy.newProxyInstance(getterType.getClassLoader(), new Class<?>[]{getterType}, (object, method, values) -> {
            if (stateType.isAssignableFrom(method.getReturnType())) {
                contextual = true;
                return air;
            }

            if (method.getReturnType() == type(FLUID)) {
                contextual = true;
                return method(stateOwner, "getFluidState").invoke(air);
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

        Method outline = method(stateOwner, "getShape", GETTER, POSITION);
        Method collision = method(stateOwner, "getCollisionShape", GETTER, POSITION);

        Method fluidHeightMethod;

        try {
            fluidHeightMethod = method(FLUID, "getOwnHeight");
        } catch (NoSuchMethodException error) {
            fluidHeightMethod = method(FLUID, "getHeight", GETTER, POSITION);
        }

        Class<?> waterType = null;
        Class<?> lavaType = null;

        for (Object state : states) {
            if (state.toString().startsWith("Block{minecraft:water}")) {
                Object fluid = method(stateOwner, "getFluidState").invoke(state);
                waterType = method(FLUID, "getType").invoke(fluid).getClass().getSuperclass();
            }

            if (state.toString().startsWith("Block{minecraft:lava}")) {
                Object fluid = method(stateOwner, "getFluidState").invoke(state);
                lavaType = method(FLUID, "getType").invoke(fluid).getClass().getSuperclass();
            }
        }

        Object probe = positionType.getConstructor(int.class, int.class, int.class).newInstance(1, 0, 1);

        List<Object> blocks = new ArrayList<>();
        List<String> identities = new ArrayList<>();

        for (Object state : states) {
            if (legacy != null && ((Number) legacyMethod("encode_state").invoke(null, state)).intValue() != blocks.size()) {
                throw new IllegalArgumentException("Historical state registry order does not match its wire IDs");
            }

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
            boolean hasOffset = hasOffset(state);

            Object fluid = method(stateOwner, "getFluidState").invoke(state);
            boolean emptyFluid = (boolean) method(FLUID, "isEmpty").invoke(fluid);
            Object fluidType = method(FLUID, "getType").invoke(fluid);
            int fluidKind = emptyFluid ? 0 : lavaType.isInstance(fluidType) ? 2 : waterType.isInstance(fluidType) ? 1 : 0;
            double fluidHeight = fluidKind == 0 ? 0 : ((Number) invokeContext(fluidHeightMethod, fluid, view, zero)).doubleValue();

            blocks.add(Arrays.asList(ids.get(0), ids.get(1), occlusion, flags, opaque, hasOffset ? offset : new double[0], fluidKind, fluidHeight, shapeOffsets));
            identities.add(state.toString());
        }

        Map<String, Object> entities = registryEntities(request);

        Map<String, Object> result = new LinkedHashMap<>();
        result.put("format", 3);
        result.put("shapes", shapes);
        result.put("states", blocks);
        result.put("identities", identities);

        write(release, protocol, provenance, result, entities, destination, type("net.minecraft.world.level.block.Block"));
    }

    private static void extractLegacy(String[] args, JsonObject request, Map<?, ?> provenance) throws Exception {
        String release = args[0];
        int protocol = Integer.parseInt(args[1]);

        bootstrap();

        if (protocol < 47) {
            Map<String, Object> result = extractClassic(request);
            write(release, protocol, provenance, result, legacyEntities(request), Path.of(args[4]), legacyClass("block"));
            return;
        }

        boolean verifiedBounds = legacy.has("bounds_revision");
        Map<Object, double[]> baselines = new IdentityHashMap<>();

        if (verifiedBounds && protocol == 47) {
            for (int numeric = 0; numeric < request.getAsJsonArray("blocks").size(); numeric += 16) {
                Object block = legacyMethod("get_block").invoke(null, numeric >> 4);

                if (block != null && !baselines.containsKey(block)) {
                    baselines.put(block, classicBounds(block));
                }
            }
        }

        Object modelShapes = legacyClass("model_shapes").getConstructors()[0].newInstance(new Object[]{null});
        Object mapper = legacyMethod("mapper").invoke(modelShapes);
        Map<?, ?> models = (Map<?, ?>) legacyMethod("models").invoke(mapper);

        List<Object> blocks = new ArrayList<>();
        List<String> identities = new ArrayList<>();
        List<Object> locations = new ArrayList<>();

        Object airBlock = legacyMethod("get_block").invoke(null, 0);
        Object air = legacyMethod("from_meta").invoke(airBlock, 0);
        Object zero = legacyClass("position").getConstructor(int.class, int.class, int.class).newInstance(0, 0, 0);
        Object probe = legacyClass("position").getConstructor(int.class, int.class, int.class).newInstance(1, 0, 1);
        Object query = null;

        if (verifiedBounds) {
            query = legacyClass("box").getConstructor(double.class, double.class, double.class, double.class, double.class, double.class).newInstance(-2.0, -2.0, -2.0, 3.0, 3.0, 3.0);
        }

        int empty = registerShape(new ArrayList<>());
        int cube = registerShape(List.of(new double[]{0, 0, 0, 1, 1, 1}));

        var expected = request.getAsJsonArray("blocks");

        for (int numeric = 0; numeric < expected.size(); ++numeric) {
            String name = expected.get(numeric).getAsString();

            identities.add(name.isEmpty() ? "Block{}" : "Block{" + name + "}[block_id=" + (numeric >> 4) + ",metadata=" + (numeric & 15) + "]");
            Object location = null;

            int outline = -1;
            int collision = -1;
            int flags = 3;
            boolean opaque = false;
            int fluid = 0;
            double height = 0;

            if (!name.isEmpty()) {
                try {
                    Object block = legacyMethod("get_block").invoke(null, numeric >> 4);
                    Object state = legacyMethod("from_meta").invoke(block, numeric & 15);

                    int encoded = ((Number) legacyMethod("encode_state").invoke(null, state)).intValue();
                    int blockId = encoded & 4095;
                    int metadata = (encoded >> 12) & 15;

                    if (blockId == (numeric >> 4) && metadata == (numeric & 15)) {
                        Method opacity = legacyMethod("opaque");
                        Method full = legacyMethod("full_cube");

                        opaque = (boolean) opacity.invoke(block, opacity.getParameterCount() == 0 ? new Object[]{} : new Object[]{state}) &&
                            (boolean) full.invoke(block, full.getParameterCount() == 0 ? new Object[]{} : new Object[]{state});

                        final Object current = state;
                        Object[] currentPosition = {zero};
                        Object view = Proxy.newProxyInstance(legacyClass("view").getClassLoader(), new Class<?>[]{legacyClass("view")}, (object, method, values) -> {
                            if (method.getReturnType() == legacyClass("state") &&
                                values != null &&
                                values.length == 1) {
                                if (currentPosition[0].equals(values[0])) {
                                    return current;
                                }

                                contextual = true;
                                return air;
                            }

                            contextual = true;

                            if (method.getReturnType() == boolean.class) {
                                return false;
                            }

                            if (method.getReturnType() == int.class) {
                                return 0;
                            }

                            return null;
                        });

                        try {
                            Object actual = legacyMethod("actual_state").invoke(block, state, view, zero);
                            Object resource = models.get(actual);
                            location = resource == null ? null : resource.toString();
                        } catch (ReflectiveOperationException | RuntimeException error) {
                            location = null;
                        }

                        if (protocol != 47 || verifiedBounds) {
                            flags = 0;
                            int[] ids = {-1, -1};

                            for (int kind = 0; kind < 2; ++kind) {
                                contextual = false;

                                try {
                                    currentPosition[0] = zero;
                                    ids[kind] = verifiedBounds ? historicalBounds(kind, block, state, view, zero, new double[3], baselines.get(block), query)
                                        : legacyShape(kind == 0 ? "outline" : "collision", block, state, view, zero);

                                    if (verifiedBounds) {
                                        currentPosition[0] = probe;
                                    }

                                    int sample = verifiedBounds ? historicalBounds(kind, block, state, view, probe, new double[]{1, 0, 1}, baselines.get(block), query)
                                        : legacyShape(kind == 0 ? "outline" : "collision", block, state, view, probe);
                                    contextual = contextual || sample != ids[kind];
                                } catch (ReflectiveOperationException | RuntimeException error) {
                                    contextual = true;
                                }

                                if (contextual) {
                                    flags |= 1 << kind;
                                }
                            }

                            outline = ids[0];
                            collision = ids[1];
                        }

                        if (name.equals("minecraft:water") ||
                            name.equals("minecraft:flowing_water") ||
                            name.equals("minecraft:lava") ||
                            name.equals("minecraft:flowing_lava")) {
                            fluid = name.endsWith("water") ? 1 : 2;
                            height = 1 - ((Number) legacyMethod("fluid_height").invoke(null, numeric & 15)).doubleValue();
                            outline = collision = empty;
                            flags = 0;
                        }
                    }
                } catch (InvocationTargetException error) {
                }
            }

            blocks.add(Arrays.asList(outline, collision, opaque ? cube : -1, flags, opaque, new double[0], fluid, height, 0));
            locations.add(location);
        }

        Map<String, Object> result = new LinkedHashMap<>();
        result.put("format", 4);
        result.put("models", locations);
        result.put("states", blocks);
        result.put("identities", identities);
        result.put("shapes", shapes);

        write(release, protocol, provenance, result, legacyEntities(request), Path.of(args[4]), legacyClass("block"));
    }

    private static Map<String, Object> extractClassic(JsonObject request) throws Exception {
        List<Object> states = new ArrayList<>();
        List<String> identities = new ArrayList<>();
        List<Object> visuals = new ArrayList<>();
        Map<Object, double[]> baselines = new IdentityHashMap<>();

        Object registry = classicTextureRegistry();
        Object air = legacyMethod("get_block").invoke(null, 0);

        int empty = registerShape(new ArrayList<>());
        int cube = registerShape(List.of(new double[]{0, 0, 0, 1, 1, 1}));
        Object query = legacyMethod("box").invoke(null, -2.0, -2.0, -2.0, 3.0, 3.0, 3.0);

        Method ray = legacyMethod("ray");
        Method selection = legacyMethod("outline");
        Method appendCollision = legacyMethod("append_collision");
        Method boundsSetter = legacyMethod("bounds");
        String metadataMethod = legacyMethod("metadata").getName();

        var expected = request.getAsJsonArray("blocks");

        for (int numeric = 0; numeric < expected.size(); numeric += 16) {
            Object block = legacyMethod("get_block").invoke(null, numeric >> 4);

            if (!expected.get(numeric).getAsString().isEmpty() &&
                block != null &&
                ((Number) legacyMethod("block_id").invoke(null, block)).intValue() == (numeric >> 4)) {
                baselines.put(block, classicBounds(block));
                legacyMethod("register_icons").invoke(block, registry);
            }
        }

        for (int numeric = 0; numeric < expected.size(); ++numeric) {
            String name = expected.get(numeric).getAsString();

            identities.add(name.isEmpty() ? "Block{}" : "Block{" + name + "}[block_id=" + (numeric >> 4) + ",metadata=" + (numeric & 15) + "]");

            int outline = -1;
            int collision = -1;
            int flags = 3;
            boolean opaque = false;
            int fluid = 0;
            double height = 0;
            Object visual = null;

            Object block = legacyMethod("get_block").invoke(null, numeric >> 4);

            if (!name.isEmpty() &&
                block != null &&
                ((Number) legacyMethod("block_id").invoke(null, block)).intValue() == (numeric >> 4)) {
                double[] baseline = baselines.get(block);
                final int metadata = numeric & 15;
                int[] origin = {0, 0, 0};

                Class<?> viewType = legacyClass("view");
                Object view = Proxy.newProxyInstance(viewType.getClassLoader(), new Class<?>[]{viewType}, (object, method, values) -> {
                    boolean self = values != null &&
                        values.length >= 3 &&
                        values[0].equals(origin[0]) &&
                        values[1].equals(origin[1]) &&
                        values[2].equals(origin[2]);

                    if (method.getReturnType() == legacyClass("block")) {
                        contextual = contextual || !self;
                        return self ? block : air;
                    }

                    if (method.getName().equals(metadataMethod) && self) {
                        return metadata;
                    }

                    contextual = true;

                    if (method.getReturnType() == int.class) {
                        return 0;
                    }

                    if (method.getReturnType() == boolean.class) {
                        return false;
                    }

                    return null;
                });

                try {
                    restoreClassicBounds(block, baseline);
                    contextual = false;
                    boundsSetter.invoke(block, view, 0, 0, 0);
                    double[] bounds = classicBounds(block);
                    requireClassicBounds(bounds);

                    origin[0] = origin[2] = 1;
                    restoreClassicBounds(block, baseline);
                    boundsSetter.invoke(block, view, 1, 0, 1);
                    boolean dependent = contextual || !Arrays.equals(bounds, classicBounds(block));

                    origin[0] = origin[2] = 0;

                    if (!dependent && block.getClass().getMethod(boundsSetter.getName(), boundsSetter.getParameterTypes()).getDeclaringClass() != legacyClass("block")) {
                        restoreClassicBounds(block, new double[]{0.125, 0.25, 0.375, 0.875, 0.75, 0.625});
                        boundsSetter.invoke(block, view, 0, 0, 0);
                        dependent = contextual || !Arrays.equals(bounds, classicBounds(block));
                    }

                    restoreClassicBounds(block, bounds);

                    opaque = (boolean) legacyMethod("opaque").invoke(block) && (boolean) legacyMethod("full_cube").invoke(block);

                    if (!dependent &&
                        block.getClass().getMethod(ray.getName(), ray.getParameterTypes()).getDeclaringClass() == legacyClass("block") &&
                        block.getClass().getMethod(selection.getName(), selection.getParameterTypes()).getDeclaringClass() == legacyClass("block")) {
                        Object box = selection.invoke(block, null, 0, 0, 0);
                        outline = classicBoxes(box == null ? List.of() : List.of(box));
                        flags &= ~1;
                    }

                    if (!dependent) {
                        String owner = block.getClass().getMethod(appendCollision.getName(), appendCollision.getParameterTypes()).getDeclaringClass().getName();

                        boolean staticAppend = false;
                        for (var candidate : legacy.getAsJsonArray("static_collision_append")) {
                            staticAppend = staticAppend || candidate.getAsString().equals(owner);
                        }

                        if (staticAppend) {
                            try {
                                List<Object> boxes = new ArrayList<>();
                                appendCollision.invoke(block, null, 0, 0, 0, query, boxes, null);
                                collision = classicBoxes(boxes);
                                flags &= ~2;
                            } catch (ReflectiveOperationException | RuntimeException error) {
                                collision = -1;
                            }
                        }

                        restoreClassicBounds(block, bounds);
                        int renderType = ((Number) legacyMethod("render_type").invoke(block)).intValue();
                        boolean offset = false;

                        for (var id : legacy.getAsJsonArray("offset_cross_blocks")) {
                            offset = offset || id.getAsInt() == (numeric >> 4);
                        }

                        if (renderType == 0 || (renderType == 1 && !offset)) {
                            List<String> textures = classicTextures(block, metadata);

                            if (textures != null) {
                                int shape = renderType == 0 ? registerShape(List.of(bounds))
                                    : registerShape(List.of(new double[]{0.05, 0, 0.05, 0.95, 1, 0.95}));
                                visual = Arrays.asList(shape, renderType == 1, textures);
                            }
                        }
                    }

                    if (name.equals("minecraft:water") ||
                        name.equals("minecraft:flowing_water") ||
                        name.equals("minecraft:lava") ||
                        name.equals("minecraft:flowing_lava")) {
                        fluid = name.endsWith("water") ? 1 : 2;
                        height = 1 - ((Number) legacyMethod("fluid_height").invoke(null, metadata)).doubleValue();
                        outline = collision = empty;
                        flags = 0;
                    }
                } catch (ReflectiveOperationException | RuntimeException error) {
                    visual = null;
                } finally {
                    restoreClassicBounds(block, baseline);
                }
            }

            states.add(Arrays.asList(outline, collision, opaque ? cube : -1, flags, opaque, new double[0], fluid, height, 0));
            visuals.add(visual);
        }

        Map<String, Object> result = new LinkedHashMap<>();
        result.put("format", 4);
        result.put("models", new Object[states.size()]);
        result.put("visuals", visuals);
        result.put("states", states);
        result.put("identities", identities);
        result.put("shapes", shapes);

        return result;
    }

    private static Map<String, Object> legacyEntities(JsonObject request) throws Exception {
        Map<String, Object> entities = new LinkedHashMap<>();

        for (var entry : request.getAsJsonObject("entities").entrySet()) {
            try {
                Object entity = legacyMethod("entity_create").invoke(null, Integer.parseInt(entry.getKey()), null);

                if (entity == null) {
                    continue;
                }

                Object identity = legacyMethod("entity_name").invoke(null, entity);
                String name = identity == null ? "" : identity.toString().replaceFirst("^minecraft:", "");

                if (!name.equals(entry.getValue().getAsString())) {
                    throw new IllegalArgumentException("Legacy entity registry mismatch: " + entry.getKey());
                }

                entities.put(name, Arrays.asList(legacyField("width").getFloat(entity), legacyField("height").getFloat(entity)));
            } catch (InvocationTargetException error) {
            }
        }

        return entities;
    }

    private static Map<String, Object> registryEntities(JsonObject request) throws Exception {
        Map<String, Object> entities = new LinkedHashMap<>();
        Iterable<?> entityTypes;
        boolean ownedRegistry = legacy != null && legacy.getAsJsonObject("fields").has("entity_registry");
        Map<Object, Class<?>> entityClasses = legacy == null ? registeredEntityClasses() : Map.of();

        if (ownedRegistry) {
            entityTypes = (Iterable<?>) legacyField("entity_registry").get(null);
        } else {
            entityTypes = registry("ENTITY_TYPE");
        }

        for (Object type : entityTypes) {
            String name = (ownedRegistry ? legacyMethod("entity_key").invoke(null, type)
                : method("net.minecraft.core.Registry", "getKey", "java.lang.Object").invoke(entityTypes, type)).toString();

            if (!name.startsWith("minecraft:")) {
                throw new IllegalArgumentException("Unexpected non-vanilla entity identity");
            }

            name = name.substring("minecraft:".length());

            if (legacy != null && !classes.containsKey(ENTITY_TYPE)) {
                int id = ((Number) legacyMethod("entity_id").invoke(entityTypes, type)).intValue();
                var expected = request.getAsJsonObject("entities").get(Integer.toString(id));

                if (expected == null || !expected.getAsString().equals(name)) {
                    throw new IllegalArgumentException("Historical entity registry identity mismatch: " + id);
                }

                try {
                    Object entity = legacyMethod("entity_create").invoke(type, new Object[]{null});

                    if (entity != null) {
                        entities.put(name, Arrays.asList(legacyField("width").getFloat(entity), legacyField("height").getFloat(entity)));
                    }
                } catch (InvocationTargetException error) {
                }
            } else {
                Object dimensions = method(ENTITY_TYPE, "getDimensions").invoke(type);
                entities.put(name, Arrays.asList(dimension(dimensions, "width"), dimension(dimensions, "height")));

                Map<String, Object> eyes = new LinkedHashMap<>();

                try {
                    extractEyes(type, entityClasses.get(type), dimensions, eyes);
                } catch (ReflectiveOperationException | RuntimeException | LinkageError error) {
                }

                if (!eyes.isEmpty()) {
                    eyeHeights.put(name, eyes);
                }
            }
        }

        return entities;
    }

    private static Iterable<?> registry(String name) throws Exception {
        try {
            return (Iterable<?>) field("net.minecraft.core.registries.BuiltInRegistries", name).get(null);
        } catch (ClassNotFoundException | NoSuchFieldException error) {
            return (Iterable<?>) field("net.minecraft.core.Registry", name).get(null);
        }
    }

    private static Map<Object, Class<?>> registeredEntityClasses() throws Exception {
        Map<Object, Class<?>> implementations = new IdentityHashMap<>();
        Class<?> entityType = type(ENTITY_TYPE);

        try {
            for (Field entry : entityType.getFields()) {
                if (entry.getType() != entityType || !Modifier.isStatic(entry.getModifiers())) {
                    continue;
                }

                try {
                    if (entry.getGenericType() instanceof ParameterizedType declaration &&
                        declaration.getActualTypeArguments()[0] instanceof Class<?> implementation) {
                        implementations.put(entry.get(null), implementation);
                    }
                } catch (ReflectiveOperationException | RuntimeException | LinkageError error) {
                }
            }
        } catch (LinkageError error) {
        }

        return implementations;
    }

    private static void factoryEyeReference(Object entityType, Map<String, Object> eyes) throws Exception {
        Iterable<?> attributes = registry("ATTRIBUTE");
        Method getKey = method("net.minecraft.core.Registry", "getKey", "java.lang.Object");

        for (Object attribute : attributes) {
            String name = getKey.invoke(attributes, attribute).toString();

            if (name.equals("minecraft:scale") || name.equals("minecraft:generic.scale")) {
                return;
            }
        }

        Object factory = field(ENTITY_TYPE, "factory").get(entityType);
        Object entity = method(ENTITY_TYPE + "$EntityFactory", "create", ENTITY_TYPE, "net.minecraft.world.level.Level").invoke(factory, entityType, null);
        Object standing = field(POSE, "STANDING").get(null);

        if (entity != null && method(ENTITY, "getPose").invoke(entity) == standing) {
            float height = (float) method(ENTITY, "getEyeHeight", POSE).invoke(entity, standing);

            if (Float.isFinite(height) && Math.abs(height) <= 128) {
                eyes.put("reference", List.of(height, false));
            }
        }
    }

    private static void extractEyes(Object entityType, Class<?> implementation, Object dimensions, Map<String, Object> eyes) throws Exception {
        Method eye;

        try {
            eye = method(DIMENSIONS, "eyeHeight");
        } catch (NoSuchMethodException error) {
            factoryEyeReference(entityType, eyes);
            return;
        }

        if (implementation == null) {
            return;
        }

        boolean living = type(LIVING).isAssignableFrom(implementation);
        Method scale = method(DIMENSIONS, "scale", "float");
        Method poseDimensions = method(living ? LIVING : ENTITY, "getDimensions", POSE);

        if (!inherits(implementation, method(ENTITY, "getEyeHeight", POSE)) ||
            !inherits(implementation, method(ENTITY, "getEyeY")) ||
            (living && !inherits(implementation, method(LIVING, "getScale")))) {
            return;
        }

        if (living) {
            try {
                if (!inherits(implementation, method(LIVING, "sanitizeScale", "float"))) {
                    return;
                }
            } catch (NoSuchMethodException error) {
            }
        }

        eyes.put("reference", eyeMeasurement(eye, scale, dimensions, living));

        if (!inherits(implementation, poseDimensions)) {
            return;
        }

        boolean player = implementation == type(PLAYER);
        Method defaultDimensions = living ? method(LIVING, "getDefaultDimensions", POSE) : null;
        Method implementationDimensions = living ? implementationMethod(implementation, defaultDimensions) : null;
        boolean standardAge = living && inherits(implementation, method(LIVING, "getAgeScale"));
        boolean standard = !living || (standardAge && defaultDimensions.equals(implementationDimensions));
        Object sleeping = living ? field(POSE, "SLEEPING").get(null) : null;
        Map<?, ?> playerPoses = player ? (Map<?, ?>) field(PLAYER, "POSES").get(null) : Map.of();
        List<Object> babyEye = null;

        if (standard && living && supportsBabyState(implementation)) {
            float babyScale = field(LIVING, "DEFAULT_BABY_SCALE").getFloat(null);
            Object babyDimensions = scale.invoke(dimensions, babyScale);
            babyEye = eyeMeasurement(eye, scale, babyDimensions, true);
        } else if (living && implementationDimensions != null && !implementationDimensions.equals(defaultDimensions)) {
            Class<?> owner = implementationDimensions.getDeclaringClass();
            String mappedOwner = owner.getName();

            for (var entry : classes.entrySet()) {
                if (entry.getValue().equals(owner.getName())) {
                    mappedOwner = entry.getKey();
                    break;
                }
            }

            try {
                Field reference = field(mappedOwner, "BABY_DIMENSIONS");

                if (Modifier.isStatic(reference.getModifiers()) && reference.getType() == type(DIMENSIONS)) {
                    List<Object> sample = eyeMeasurement(eye, scale, reference.get(null), true);

                    if (mappedOwner.equals(ZOMBIE) && standardAge && inherits(owner.getSuperclass(), defaultDimensions)) {
                        standard = true;
                        babyEye = sample;
                    } else {
                        eyes.put("baby_reference", sample);
                    }
                }
            } catch (NoSuchFieldException error) {
            }
        }

        Map<String, Object> adult = new LinkedHashMap<>();
        Map<String, Object> baby = new LinkedHashMap<>();
        Method poseId = method(POSE, "id");

        for (Object pose : type(POSE).getEnumConstants()) {
            String id = String.valueOf(poseId.invoke(pose));

            if (pose == sleeping) {
                Object sample = eyeMeasurement(eye, scale, field(LIVING, "SLEEPING_DIMENSIONS").get(null), false);
                adult.put(id, sample);

                if (babyEye != null) {
                    baby.put(id, sample);
                }
            } else if (playerPoses.containsKey(pose)) {
                adult.put(id, eyeMeasurement(eye, scale, playerPoses.get(pose), true));
            } else if (standard) {
                adult.put(id, eyes.get("reference"));

                if (babyEye != null) {
                    baby.put(id, babyEye);
                }
            }
        }

        if (!adult.isEmpty()) {
            eyes.put("adult", adult);
        }

        if (!baby.isEmpty()) {
            eyes.put("baby", baby);
        }

        if (implementation.getName().equals(classes.getOrDefault(SALMON, SALMON)) &&
            inherits(implementation.getSuperclass(), method(LIVING, "getDefaultDimensions", POSE)) &&
            inherits(implementation, method(LIVING, "getAgeScale")) &&
            inherits(implementation, method(LIVING, "isBaby"))) {
            Map<String, Object> variants = salmonEyes(eye, scale, dimensions, sleeping, poseId);

            if (!variants.isEmpty()) {
                eyes.put("variant_serializer", "int");
                eyes.put("variants", variants);
            }
        }
    }

    private static boolean supportsBabyState(Class<?> implementation) throws Exception {
        if (inherits(implementation, method(AGEABLE, "isBaby")) && inherits(implementation, method(AGEABLE, "getAge"))) {
            return true;
        }

        return implementation.getName().equals(classes.getOrDefault(ZOGLIN, ZOGLIN));
    }

    private static Map<String, Object> salmonEyes(Method eye, Method scale, Object dimensions, Object sleeping, Method poseId) throws Exception {
        String variantType = SALMON + "$Variant";
        Object data = field(SALMON, "DATA_TYPE").get(null);
        Object serializer = method("net.minecraft.network.syncher.EntityDataAccessor", "serializer").invoke(data);
        Object integers = field("net.minecraft.network.syncher.EntityDataSerializers", "INT").get(null);

        if (serializer != integers) {
            return Map.of();
        }

        IntFunction<?> byId = (IntFunction<?>) field(variantType, "BY_ID").get(null);
        Method id = method(variantType, "id");
        Field boundingBoxScale = field(variantType, "boundingBoxScale");
        Map<String, Object> variants = new LinkedHashMap<>();

        for (Object variant : type(variantType).getEnumConstants()) {
            int key = (int) id.invoke(variant);

            if (byId.apply(key) != variant) {
                return Map.of();
            }

            Object scaled = scale.invoke(dimensions, boundingBoxScale.getFloat(variant));
            Object sample = eyeMeasurement(eye, scale, scaled, true);
            Map<String, Object> poses = new LinkedHashMap<>();

            for (Object pose : type(POSE).getEnumConstants()) {
                if (pose != sleeping) {
                    poses.put(String.valueOf(poseId.invoke(pose)), sample);
                }
            }

            variants.put(Integer.toString(key), poses);
        }

        return variants;
    }

    private static boolean inherits(Class<?> implementation, Method definition) {
        return definition.equals(implementationMethod(implementation, definition));
    }

    private static Method implementationMethod(Class<?> implementation, Method definition) {
        if (!definition.getDeclaringClass().isAssignableFrom(implementation)) {
            return null;
        }

        for (Class<?> current = implementation; current != definition.getDeclaringClass(); current = current.getSuperclass()) {
            try {
                return current.getDeclaredMethod(definition.getName(), definition.getParameterTypes());
            } catch (NoSuchMethodException error) {
            }
        }

        return definition;
    }

    private static List<Object> eyeMeasurement(Method eye, Method scale, Object dimensions, boolean appliesScale) throws Exception {
        float height = (float) eye.invoke(dimensions);
        float doubled = appliesScale ? (float) eye.invoke(scale.invoke(dimensions, 2.0f)) : height;

        if (!Float.isFinite(height) || Math.abs(height) > 128 || (doubled != height && doubled != height * 2)) {
            throw new IllegalArgumentException("Unusable entity eye measurement");
        }

        return List.of(height, doubled != height);
    }

    private static JsonObject historicalAdapter(String[] args, Map<?, ?> provenance) throws Exception {
        String release = args[0];
        int protocol = Integer.parseInt(args[1]);
        var adapters = json.fromJson(Files.readString(Path.of(args[2])), JsonObject.class);
        legacy = adapters.getAsJsonObject("releases").getAsJsonObject(release);

        var request = json.fromJson(Files.readString(Path.of(args[5])), JsonObject.class);

        if (legacy == null ||
            legacy.get("protocol").getAsInt() != protocol ||
            !request.get("release").getAsString().equals(release) ||
            request.get("protocol").getAsInt() != protocol) {
            throw new IllegalArgumentException("No verified historical adapter for this exact release");
        }

        if (!legacy.get("client_sha1").getAsString().equals(provenance.get("client_sha1")) ||
            !legacy.get("client_sha256").getAsString().equals(provenance.get("runtime_sha256")) ||
            !legacy.get("server_sha1").getAsString().equals(provenance.get("server_sha1")) ||
            (legacy.has("metadata_sha1") && !legacy.get("metadata_sha1").getAsString().equals(provenance.get("metadata_sha1")))) {
            throw new IllegalArgumentException("Historical runtime provenance mismatch");
        }

        return request;
    }

    private static int historicalBounds(int kind, Object block, Object state, Object view, Object position, double[] origin, double[] baseline, Object query) throws Exception {
        if (baseline == null && kind == 0) {
            return legacyShape("outline", block, state, view, position);
        }

        try {
            double[] bounds = null;
            if (baseline != null) {
                restoreClassicBounds(block, baseline);

                Method setter = legacyMethod("bounds");
                setter.invoke(block, view, position);

                bounds = classicBounds(block);
                requireClassicBounds(bounds);

                if (block.getClass().getMethod(setter.getName(), setter.getParameterTypes()).getDeclaringClass() != legacyClass("block")) {
                    restoreClassicBounds(block, new double[]{0.125, 0.25, 0.375, 0.875, 0.75, 0.625});
                    setter.invoke(block, view, position);
                    contextual = contextual || !Arrays.equals(bounds, classicBounds(block));
                }

                restoreClassicBounds(block, bounds);

                if (contextual) {
                    return -1;
                }
            }

            if (kind == 0) {
                if (approvedOwner("selection_from_bounds", block, legacyMethod("outline")) &&
                    approvedOwner("selection_from_bounds", block, legacyMethod("ray"))) {
                    return registerShape(List.of(bounds));
                }
            } else {
                Method append = legacyMethod("append_collision");
                Method collision = legacyMethod("collision");
                boolean ordinaryAppend = approvedOwner("collision_append", block, append);
                boolean baseAppend = block.getClass().getMethod(append.getName(), append.getParameterTypes()).getDeclaringClass() == legacyClass("block");

                if (bounds != null &&
                    (baseAppend || approvedOwner("prepared_append", block, append)) &&
                    approvedOwner("collision_from_bounds", block, collision)) {
                    return registerShape(List.of(bounds));
                }

                if (ordinaryAppend && approvedOwner("collision_getters", block, collision)) {
                    if (approvedOwner("collision_uses_outline", block, collision)) {
                        legacyMethod("outline").invoke(block, state, view, position);

                        if (contextual) {
                            return -1;
                        }
                    }

                    List<Object> boxes = new ArrayList<>();

                    if (baseline != null) {
                        append.invoke(block, null, position, state, query, boxes, null);
                    } else {
                        append.invoke(block, state, null, position, query, boxes, null);
                    }

                    return boxShape(boxes, origin);
                }
            }

            contextual = true;
            return -1;
        } finally {
            if (baseline != null) {
                restoreClassicBounds(block, baseline);
            }
        }
    }

    private static int legacyShape(String kind, Object block, Object state, Object view, Object position) throws Exception {
        Method bounds = legacyMethod(kind);
        Method execution = legacyMethod(kind.equals("outline") ? "ray" : "append_collision");

        if (!bounds.getParameterTypes()[1].isInterface() ||
            block.getClass().getMethod(execution.getName(), execution.getParameterTypes()).getDeclaringClass() != legacyClass("block")) {
            contextual = true;
            return -1;
        }

        Object box = bounds.invoke(block, state, view, position);
        List<double[]> boxes = new ArrayList<>();

        if (box != null) {
            double[] coordinates = new double[6];

            for (int axis = 0; axis < 6; ++axis) {
                coordinates[axis] = legacyField(BOX_AXES[axis]).getDouble(box);
            }

            boxes.add(coordinates);
        }

        return registerShape(boxes);
    }

    private static Object classicTextureRegistry() throws Exception {
        Class<?> iconType = legacyClass("texture");
        String nameMethod = legacyMethod("texture_name").getName();
        Class<?> registryType = legacyClass("texture_registry");

        return Proxy.newProxyInstance(registryType.getClassLoader(), new Class<?>[]{registryType}, (object, method, values) -> {
            if (method.getReturnType() != iconType ||
                values == null ||
                values.length != 1 ||
                !(values[0] instanceof String)) {
                throw new UnsupportedOperationException("Unexpected texture registration contract");
            }

            String name = (String) values[0];
            return Proxy.newProxyInstance(iconType.getClassLoader(), new Class<?>[]{iconType}, (icon, accessor, arguments) -> {
                if (accessor.getName().equals(nameMethod) || accessor.getName().equals("toString")) {
                    return name;
                }

                if (accessor.getName().equals("equals")) {
                    return icon == arguments[0];
                }

                if (accessor.getName().equals("hashCode")) {
                    return System.identityHashCode(icon);
                }

                throw new UnsupportedOperationException("Texture coordinates are not needed for face identity extraction");
            });
        });
    }

    private static List<String> classicTextures(Object block, int metadata) throws Exception {
        List<String> textures = new ArrayList<>();

        for (int face : new int[]{4, 5, 0, 1, 2, 3}) {
            Object icon = legacyMethod("get_icon").invoke(block, face, metadata);

            if (icon == null) {
                return null;
            }

            String name = (String) legacyMethod("texture_name").invoke(icon);
            name = name.replaceFirst("^minecraft:", "");
            if (!name.startsWith("blocks/")) {
                name = "blocks/" + name;
            }

            textures.add("minecraft:" + name);
        }

        return textures;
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

        return registerShape(boxes);
    }

    private static int registerShape(List<double[]> boxes) {
        String key = json.toJson(boxes);

        if (!shapeIds.containsKey(key)) {
            shapeIds.put(key, shapes.size());
            shapes.add(boxes);
        }

        return shapeIds.get(key);
    }

    private static int classicBoxes(List<?> values) throws Exception {
        return boxShape(values, new double[3]);
    }

    private static int boxShape(List<?> values, double[] origin) throws Exception {
        List<double[]> boxes = new ArrayList<>();

        for (Object value : values) {
            if (value != null) {
                double[] bounds = new double[6];

                for (int axis = 0; axis < 6; ++axis) {
                    bounds[axis] = legacyField(BOX_AXES[axis]).getDouble(value) - origin[axis % 3];
                }

                requireClassicBounds(bounds);
                boxes.add(bounds);
            }
        }

        return registerShape(boxes);
    }

    private static double[] classicBounds(Object block) throws Exception {
        double[] bounds = new double[6];

        for (int axis = 0; axis < 6; ++axis) {
            bounds[axis] = legacyField("bounds_" + BOX_AXES[axis]).getDouble(block);
        }

        return bounds;
    }

    private static void restoreClassicBounds(Object block, double[] bounds) throws Exception {
        for (int axis = 0; axis < 6; ++axis) {
            legacyField("bounds_" + BOX_AXES[axis]).setDouble(block, bounds[axis]);
        }
    }

    private static void requireClassicBounds(double[] bounds) {
        for (int axis = 0; axis < 3; ++axis) {
            if (!Double.isFinite(bounds[axis]) ||
                !Double.isFinite(bounds[axis + 3]) ||
                bounds[axis] > bounds[axis + 3]) {
                throw new IllegalArgumentException("Unusable historical bounds for this metadata state");
            }
        }
    }

    private static boolean approvedOwner(String policy, Object block, Method method) throws Exception {
        if (!legacy.has(policy)) {
            return false;
        }

        String owner = block.getClass().getMethod(method.getName(), method.getParameterTypes()).getDeclaringClass().getName();

        for (var candidate : legacy.getAsJsonArray(policy)) {
            if (candidate.getAsString().equals(owner)) {
                return true;
            }
        }

        return false;
    }

    private static void bootstrap() throws Exception {
        if (legacy != null) {
            legacyMethod("bootstrap").invoke(null);
            return;
        }

        try {
            method("net.minecraft.SharedConstants", "tryDetectVersion").invoke(null);
        } catch (NoSuchMethodException error) {
            method("net.minecraft.SharedConstants", "getCurrentVersion").invoke(null);
        }

        method("net.minecraft.server.Bootstrap", "bootStrap").invoke(null);
    }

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

    private static Class<?> legacyClass(String alias) throws Exception {
        return Class.forName(legacy.getAsJsonObject("classes").get(alias).getAsString());
    }

    private static Method legacyMethod(String alias) throws Exception {
        var entry = legacy.getAsJsonObject("methods").getAsJsonArray(alias);
        var signature = MethodType.fromMethodDescriptorString(entry.get(2).getAsString(), ExtractGeometry.class.getClassLoader());
        Method result = Class.forName(entry.get(0).getAsString()).getMethod(entry.get(1).getAsString(), signature.parameterArray());

        result.setAccessible(true);

        return result;
    }

    private static Field legacyField(String alias) throws Exception {
        var entry = legacy.getAsJsonObject("fields").getAsJsonArray(alias);
        Field result = Class.forName(entry.get(0).getAsString()).getDeclaredField(entry.get(1).getAsString());

        result.setAccessible(true);

        return result;
    }

    private static Class<?> type(String name) throws Exception {
        if (name.equals("float")) {
            return float.class;
        }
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

        Class<?> declaring = type(owner);
        String member = runtime == null ? name : runtime;

        try {
            return declaring.getMethod(member, parameters);
        } catch (NoSuchMethodException error) {
            Method declared = declaring.getDeclaredMethod(member, parameters);
            declared.setAccessible(true);

            return declared;
        }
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
            return method(stateOwner, name);
        } catch (NoSuchMethodException error) {
            return method(stateOwner, name, GETTER, POSITION);
        }
    }

    private static Object invokeContext(Method method, Object state, Object view, Object position) throws Exception {
        return method.getParameterCount() == 0 ? method.invoke(state) : method.invoke(state, view, position);
    }

    private static Object offset(Object state, Object view, Object position) throws Exception {
        try {
            return method(stateOwner, "getOffset", POSITION).invoke(state, position);
        } catch (NoSuchMethodException error) {
            return method(stateOwner, "getOffset", GETTER, POSITION).invoke(state, view, position);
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

    private static boolean hasOffset(Object state) throws Exception {
        try {
            return (boolean) method(stateOwner, "hasOffsetFunction").invoke(state);
        } catch (NoSuchMethodException error) {
            Object block = method(stateOwner, "getBlock").invoke(state);

            String owner = classes.containsKey("net.minecraft.world.level.block.state.BlockBehaviour")
                ? "net.minecraft.world.level.block.state.BlockBehaviour" : "net.minecraft.world.level.block.Block";

            Object offsetType = members.containsKey(stateOwner + "/getOffsetType()")
                ? method(stateOwner, "getOffsetType").invoke(state)
                : method(owner, "getOffsetType").invoke(block);
            return offsetType != field(owner + "$OffsetType", "NONE").get(null);
        }
    }

    private static void write(String release, int protocol, Map<?, ?> provenance, Map<String, Object> result, Map<String, Object> entities, Path destination, Class<?> blockType) throws Exception {
        String runtimeDigest = verifiedRuntime(provenance, blockType);
        result.put("runtime_sha256", runtimeDigest);
        result.put("release", release);
        result.put("protocol", protocol);
        result.put("provenance", provenance);
        result.put("context", "vanilla empty collision context; neighbor-reading shapes are flagged");

        writeEntityReport(release, protocol, provenance, entities, destination.resolveSibling("EntityGeometry.json"), blockType);

        try (GZIPOutputStream output = new GZIPOutputStream(Files.newOutputStream(destination))) {
            output.write(json.toJson(result).getBytes(StandardCharsets.UTF_8));
        }

        System.err.println(((List<?>) result.get("states")).size() + " block states, " + shapes.size() + " unique shapes, " + entities.size() + " entity types");
    }

    private static void writeEntityReport(String release, int protocol, Map<?, ?> provenance, Map<String, Object> entities, Path destination, Class<?> runtimeClass) throws Exception {
        Map<String, Object> entityReport = new LinkedHashMap<>();
        entityReport.put("format", provenance.containsKey("client_sha1") ? 3 : 2);
        entityReport.put("release", release);
        entityReport.put("protocol", protocol);
        entityReport.put("runtime_sha256", verifiedRuntime(provenance, runtimeClass));
        entityReport.put("provenance", provenance);
        entityReport.put("dimensions", entities);
        entityReport.put("eye_height_version", 1);
        Map<String, Object> boundedEyes = new LinkedHashMap<>();
        entityReport.put("eye_heights", boundedEyes);

        int remaining = MAXIMUM_ENTITY_REPORT_BYTES - json.toJson(entityReport).getBytes(StandardCharsets.UTF_8).length;

        for (var entry : eyeHeights.entrySet()) {
            int withBraces = json.toJson(Map.of(entry.getKey(), entry.getValue())).getBytes(StandardCharsets.UTF_8).length;
            int size = withBraces - 2 + (boundedEyes.isEmpty() ? 0 : 1);

            if (size <= remaining) {
                boundedEyes.put(entry.getKey(), entry.getValue());
                remaining -= size;
            }
        }

        Files.writeString(destination, json.toJson(entityReport));
    }

    private static String verifiedRuntime(Map<?, ?> provenance, Class<?> runtimeClass) throws Exception {
        Path runtime = Path.of(runtimeClass.getProtectionDomain().getCodeSource().getLocation().toURI());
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

        return runtimeDigest;
    }
}
