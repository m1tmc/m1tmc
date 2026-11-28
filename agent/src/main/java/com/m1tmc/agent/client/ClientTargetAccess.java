// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

final class ClientTargetAccess {
    private final Field hit;
    private final Field entityWorld;
    private final Field entityDimension;
    private final Field[] vector = new Field[3];
    private final Method kind;
    private final Method location;
    private final Method position;
    private final Method hitEntity;
    private final Method entityId;
    private final Method worldEntity;
    private final Method worldDimension;
    private final Method dimensionLocation;
    private final Method dimensionId;
    private final Field kindField;
    private final Field locationField;
    private final Field hitEntityField;
    private final Field rendererClient;
    private final Field clientMouse;
    private final Method cameraEntity;
    private final Method eye;
    private final Method direction;
    private final Method[] axes = new Method[3];
    private final ClientEntityBindings bindings = new ClientEntityBindings();

    private ClientInputCapture.Context rayContext;
    private double[][] targetingRay;
    private long targetingTime;

    ClientTargetAccess(ClassLoader loader, ClientMappings mappings) throws Exception {
        hit = mappings.field(loader, "net.minecraft.client.Minecraft", "hitResult");
        entityWorld = mappings.field(loader, "net.minecraft.world.entity.Entity", "level");
        entityId = mappings.method(loader, "net.minecraft.world.entity.Entity", "getId()");
        worldEntity = mappings.method(loader, "net.minecraft.world.level.Level", "getEntity(int)", int.class);

        if (mappings.preCamera()) {
            kind = null;
            location = null;
            hitEntity = null;

            kindField = mappings.field(loader, "net.minecraft.world.phys.HitResult", "type");
            locationField = mappings.field(loader, "net.minecraft.world.phys.HitResult", "location");
            hitEntityField = mappings.field(loader, "net.minecraft.world.phys.HitResult", "entity");
            position = mappings.method(loader, "net.minecraft.world.phys.HitResult", "getBlockPos()");

            rendererClient = mappings.field(loader, "net.minecraft.client.renderer.GameRenderer", "minecraft");
            clientMouse = mappings.field(loader, "net.minecraft.client.Minecraft", "mouseHandler");

            cameraEntity = mappings.method(loader, "net.minecraft.client.Minecraft", "getCameraEntity()");
            eye = mappings.method(loader, "net.minecraft.world.entity.Entity", "getEyePosition(float)", float.class);
            direction = mappings.method(loader, "net.minecraft.world.entity.Entity", "getViewVector(float)", float.class);
        } else {
            kind = mappings.method(loader, "net.minecraft.world.phys.HitResult", "getType()");
            location = mappings.method(loader, "net.minecraft.world.phys.HitResult", "getLocation()");
            position = mappings.method(loader, "net.minecraft.world.phys.BlockHitResult", "getBlockPos()");
            hitEntity = mappings.method(loader, "net.minecraft.world.phys.EntityHitResult", "getEntity()");

            kindField = null;
            locationField = null;
            hitEntityField = null;

            rendererClient = null;
            clientMouse = null;

            cameraEntity = null;
            eye = null;
            direction = null;
        }

        if (mappings.hasMember("net.minecraft.world.level.Level", "dimension()")) {
            worldDimension = mappings.method(loader, "net.minecraft.world.level.Level", "dimension()");
            dimensionLocation = mappings.method(loader, "net.minecraft.resources.ResourceKey", mappings.firstMember("net.minecraft.resources.ResourceKey", "location()", "identifier()"));
            entityDimension = null;
            dimensionId = null;
        } else {
            worldDimension = null;
            dimensionLocation = null;
            entityDimension = mappings.field(loader, "net.minecraft.world.entity.Entity", "dimension");
            dimensionId = entityDimension.getType() == int.class ? null
                : mappings.method(loader, "net.minecraft.world.level.dimension.DimensionType", "getId()");
        }

        String[] names = {"x", "y", "z"};
        String[] getters = {"getX()", "getY()", "getZ()"};

        for (int axis = 0; axis < 3; ++axis) {
            vector[axis] = mappings.field(loader, "net.minecraft.world.phys.Vec3", names[axis]);
            axes[axis] = mappings.method(loader, "net.minecraft.core.Vec3i", getters[axis]);
        }
    }

