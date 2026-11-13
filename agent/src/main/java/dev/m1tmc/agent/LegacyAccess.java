// SPDX-License-Identifier: MPL-2.0

package dev.m1tmc.agent;

import java.io.IOException;
import java.lang.ref.WeakReference;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;

final class LegacyAccess implements ClientInputCapture.Access {
    private static final String CLIENT = "net.minecraft.client.Minecraft";
    private static final int MAXIMUM_ENTITY_BINDINGS = 256;

    static final class EntityBinding {
        final WeakReference<Object> entity;
        final long token;
        private final AtomicLong lifetime = new AtomicLong();

        EntityBinding(Object entity, long token) {
            this.entity = new WeakReference<>(entity);
            this.token = token;
        }

        void acknowledge(long next) {
            lifetime.updateAndGet(previous -> previous < 0 || (previous != 0 && previous != next) ? -1 : next);
        }

        long confirmedLifetime() { return Math.max(0, lifetime.get()); }
    }
    private final Field world;
    private final Field player;
    private final Field screen;
    private final Field focused;
    private final Field rendererClient;
    private final Field cameraField;
    private final Field hit;
    private final Field hitKind;
    private final Field hitPoint;
    private final Field hitEntity;
    private final Field entityWorld;
    private final Field dimension;
    private final Field[] vector;
    private final Field[] coordinates;
    private final Method connection;
    private final Method cameraMethod;
    private final Method origin;
    private final Method direction;
    private final Method position;
    private final Method[] axes;
    private final Method entityId;
    private final Method worldEntity;
    private final Method button;
    private final Method pressed;
    private final Method grabbed;
    private final Method active;
    private final boolean[] down = new boolean[2];
    private volatile ClientInputCapture.LegacyView view;
    private final ArrayList<EntityBinding> entityBindings = new ArrayList<>();
    private WeakReference<Object> bindingWorld = new WeakReference<>(null);
    private long entityToken;
    private Thread clientThread;

    LegacyAccess(ClassLoader loader, ClientMappings mappings) throws Exception {
        world = mappings.field(loader, CLIENT, "world");
        player = mappings.field(loader, CLIENT, "player");
        screen = mappings.field(loader, CLIENT, "screen");
        focused = mappings.field(loader, CLIENT, "focused");
        rendererClient = mappings.field(loader, "legacy.Renderer", "client");
        connection = mappings.method(loader, CLIENT, "getConnection()");
        boolean integerCoordinates = mappings.hasMember("legacy.Hit", "x");
        cameraField = integerCoordinates ? mappings.field(loader, CLIENT, "camera") : null;
        cameraMethod = integerCoordinates ? null : mappings.method(loader, CLIENT, "camera()");
        String cameraOwner = integerCoordinates ? "legacy.LivingEntity" : "legacy.Entity";
        origin = mappings.method(loader, cameraOwner, "origin(float)", float.class);
        direction = mappings.method(loader, cameraOwner, "direction(float)", float.class);
        hit = mappings.field(loader, CLIENT, "hit");
        hitKind = mappings.field(loader, "legacy.Hit", "kind");
        hitPoint = mappings.field(loader, "legacy.Hit", "point");
        hitEntity = mappings.field(loader, "legacy.Hit", "entity");
        entityWorld = mappings.field(loader, "legacy.Entity", "world");
        dimension = mappings.field(loader, "legacy.Entity", "dimension");
        entityId = mappings.method(loader, "legacy.Entity", "id()");
        worldEntity = mappings.method(loader, "legacy.World", "entity(int)", int.class);
        vector = new Field[3];
        coordinates = integerCoordinates ? new Field[3] : null;
        axes = integerCoordinates ? null : new Method[3];
        position = integerCoordinates ? null : mappings.method(loader, "legacy.Hit", "position()");
        String[] names = {"x", "y", "z"};
        for (int axis = 0; axis < 3; ++axis) {
            vector[axis] = mappings.field(loader, "legacy.Vector", names[axis]);
            if (integerCoordinates) {
                coordinates[axis] = mappings.field(loader, "legacy.Hit", names[axis]);
            } else {
                axes[axis] = mappings.method(loader, "legacy.Position", names[axis] + "()");
            }
        }
        Class<?> mouse = Class.forName("org.lwjgl.input.Mouse", false, loader);
        button = mouse.getMethod("getEventButton");
        pressed = mouse.getMethod("getEventButtonState");
        grabbed = mouse.getMethod("isGrabbed");
        active = Class.forName("org.lwjgl.opengl.Display", false, loader).getMethod("isActive");
    }

    void clear() { view = null; }

    ClientInputCapture.LegacyView view() { return view; }

