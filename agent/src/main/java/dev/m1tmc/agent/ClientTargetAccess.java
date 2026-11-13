// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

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
    private final Method[] axes = new Method[3];
    private final ClientEntityBindings bindings = new ClientEntityBindings();

    ClientTargetAccess(ClassLoader loader, ClientMappings mappings) throws Exception {
        hit = mappings.field(loader, "net.minecraft.client.Minecraft", "hitResult");
        entityWorld = mappings.field(loader, "net.minecraft.world.entity.Entity", "level");
        entityId = mappings.method(loader, "net.minecraft.world.entity.Entity", "getId()");
        worldEntity = mappings.method(loader, "net.minecraft.world.level.Level", "getEntity(int)", int.class);
        kind = mappings.method(loader, "net.minecraft.world.phys.HitResult", "getType()");
        location = mappings.method(loader, "net.minecraft.world.phys.HitResult", "getLocation()");
        position = mappings.method(loader, "net.minecraft.world.phys.BlockHitResult", "getBlockPos()");
        hitEntity = mappings.method(loader, "net.minecraft.world.phys.EntityHitResult", "getEntity()");
        if (mappings.hasMember("net.minecraft.world.level.Level", "dimension()")) {
            worldDimension = mappings.method(loader, "net.minecraft.world.level.Level", "dimension()");
            dimensionLocation = mappings.method(loader, "net.minecraft.resources.ResourceKey", "location()");
            entityDimension = null;
            dimensionId = null;
        } else {
            worldDimension = null;
            dimensionLocation = null;
            entityDimension = mappings.field(loader, "net.minecraft.world.entity.Entity", "dimension");
            dimensionId = mappings.method(loader, "net.minecraft.world.level.dimension.DimensionType", "getId()");
        }
        String[] names = {"x", "y", "z"};
        String[] getters = {"getX()", "getY()", "getZ()"};
        for (int axis = 0; axis < 3; ++axis) {
            vector[axis] = mappings.field(loader, "net.minecraft.world.phys.Vec3", names[axis]);
            axes[axis] = mappings.method(loader, "net.minecraft.core.Vec3i", getters[axis]);
        }
    }

    ClientInputCapture.LegacyView snapshot(Object client, ClientInputCapture.Context context, double[][] ray) throws Exception {
        if (entityWorld.get(context.player) != context.level) {
            throw new IOException("Client player belongs to a different world");
        }
        int dimension;
        if (worldDimension == null) {
            dimension = ((Number)dimensionId.invoke(entityDimension.get(context.player))).intValue();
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
            String name = ((Enum<?>)kind.invoke(result)).name();
            if (name.equals("BLOCK")) {
                Object block = position.invoke(result);
                for (int axis = 0; axis < 3; ++axis) {
                    target[axis] = ((Number)axes[axis].invoke(block)).intValue();
                }
                type = 1;
            } else if (name.equals("ENTITY")) {
                Object entity = hitEntity.invoke(result);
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
                Object value = location.invoke(result);
                for (int axis = 0; axis < 3; ++axis) {
                    point[axis] = vector[axis].getDouble(value);
                    if (!Double.isFinite(point[axis]) || Math.abs(point[axis]) > 30000000) {
                        throw new IOException("Invalid client hit vector");
                    }
                }
            }
        }
        return new ClientInputCapture.LegacyView(context, ray, dimension,
            ((Number)entityId.invoke(context.player)).intValue(), type, target, point, binding);
    }
}
