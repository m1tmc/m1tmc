// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.client.ClientInputCapture.Access;
import com.m1tmc.agent.client.ClientInputCapture.Context;
import com.m1tmc.agent.client.ClientInputCapture.TargetSnapshot;
import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

final class ModernAccess implements Access {
    private static final String MINECRAFT = "net.minecraft.client.Minecraft";
    private static final String MOUSE = "net.minecraft.client.MouseHandler";
    private static final String CAMERA = "net.minecraft.client.Camera";
    private static final String RENDERER = "net.minecraft.client.renderer.GameRenderer";
    private static final String VECTOR = "net.minecraft.world.phys.Vec3";
    private static final String WINDOW = "com.mojang.blaze3d.platform.Window";

    private final Field minecraft;
    private final Field screen;
    private final Field overlay;
    private final Field gui;
    private final Field level;
    private final Field player;
    private final Field renderer;
    private final Field cameraLevel;
    private final Field[] positionAxes;
    private final Method connection;
    private final Method grabbed;
    private final Method focused;
    private final Method getWindow;
    private final Method windowHandle;
    private final Method camera;
    private final Method cameraPosition;
    private final Method cameraDirection;
    private final Method[] directionAxes;
    private final Method screenMethod;
    private final Method overlayMethod;
    private final Method buttonCode;
    private final int primaryButton;
    private final int secondaryButton;
    private final Field windowField;
    private final ClientTargetAccess targets;
    private final boolean[] down = new boolean[2];
    private volatile TargetSnapshot view;
    private Thread clientThread;

    ModernAccess(ClassLoader loader, ClientMappings mappings, String release) throws Exception {
        String detected = ClientMappingProvisioner.detectRelease(loader);

        if (detected == null && mappings.preCamera()) {
            ClientMappingProvisioner.verifyExpectedClient(loader, release);
        } else if (!release.equals(detected)) {
            throw new IOException("Client release does not match the automatically resolved mappings");
        }

        minecraft = mappings.field(loader, MOUSE, "minecraft");

        if (mappings.hasMember(MINECRAFT, "screen")) {
            screen = mappings.field(loader, MINECRAFT, "screen");
            overlay = mappings.hasMember(MINECRAFT, "overlay") ? mappings.field(loader, MINECRAFT, "overlay") : null;
            gui = null;
            screenMethod = null;
            overlayMethod = null;
        } else {
            screen = null;
            overlay = null;
            gui = mappings.field(loader, MINECRAFT, "gui");
            screenMethod = mappings.method(loader, "net.minecraft.client.gui.Gui", "screen()");
            overlayMethod = mappings.method(loader, "net.minecraft.client.gui.Gui", "overlay()");
        }

        level = mappings.field(loader, MINECRAFT, "level");
        player = mappings.field(loader, MINECRAFT, "player");
        renderer = mappings.field(loader, MINECRAFT, "gameRenderer");

        cameraLevel = mappings.preCamera() ? null : mappings.field(loader, CAMERA, "level");

        positionAxes = new Field[] {
            mappings.field(loader, VECTOR, "x"),
            mappings.field(loader, VECTOR, "y"),
            mappings.field(loader, VECTOR, "z")
        };

        connection = mappings.method(loader, MINECRAFT, "getConnection()");

        grabbed = mappings.method(loader, MOUSE, "isMouseGrabbed()");
        focused = mappings.method(loader, MINECRAFT, "isWindowActive()");

        getWindow = mappings.hasMember(MINECRAFT, "getWindow()") ? mappings.method(loader, MINECRAFT, "getWindow()") : null;
        windowField = getWindow == null ? mappings.field(loader, MINECRAFT, "window") : null;
        windowHandle = mappings.method(loader, WINDOW, mappings.firstMember(WINDOW, "getWindow()", "handle()"));

        camera = mappings.preCamera() ? null : mappings.method(loader, RENDERER, mappings.firstMember(RENDERER, "getMainCamera()", "mainCamera()"));
        cameraPosition = mappings.preCamera() ? null : mappings.method(loader, CAMERA, mappings.firstMember(CAMERA, "getPosition()", "position()"));
        cameraDirection = mappings.preCamera() ? null : mappings.method(loader, CAMERA, mappings.firstMember(CAMERA, "getLookVector()", "forwardVector()"));

        Class<?> directionType = cameraDirection == null ? null : cameraDirection.getReturnType();
        String legacyVector = "com.mojang.math.Vector3f";

        if (directionType == null || directionType.getName().equals(mappings.type(VECTOR))) {
            directionAxes = null;
        } else if (mappings.hasType(legacyVector) && directionType.getName().equals(mappings.type(legacyVector))) {
            directionAxes = new Method[] {
                mappings.method(loader, legacyVector, "x()"),
                mappings.method(loader, legacyVector, "y()"),
                mappings.method(loader, legacyVector, "z()")
            };
        } else {
            directionAxes = new Method[] {directionType.getMethod("x"), directionType.getMethod("y"), directionType.getMethod("z")};
        }

        buttonCode = mappings.hasMember(MOUSE, "onPress(long,int,int,int)")
            ? null : mappings.method(loader, "net.minecraft.client.input.MouseButtonInfo", "button()");

        String inputs = "com.mojang.blaze3d.platform.InputConstants";
        primaryButton = buttonCode != null && mappings.hasType(inputs)
            ? mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_LEFT") : 0;
        secondaryButton = buttonCode != null && mappings.hasType(inputs)
            ? mappings.integerConstant(loader, inputs, "MOUSE_BUTTON_RIGHT") : 1;

        if (primaryButton < 0 || secondaryButton < 0 || primaryButton == secondaryButton) {
            throw new IOException("Invalid client mouse button constants");
        }

        targets = mappings.clientTargets() ? new ClientTargetAccess(loader, mappings) : null;
    }