    Object update(Object renderer, float partialTick) throws Exception {
        if (clientThread == null) {
            clientThread = Thread.currentThread();
        }
        if (Thread.currentThread() != clientThread || !Float.isFinite(partialTick) || partialTick < 0 || partialTick > 1) {
            throw new IOException("Legacy targeting callback is outside its client-thread render context");
        }
        Object client = rendererClient.get(renderer);
        ClientInputCapture.Context game = game(client);
        if (game == null) {
            view = null;
            return client;
        }
        Object camera = cameraField == null ? cameraMethod.invoke(client) : cameraField.get(client);
        if (camera == null || entityWorld.get(camera) != game.level) {
            view = null;
            return client;
        }
        double[][] ray = {vector(origin.invoke(camera, partialTick)), vector(direction.invoke(camera, partialTick))};
        double length = 0;
        for (double component : ray[1]) {
            length += component * component;
        }
        if (Math.abs(length - 1) > 0.001) {
            throw new IOException("Invalid vanilla targeting direction");
        }
        int kind = 0;
        EntityBinding binding = null;
        int[] target = new int[3];
        double[] point = new double[3];
        Object result = hit.get(client);
        if (result != null) {
            String type = ((Enum<?>)hitKind.get(result)).name();
            if (type.equals("BLOCK")) {
                Object block = position == null ? null : position.invoke(result);
                for (int axis = 0; axis < 3; ++axis) {
                    target[axis] = coordinates == null ? (int)axes[axis].invoke(block) : coordinates[axis].getInt(result);
                }
                kind = 1;
            } else if (type.equals("ENTITY")) {
                Object entity = hitEntity.get(result);
                if (entity != null && entityWorld.get(entity) == game.level) {
                    int id = (int)entityId.invoke(entity);
                    if (worldEntity.invoke(game.level, id) == entity) {
                        binding = entityBinding(game.level, entity);
                        target[0] = id;
                        kind = 2;
                    }
                }
            }
            if (kind != 0) {
                point = vector(hitPoint.get(result));
            }
        }
        view = new ClientInputCapture.LegacyView(game, ray, dimension.getInt(game.player),
            (int)entityId.invoke(game.player), kind, target, point, binding);
        return client;
    }

    private EntityBinding entityBinding(Object level, Object entity) throws IOException {
        if (bindingWorld.get() != level) {
            entityBindings.clear();
            bindingWorld = new WeakReference<>(level);
        }
        entityBindings.removeIf(binding -> binding.entity.get() == null);
        for (EntityBinding binding : entityBindings) {
            if (binding.entity.get() == entity) {
                return binding;
            }
        }
        if (entityBindings.size() >= MAXIMUM_ENTITY_BINDINGS) {
            throw new IOException("Legacy entity selection identity capacity reached");
        }
        EntityBinding binding = new EntityBinding(entity, ++entityToken);
        entityBindings.add(binding);
        return binding;
    }

    private double[] vector(Object value) throws Exception {
        double[] result = new double[3];
        for (int axis = 0; axis < 3; ++axis) {
            result[axis] = vector[axis].getDouble(value);
            if (!Double.isFinite(result[axis]) || Math.abs(result[axis]) > 30000000) {
                throw new IOException("Invalid vanilla targeting vector");
            }
        }
        return result;
    }

    private ClientInputCapture.Context game(Object client) throws Exception {
        Object level = world.get(client);
        Object local = player.get(client);
        Object listener = connection.invoke(client);
        return level == null || local == null || listener == null || entityWorld.get(local) != level
            ? null : new ClientInputCapture.Context(client, listener, level, local);
    }

    public ClientInputCapture.Context context(Object client) throws Exception {
        ClientInputCapture.LegacyView current = view;
        if (Thread.currentThread() != clientThread) {
            return null;
        }
        boolean valid = current != null &&
            System.nanoTime() - current.captured < TimeUnit.MILLISECONDS.toNanos(150) &&
            ClientInputCapture.sameContext(current.context, game(client));
        if (!valid) {
            view = null;
        }
        return valid ? current.context : null;
    }

    public boolean gameplay(Object client, long window) throws Exception {
        return screen.get(client) == null && focused.getBoolean(client) &&
            (boolean)grabbed.invoke(null) && (boolean)active.invoke(null);
    }

    public double[][] camera(Object client) throws Exception {
        if (context(client) == null) {
            throw new IOException("No current vanilla targeting frame");
        }
        return view.ray;
    }

    int eventButton() throws Exception { return (int)button.invoke(null); }
    boolean eventPressed() throws Exception { return (boolean)pressed.invoke(null); }

    boolean transition(int button, boolean pressed) {
        if (button < 0 || button >= down.length) {
            return false;
        }
        boolean fresh = pressed && !down[button];
        down[button] = pressed;
        return fresh;
    }
}