    Object mouse(Object renderer) throws Exception {
        return clientMouse.get(rendererClient.get(renderer));
    }

    void targetingFrame(Object client, ClientInputCapture.Context context, float partialTick) throws Exception {
        clear();

        if (context == null || !Float.isFinite(partialTick) || partialTick < 0 || partialTick > 1) {
            return;
        }

        Object camera = cameraEntity.invoke(client);

        if (camera == null || entityWorld.get(camera) != context.level) {
            return;
        }

        targetingRay = new double[][] {
            vector(eye.invoke(camera, partialTick)),
            vector(direction.invoke(camera, 1.0f))
        };

        double length = 0;

        for (double component : targetingRay[1]) {
            length += component * component;
        }

        if (Math.abs(length - 1) > 0.001) {
            clear();
            throw new IOException("Invalid vanilla targeting direction");
        }

        rayContext = context;
        targetingTime = System.nanoTime();
    }

    double[][] ray(ClientInputCapture.Context context) throws IOException {
        if (
            !ClientInputCapture.sameContext(rayContext, context) ||
            targetingRay == null ||
            System.nanoTime() - targetingTime > ClientInputCapture.TARGET_FRAME_NANOS
        ) {
            clear();
            throw new IOException("No current vanilla targeting frame");
        }

        return targetingRay;
    }

    void clear() {
        rayContext = null;
        targetingRay = null;
    }

    private double[] vector(Object value) throws Exception {
        double[] point = new double[3];

        for (int axis = 0; axis < 3; ++axis) {
            point[axis] = vector[axis].getDouble(value);

            if (!Double.isFinite(point[axis]) || Math.abs(point[axis]) > 30000000) {
                throw new IOException("Invalid client targeting vector");
            }
        }

        return point;
    }

    ClientInputCapture.TargetSnapshot snapshot(Object client, ClientInputCapture.Context context, double[][] ray) throws Exception {
        if (entityWorld.get(context.player) != context.level) {
            throw new IOException("Client player belongs to a different world");
        }

        int dimension;
        if (worldDimension == null) {
            dimension = dimensionId == null ? entityDimension.getInt(context.player)
                : ((Number)dimensionId.invoke(entityDimension.get(context.player))).intValue();
        } else {
            String name = dimensionLocation.invoke(worldDimension.invoke(context.level)).toString();

            if (name.equals("minecraft:overworld")) {
                dimension = 0;
            } else if (name.equals("minecraft:the_nether")) {
                dimension = -1;
            } else if (name.equals("minecraft:the_end")) {
                dimension = 1;
            } else {
                return null;
            }
        }

        if (dimension < -1 || dimension > 1) {
            return null;
        }

        int type = 0;
        int[] target = new int[3];
        double[] point = new double[3];
        ClientEntityBindings.Binding binding = null;

        Object result = hit.get(client);

        if (result != null) {
            String name = ((Enum<?>)(kind == null ? kindField.get(result) : kind.invoke(result))).name();

            if (name.equals("BLOCK")) {
                Object block = position.invoke(result);

                for (int axis = 0; axis < 3; ++axis) {
                    target[axis] = ((Number)axes[axis].invoke(block)).intValue();
                }

                type = 1;
            } else if (name.equals("ENTITY")) {
                Object entity = hitEntity == null ? hitEntityField.get(result) : hitEntity.invoke(result);

                if (entity != null && entityWorld.get(entity) == context.level) {
                    int id = ((Number)entityId.invoke(entity)).intValue();

                    if (worldEntity.invoke(context.level, id) == entity) {
                        binding = bindings.bind(context.level, entity);
                        target[0] = id;
                        type = 2;
                    }
                }
            }

            if (type != 0) {
                point = vector(location == null ? locationField.get(result) : location.invoke(result));
            }
        }

        int playerId = ((Number)entityId.invoke(context.player)).intValue();

        return new ClientInputCapture.TargetSnapshot(context, ray, dimension, playerId, type, target, point, binding);
    }
}