    public TargetSnapshot view() {
        return view;
    }

    public void clear() {
        view = null;

        if (targets != null) {
            targets.clear();
        }
    }

    Object targetingFrame(Object renderer, float partialTick) throws Exception {
        Object mouse = targets.mouse(renderer);
        Context game = context(mouse);
        targets.targetingFrame(minecraft.get(mouse), game, partialTick);

        return mouse;
    }

    boolean transition(int button, int action) {
        if (
            Thread.currentThread() != clientThread ||
            button < 0 ||
            button >= down.length ||
            (action != 0 && action != 1)
        ) {
            return false;
        }

        boolean fresh = action == 1 && !down[button];
        down[button] = action == 1;

        return fresh;
    }

    public int button(Object value) throws Exception {
        if (buttonCode == null) {
            return -1;
        }

        int code = (int)buttonCode.invoke(value);

        if (code == primaryButton) {
            return 0;
        }

        if (code == secondaryButton) {
            return 1;
        }

        return -1;
    }

    public Context context(Object mouse) throws Exception {
        if (clientThread == null) {
            clientThread = Thread.currentThread();
        }

        if (Thread.currentThread() != clientThread) {
            return null;
        }

        Object client = minecraft.get(mouse);
        Object world = level.get(client);
        Object listener = connection.invoke(client);
        Object localPlayer = player.get(client);

        if (world == null || localPlayer == null || listener == null) {
            clear();
            return null;
        }

        return new Context(listener, world, localPlayer);
    }

    public boolean gameplay(Object mouse, long window) throws Exception {
        Object client = minecraft.get(mouse);
        Object currentScreen = screen == null ? screenMethod.invoke(gui.get(client)) : screen.get(client);
        Object currentOverlay = overlay != null ? overlay.get(client) : overlayMethod == null ? null : overlayMethod.invoke(gui.get(client));

        return currentScreen == null &&
            currentOverlay == null &&
            (boolean)grabbed.invoke(mouse) &&
            (boolean)focused.invoke(client) &&
            window == (long)windowHandle.invoke(getWindow == null ? windowField.get(client) : getWindow.invoke(client));
    }

    public double[][] camera(Object mouse) throws Exception {
        Object client = minecraft.get(mouse);

        if (camera == null) {
            Context game = context(mouse);
            double[][] ray = targets.ray(game);
            view = targets.snapshot(client, game, ray);

            return ray;
        }

        Object main = camera.invoke(renderer.get(client));

        if (cameraLevel.get(main) != level.get(client)) {
            throw new IOException("Camera belongs to a different world");
        }

        Object position = cameraPosition.invoke(main);
        Object direction = cameraDirection.invoke(main);
        double[] origin = new double[3];
        double[] vector = new double[3];
        double length = 0;

        for (int axis = 0; axis < 3; ++axis) {
            origin[axis] = positionAxes[axis].getDouble(position);
            vector[axis] = directionAxes == null ? positionAxes[axis].getDouble(direction)
                : ((Number)directionAxes[axis].invoke(direction)).doubleValue();
            length += vector[axis] * vector[axis];

            if (!Double.isFinite(origin[axis]) || !Double.isFinite(vector[axis]) || Math.abs(origin[axis]) > 30000000) {
                throw new IOException("Invalid camera");
            }
        }

        if (Math.abs(length - 1) > 0.001) {
            throw new IOException("Invalid camera direction");
        }

        double[][] ray = {origin, vector};

        if (targets != null) {
            Context game = context(mouse);
            view = game == null ? null : targets.snapshot(client, game, ray);
        }

        return ray;
    }
}
