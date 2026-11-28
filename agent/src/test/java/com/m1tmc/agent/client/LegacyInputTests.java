// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.m1tmc.agent.AgentLogin;
import com.m1tmc.agent.AgentProtocolTests;
import com.m1tmc.agent.TestSockets;
import java.nio.ByteBuffer;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.BooleanSupplier;
import org.lwjgl.input.Mouse;
import org.lwjgl.opengl.Display;

public final class LegacyInputTests {
    static boolean separatePoll;
    static boolean saturationCase;
    static boolean glfwInput;
    static boolean preCameraInput;
    static boolean buttonInput;
    static boolean sdlInput;
    private static MouseHandler mouseHandler;
    private static Thread clientThread;

    public enum Kind { MISS, BLOCK, ENTITY }

    public static final class Vector {
        public double x;
        public double y;
        public double z;
        Vector(double x, double y, double z) { this.x = x; this.y = y; this.z = z; }
    }

    public static final class Position {
        public int x() { return -302; }
        public int y() { return 70; }
        public int z() { return -80; }
    }

    public static final class World {
        public final Map<Integer, Entity> entities = new HashMap<>();
        public Entity entity(int id) { onClientThread(); return entities.get(id); }
        public Key dimension() { onClientThread(); return new Key(); }
    }

    public static final class Key {
        public String location() { return "minecraft:overworld"; }
        public String identifier() { return "minecraft:overworld"; }
    }

    public static final class Dimension {
        public int id() { return 0; }
    }

    public static final class Entity {
        public World world;
        public int dimension;
        public int id;
        public Dimension dimensionType = new Dimension();
        Entity(World world, int id) { this.world = world; this.id = id; }
        public int id() { return id; }
        public Vector origin(float partialTick) { onClientThread(); return new Vector(10 + partialTick, 70.25, -80.5); }
        public Vector direction(float partialTick) {
            onClientThread();
            require(!preCameraInput || partialTick == 1.0f, "Pre-Camera targeting must use vanilla full-tick view rotation");
            return new Vector(-1, 0, 0);
        }
    }

    public static final class Hit {
        public Kind kind = Kind.BLOCK;
        public int x = -302;
        public int y = 70;
        public int z = -80;
        public Entity entity;
        public Vector point = new Vector(-301.9, 70.25, -80.5);
        public Position position() { return new Position(); }
        public Kind type() { onClientThread(); return kind; }
        public Vector location() { onClientThread(); return point; }
        public Entity target() { onClientThread(); return entity; }
    }

    public static final class Client {
        public World world = new World();
        public Entity player = new Entity(world, 42);
        public Entity camera = player;
        public Object screen;
        public Object overlay;
        public final Gui gui = new Gui(this);
        public Object listener = new Object();
        public boolean focused = true;
        public Hit hit = new Hit();
        public int gameplay;
        public final Window window = new Window();
        public final Renderer renderer = new Renderer(this);
        public MouseHandler mouse;
        public Object connection() { return listener; }
        public Entity camera() { return camera; }
        public boolean active() { return focused && Display.active; }
        public Window window() { return window; }
        public void tick() { while (Mouse.next()) { ++gameplay; } }
        public void poll() { while (Mouse.next()) { ++gameplay; } }
        public void broken() { ++gameplay; }
    }

    public static final class Gui {
        private final Client client;
        Gui(Client client) { this.client = client; }
        public Object screen() { onClientThread(); return client.screen; }
        public Object overlay() { onClientThread(); return client.overlay; }
    }

    public static final class Button {
        private final int button;
        Button(int button) { this.button = button; }
        public int button() { return button; }
    }

    public static final class SdlInputConstants {
        public static final int MOUSE_BUTTON_LEFT = 1;
        public static final int MOUSE_BUTTON_RIGHT = 3;
    }

    public static final class Renderer {
        public Client client;
        public final Camera camera = new Camera();
        Renderer(Client client) { this.client = client; }
        public void target(float partialTick) { camera.level = client.world; }
        public void pick(float partialTick) { target(partialTick); }
        public Camera camera() { return camera; }
    }

    public static final class Window {
        public long handle() { return 42; }
    }

    public static final class Direction {
        public float x() { return -1; }
        public float y() { return 0; }
        public float z() { return 0; }
    }

    public static final class Camera {
        public World level;
        public Vector position() { return new Vector(10.5, 70.25, -80.5); }
        public Vector direction() { return new Vector(-1, 0, 0); }
        public Direction forward() { return new Direction(); }
    }

    public static final class MouseHandler {
        public final Client client;
        MouseHandler(Client client) { this.client = client; }
        public boolean grabbed() { return Mouse.grabbed; }
        public void turn() {}
        public void press(long window, int button, int action, int modifiers) { ++client.gameplay; }
        public void button(long window, Button button, int action) { ++client.gameplay; }
    }

    public static final class Listener {
        public void disconnect(Object reason) {}
    }

    static ClientMappings mappings(String family) {
        if (family.startsWith("glfw") || family.startsWith("sdl")) {
            glfwInput = true;
            preCameraInput = family.startsWith("glfw113");
            sdlInput = family.equals("sdlTargets");
            buttonInput = family.equals("glfwButtons") || family.equals("glfwNamed") || sdlInput;
            saturationCase = family.equals("glfwTargets") || family.equals("glfw113Type") || family.equals("glfwNamed");
            if (preCameraInput) {
                return preCameraMappings(family);
            }
            if (buttonInput) {
                return buttonMappings(family.equals("glfwNamed") || sdlInput);
            }
            return glfwMappings(family.equals("glfwEarly"));
        }
        separatePoll = family.equals("lwjgl112");
        saturationCase = family.equals("lwjgl18");
        JsonObject classes = new JsonObject();
        classes.addProperty("net.minecraft.client.Minecraft", Client.class.getName());
        classes.addProperty("legacy.Renderer", Renderer.class.getName());
        classes.addProperty("legacy.Entity", Entity.class.getName());
        classes.addProperty("legacy.LivingEntity", Entity.class.getName());
        classes.addProperty("legacy.World", World.class.getName());
        classes.addProperty("legacy.Hit", Hit.class.getName());
        classes.addProperty("legacy.Vector", Vector.class.getName());
        classes.addProperty("legacy.Position", Position.class.getName());
        classes.addProperty("legacy.Listener", Listener.class.getName());
        classes.addProperty("legacy.PacketListener", Listener.class.getName());
        JsonObject members = new JsonObject();
        String client = "net.minecraft.client.Minecraft:";
        binding(members, client + "tick()", family.equals("lwjglFailure") ? "broken" : "tick", "()V");
        if (separatePoll) {
            binding(members, client + "poll()", "poll", "()V");
        }
        binding(members, client + "getConnection()", "connection", "()Ljava/lang/Object;");
        binding(members, "legacy.Renderer:target(float)", "target", "(F)V");
        binding(members, "legacy.Renderer:client", "client", "L" + Client.class.getName().replace('.', '/') + ";");
        for (String field : new String[] {"world", "player", "screen", "focused", "hit"}) {
            binding(members, client + field, field, "Ljava/lang/Object;");
        }
        if (family.equals("lwjgl17")) {
            binding(members, client + "camera", "camera", "Ljava/lang/Object;");
            for (String axis : new String[] {"x", "y", "z"}) {
                binding(members, "legacy.Hit:" + axis, axis, "I");
            }
        } else {
            binding(members, client + "camera()", "camera", "()Ljava/lang/Object;");
            binding(members, "legacy.Hit:position()", "position", "()Ljava/lang/Object;");
            for (String axis : new String[] {"x", "y", "z"}) {
                binding(members, "legacy.Position:" + axis + "()", axis, "()I");
            }
        }
        for (String owner : new String[] {"legacy.Entity", "legacy.LivingEntity"}) {
            for (String method : new String[] {"origin", "direction"}) {
                binding(members, owner + ":" + method + "(float)", method, "(F)Ljava/lang/Object;");
            }
        }
        binding(members, "legacy.Entity:id()", "id", "()I");
        binding(members, "legacy.World:entity(int)", "entity", "(I)Ljava/lang/Object;");
        binding(members, "legacy.Entity:world", "world", "Ljava/lang/Object;");
        binding(members, "legacy.Entity:dimension", "dimension", "I");
        for (String field : new String[] {"kind", "point", "entity"}) {
            binding(members, "legacy.Hit:" + field, field, "Ljava/lang/Object;");
        }
        for (String axis : new String[] {"x", "y", "z"}) {
            binding(members, "legacy.Vector:" + axis, axis, "D");
        }
        binding(members, "legacy.PacketListener:disconnect(legacy.Text)", "disconnect", "(Ljava/lang/Object;)V");
        JsonObject selection = new JsonObject();
        selection.add("classes", classes);
        selection.add("members", members);
        return ClientMappings.legacy(selection);
    }

    private static ClientMappings glfwMappings(boolean early) {
        return ClientMappings.legacy(glfwSelection(early));
    }

    private static JsonObject glfwSelection(boolean early) {
        JsonObject classes = new JsonObject();
        String[][] aliases = {
            {"net.minecraft.client.Minecraft", Client.class.getName()},
            {"net.minecraft.client.MouseHandler", MouseHandler.class.getName()},
            {"net.minecraft.client.Camera", Camera.class.getName()},
            {"net.minecraft.client.renderer.GameRenderer", Renderer.class.getName()},
            {"com.mojang.blaze3d.platform.Window", Window.class.getName()},
            {"net.minecraft.client.multiplayer.ClientPacketListener", Listener.class.getName()},
            {"net.minecraft.network.PacketListener", Listener.class.getName()},
            {"net.minecraft.world.phys.Vec3", Vector.class.getName()},
            {"net.minecraft.world.phys.HitResult", Hit.class.getName()},
            {"net.minecraft.world.phys.BlockHitResult", Hit.class.getName()},
            {"net.minecraft.world.phys.EntityHitResult", Hit.class.getName()},
            {"net.minecraft.core.Vec3i", Position.class.getName()},
            {"net.minecraft.world.entity.Entity", Entity.class.getName()},
            {"net.minecraft.world.level.Level", World.class.getName()},
            {"net.minecraft.world.level.dimension.DimensionType", Dimension.class.getName()},
            {"net.minecraft.resources.ResourceKey", Key.class.getName()}
        };
        for (String[] alias : aliases) {
            classes.addProperty(alias[0], alias[1]);
        }
        JsonObject members = new JsonObject();
        String client = "net.minecraft.client.Minecraft:";
        for (String[] field : new String[][] {{"level", "world"}, {"player", "player"}, {"gameRenderer", "renderer"},
                {"screen", "screen"}, {"overlay", "overlay"}, {"window", "window"}, {"hitResult", "hit"}}) {
            binding(members, client + field[0], field[1], "Ljava/lang/Object;");
        }
        binding(members, client + "getConnection()", "connection", "()Ljava/lang/Object;");
        binding(members, client + "isWindowActive()", "active", "()Z");
        if (!early) {
            binding(members, client + "getWindow()", "window", "()Ljava/lang/Object;");
            binding(members, "net.minecraft.world.level.Level:dimension()", "dimension", "()Ljava/lang/Object;");
            binding(members, "net.minecraft.resources.ResourceKey:location()", "location", "()Ljava/lang/String;");
        }
        binding(members, "net.minecraft.client.MouseHandler:minecraft", "client", "Ljava/lang/Object;");
        binding(members, "net.minecraft.client.MouseHandler:onPress(long,int,int,int)", "press", "(JIII)V");
        binding(members, "net.minecraft.client.MouseHandler:turnPlayer()", "turn", "()V");
        binding(members, "net.minecraft.client.MouseHandler:isMouseGrabbed()", "grabbed", "()Z");
        binding(members, "net.minecraft.client.Camera:level", "level", "Ljava/lang/Object;");
        binding(members, "net.minecraft.client.Camera:getPosition()", "position", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.client.Camera:getLookVector()", early ? "direction" : "forward", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.client.renderer.GameRenderer:getMainCamera()", "camera", "()Ljava/lang/Object;");
        binding(members, "com.mojang.blaze3d.platform.Window:getWindow()", "handle", "()J");
        binding(members, "net.minecraft.network.PacketListener:onDisconnect(net.minecraft.network.chat.Component)", "disconnect", "(Ljava/lang/Object;)V");
        binding(members, "net.minecraft.world.phys.HitResult:getType()", "type", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.world.phys.HitResult:getLocation()", "location", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.world.phys.BlockHitResult:getBlockPos()", "position", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.world.phys.EntityHitResult:getEntity()", "target", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.world.entity.Entity:level", "world", "Ljava/lang/Object;");
        binding(members, "net.minecraft.world.entity.Entity:dimension", "dimensionType", "Ljava/lang/Object;");
        binding(members, "net.minecraft.world.entity.Entity:getId()", "id", "()I");
        binding(members, "net.minecraft.world.level.Level:getEntity(int)", "entity", "(I)Ljava/lang/Object;");
        binding(members, "net.minecraft.world.level.dimension.DimensionType:getId()", "id", "()I");
        for (String axis : new String[] {"x", "y", "z"}) {
            binding(members, "net.minecraft.world.phys.Vec3:" + axis, axis, "D");
            binding(members, "net.minecraft.core.Vec3i:get" + axis.toUpperCase() + "()", axis, "()I");
        }
        JsonObject selection = new JsonObject();
        selection.addProperty("input", "glfw");
        selection.addProperty("client_targets", true);
        selection.add("classes", classes);
        selection.add("members", members);
        return selection;
    }

    private static ClientMappings preCameraMappings(String family) {
        JsonObject selection = glfwSelection(true);
        selection.addProperty("pre_camera", true);
        JsonObject classes = selection.getAsJsonObject("classes");
        classes.remove("net.minecraft.client.Camera");
        classes.remove("net.minecraft.world.phys.BlockHitResult");
        classes.remove("net.minecraft.world.phys.EntityHitResult");
        JsonObject members = selection.getAsJsonObject("members");
        for (String name : new String[] {"net.minecraft.client.Camera:level", "net.minecraft.client.Camera:getPosition()",
                "net.minecraft.client.Camera:getLookVector()", "net.minecraft.client.renderer.GameRenderer:getMainCamera()",
                "net.minecraft.world.phys.HitResult:getType()", "net.minecraft.world.phys.HitResult:getLocation()",
                "net.minecraft.world.phys.BlockHitResult:getBlockPos()", "net.minecraft.world.phys.EntityHitResult:getEntity()"}) {
            members.remove(name);
        }
        binding(members, "net.minecraft.client.Minecraft:mouseHandler", "mouse", "Ljava/lang/Object;");
        binding(members, "net.minecraft.client.Minecraft:getCameraEntity()", "camera", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.client.renderer.GameRenderer:minecraft", "client", "Ljava/lang/Object;");
        binding(members, "net.minecraft.client.renderer.GameRenderer:pick(float)", family.endsWith("Failure") ? "missing" : "pick", "(F)V");
        binding(members, "net.minecraft.world.phys.HitResult:type", "kind", "Ljava/lang/Object;");
        binding(members, "net.minecraft.world.phys.HitResult:location", "point", "Ljava/lang/Object;");
        binding(members, "net.minecraft.world.phys.HitResult:entity", "entity", "Ljava/lang/Object;");
        binding(members, "net.minecraft.world.phys.HitResult:getBlockPos()", "position", "()Ljava/lang/Object;");
        binding(members, "net.minecraft.world.entity.Entity:getEyePosition(float)", "origin", "(F)Ljava/lang/Object;");
        binding(members, "net.minecraft.world.entity.Entity:getViewVector(float)", "direction", "(F)Ljava/lang/Object;");
        if (family.equals("glfw113")) {
            binding(members, "net.minecraft.world.entity.Entity:dimension", "dimension", "I");
        }
        return ClientMappings.legacy(selection);
    }

    private static ClientMappings buttonMappings(boolean namedClient) {
        JsonObject selection = glfwSelection(false);
        JsonObject classes = selection.getAsJsonObject("classes");
        classes.addProperty("net.minecraft.client.input.MouseButtonInfo", Button.class.getName());
        JsonObject members = selection.getAsJsonObject("members");
        members.remove("net.minecraft.client.MouseHandler:onPress(long,int,int,int)");
        members.remove("net.minecraft.client.MouseHandler:turnPlayer()");
        binding(members, "net.minecraft.client.MouseHandler:onButton(long,net.minecraft.client.input.MouseButtonInfo,int)",
            "button", "(JL" + Button.class.getName().replace('.', '/') + ";I)V");
        binding(members, "net.minecraft.client.MouseHandler:handleAccumulatedMovement()", "turn", "()V");
        binding(members, "net.minecraft.client.input.MouseButtonInfo:button()", "button", "()I");
        if (namedClient) {
            classes.addProperty("net.minecraft.client.gui.Gui", Gui.class.getName());
            for (String member : new String[] {"net.minecraft.client.Minecraft:screen", "net.minecraft.client.Minecraft:overlay",
                    "net.minecraft.resources.ResourceKey:location()", "net.minecraft.client.Camera:getPosition()",
                    "net.minecraft.client.Camera:getLookVector()", "net.minecraft.client.renderer.GameRenderer:getMainCamera()",
                    "com.mojang.blaze3d.platform.Window:getWindow()"}) {
                members.remove(member);
            }
            binding(members, "net.minecraft.client.Minecraft:gui", "gui", "Ljava/lang/Object;");
            binding(members, "net.minecraft.client.gui.Gui:screen()", "screen", "()Ljava/lang/Object;");
            binding(members, "net.minecraft.client.gui.Gui:overlay()", "overlay", "()Ljava/lang/Object;");
            binding(members, "net.minecraft.resources.ResourceKey:identifier()", "identifier", "()Ljava/lang/String;");
            binding(members, "net.minecraft.client.Camera:position()", "position", "()Ljava/lang/Object;");
            binding(members, "net.minecraft.client.Camera:forwardVector()", "forward", "()Ljava/lang/Object;");
            binding(members, "net.minecraft.client.renderer.GameRenderer:mainCamera()", "camera", "()Ljava/lang/Object;");
            binding(members, "com.mojang.blaze3d.platform.Window:handle()", "handle", "()J");
        }
        if (sdlInput) {
            classes.addProperty("com.mojang.blaze3d.platform.InputConstants", SdlInputConstants.class.getName());
            binding(members, "com.mojang.blaze3d.platform.InputConstants:MOUSE_BUTTON_LEFT", "MOUSE_BUTTON_LEFT", "I");
            binding(members, "com.mojang.blaze3d.platform.InputConstants:MOUSE_BUTTON_RIGHT", "MOUSE_BUTTON_RIGHT", "I");
        }
        return ClientMappings.legacy(selection);
    }

    private static void binding(JsonObject members, String key, String name, String descriptor) {
        JsonArray value = new JsonArray();
        value.add(new com.google.gson.JsonPrimitive(name));
        value.add(new com.google.gson.JsonPrimitive(descriptor));
        members.add(key, value);
    }

    private static void onClientThread() {
        require(Thread.currentThread() == clientThread, "Mutable Minecraft state must only be read on its client thread");
    }

    private static void require(boolean value, String message) {
        if (!value) {
            throw new AssertionError(message);
        }
    }

    private static void poll(Client client) {
        if (glfwInput) {
            mouseHandler.turn();
            while (Mouse.next()) {
                int button = Mouse.getEventButton();
                int action = Mouse.getEventButtonState() ? 1 : 0;
                if (buttonInput) {
                    int code = button;
                    if (sdlInput && button == 0) {
                        code = SdlInputConstants.MOUSE_BUTTON_LEFT;
                    } else if (sdlInput && button == 1) {
                        code = SdlInputConstants.MOUSE_BUTTON_RIGHT;
                    }
                    mouseHandler.button(42, new Button(code), action);
                } else {
                    mouseHandler.press(42, button, action, 0);
                }
            }
        } else if (separatePoll) {
            client.poll();
        } else {
            client.tick();
        }
    }

    private static void press(Client client, int button) {
        Mouse.push(button, true);
        Mouse.push(button, false);
        poll(client);
    }

    private static void await(Renderer renderer, BooleanSupplier ready, String message) throws Exception {
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(4);
        while (!ready.getAsBoolean() && System.nanoTime() < deadline) {
            target(renderer);
            poll(renderer.client);
            Thread.sleep(5);
        }
        require(ready.getAsBoolean(), message);
    }

    private static void target(Renderer renderer) {
        if (preCameraInput) {
            renderer.pick(0.5f);
        } else {
            renderer.target(0.5f);
        }
    }

    private static boolean captureActive() {
        try {
            java.lang.reflect.Field field = ClientInputCapture.class.getDeclaredField("armed");
            field.setAccessible(true);
            Object state = ((java.util.concurrent.atomic.AtomicReference<?>)field.get(null)).get();
            if (state == null) {
                return false;
            }
            java.lang.reflect.Method active = ClientInputCapture.class.getDeclaredMethod("active", state.getClass());
            active.setAccessible(true);
            return (boolean)active.invoke(null, state);
        } catch (Exception failure) {
            throw new AssertionError(failure);
        }
    }

    private static void pollBeforeFreshTarget(Client client, Renderer renderer) throws Exception {
        if (glfwInput && !preCameraInput) {
            return;
        }
        java.lang.reflect.Field accessField = ClientInputCapture.class.getDeclaredField("access");
        accessField.setAccessible(true);
        ClientInputCapture.Access access = (ClientInputCapture.Access)accessField.get(null);
        java.lang.reflect.Field captured = ClientInputCapture.TargetSnapshot.class.getDeclaredField("captured");
        captured.setAccessible(true);
        captured.setLong(access.view(), System.nanoTime() - ClientInputCapture.TARGET_FRAME_NANOS - 1);
        poll(client);
        target(renderer);
    }

    private static void nativeReceiver(Client client, Renderer renderer, String executable) throws Exception {
        Path root = Files.createTempDirectory("m1tmc-legacy-native-");
        Path socket = root.resolve("ipc/agent.sock");
        if (!System.getProperty("os.name", "").startsWith("Windows")) {
            Files.createDirectory(socket.getParent());
        }
        String previous = System.getProperty("m1tmc.agent.socket");
        Process process = new ProcessBuilder(executable, socket.toString(), "--selection").redirectError(ProcessBuilder.Redirect.INHERIT).start();
        AtomicBoolean ready = new AtomicBoolean();
        AtomicBoolean registered = new AtomicBoolean();
        AtomicBoolean armed = new AtomicBoolean();
        AtomicLong clicks = new AtomicLong();
        Thread reader = new Thread(() -> {
            try (java.io.BufferedReader input = new java.io.BufferedReader(new java.io.InputStreamReader(process.getInputStream()))) {
                String line;
                while ((line = input.readLine()) != null) {
                    if (line.equals("READY")) { ready.set(true); }
                    else if (line.equals("ARMED")) { armed.set(true); }
                    else if (line.equals("CLICK")) { clicks.incrementAndGet(); }
                    else if (line.matches("[a-f0-9]{64}")) { registered.set(true); }
                }
            } catch (Exception failure) {
                throw new RuntimeException(failure);
            }
        }, "legacy-native-output");
        reader.setDaemon(true);
        reader.start();
        try {
            await(renderer, ready::get, "The real native agent endpoint must become available");
            System.setProperty("m1tmc.agent.socket", socket.toString());
            byte[] secret = new byte[16];
            Arrays.fill(secret, (byte)0x72);
            java.security.KeyPairGenerator generator = java.security.KeyPairGenerator.getInstance("RSA");
            generator.initialize(1024);
            java.security.KeyPair keys = generator.generateKeyPair();
            javax.crypto.Cipher cipher = javax.crypto.Cipher.getInstance("RSA/ECB/PKCS1Padding");
            cipher.init(javax.crypto.Cipher.ENCRYPT_MODE, keys.getPublic());
            AgentLogin.observe(keys.getPublic(), secret, cipher.doFinal(secret));
            await(renderer, () -> registered.get() && armed.get(), "The actual Java worker must authenticate and acknowledge native capture ownership");
            pollBeforeFreshTarget(client, renderer);
            for (int click = 0; click < 4; ++click) { press(client, 0); }
            await(renderer, () -> clicks.get() == 4, "Actual instrumented Java clicks must reach the existing native receiver repeatedly");
            ClientInputCapture.disconnect();
            process.getOutputStream().write("STOP\n".getBytes(java.nio.charset.StandardCharsets.UTF_8));
            process.getOutputStream().flush();
            require(process.waitFor(5, TimeUnit.SECONDS) && process.exitValue() == 0, "The native selection fixture must shut down cleanly");
            System.out.println("Instrumented " + (sdlInput ? "SDL" : glfwInput ? "GLFW" : "LWJGL2") + " clicks on Java " +
                System.getProperty("java.specification.version") + " authenticated and decoded by the actual native endpoint.");
        } finally {
            ClientInputCapture.disconnect();
            if (previous == null) { System.clearProperty("m1tmc.agent.socket"); }
            else { System.setProperty("m1tmc.agent.socket", previous); }
            process.destroyForcibly();
            process.waitFor(5, TimeUnit.SECONDS);
            reader.join(1000);
            try (java.util.stream.Stream<Path> paths = Files.walk(root)) {
                for (Path path : paths.sorted(java.util.Comparator.reverseOrder()).collect(java.util.stream.Collectors.toList())) {
                    Files.delete(path);
                }
            }
        }
    }

    public static void main(String[] arguments) throws Exception {
        clientThread = Thread.currentThread();
        Client client = new Client();
        Renderer renderer = client.renderer;
        mouseHandler = new MouseHandler(client);
        client.mouse = mouseHandler;
        if (arguments.length == 2 && arguments[0].equals("native")) {
            nativeReceiver(client, renderer, arguments[1]);
            return;
        }
        if (arguments.length != 0 && arguments[0].equals("failure")) {
            java.lang.reflect.Field failed = ClientInputCapture.class.getDeclaredField("accessFailed");
            failed.setAccessible(true);
            require(failed.getBoolean(null), "An unverified polling body must fail instrumentation");
            java.lang.reflect.Field hook = ClientInputCapture.class.getDeclaredField(preCameraInput ? "targetHook" : "mouseHook");
            hook.setAccessible(true);
            require(!hook.getBoolean(null), "An unresolved hook must never be reported as installed");
            press(client, 0);
            require(client.gameplay == 2, "Failed hooks must preserve all original polling");
            if (preCameraInput) {
                AgentProtocolTests.main(new String[0]);
            }
            return;
        }
        Path root = Files.createTempDirectory("m1tmc-legacy-input-");
        Path socket = root.resolve("agent.sock");
        byte[] fingerprint = new byte[32];
        byte[] secret = new byte[16];
        Arrays.fill(fingerprint, (byte)0x31);
        Arrays.fill(secret, (byte)0x72);
        byte[] token = MessageDigest.getInstance("SHA-256").digest(secret);
        AtomicBoolean running = new AtomicBoolean(true);
        AtomicLong revision = new AtomicLong();
        AtomicLong request = new AtomicLong();
        AtomicLong acknowledgedRevision = new AtomicLong();
        AtomicLong acknowledgedRequest = new AtomicLong();
        AtomicLong world = new AtomicLong(77);
        AtomicLong entityLifetime = new AtomicLong(88);
        AtomicLong acknowledgedEntity = new AtomicLong();
        AtomicLong acknowledgedEntityId = new AtomicLong();
        AtomicLong acknowledgedWorld = new AtomicLong();
        AtomicLong dropped = new AtomicLong();
        AtomicBoolean pause = new AtomicBoolean();
        CountDownLatch blocked = new CountDownLatch(1);
        CountDownLatch unblock = new CountDownLatch(1);
        CopyOnWriteArrayList<ByteBuffer> events = new CopyOnWriteArrayList<>();
        try (ServerSocketChannel server = TestSockets.open()) {
            server.bind(TestSockets.address(socket));
            Thread worker = new Thread(() -> {
                while (running.get()) {
                    try (SocketChannel channel = server.accept()) {
                        ByteBuffer message = ByteBuffer.allocate(260);
                        if (!TestSockets.readInput(channel, message)) {
                            continue;
                        }
                        require(!message.hasRemaining() && message.get(3) == '3', "Legacy input must use the bounded extension on the existing channel");
                        require(Arrays.equals(Arrays.copyOfRange(message.array(), 4, 36), fingerprint) &&
                            Arrays.equals(Arrays.copyOfRange(message.array(), 36, 68), token), "Selection must preserve session authentication");
                        acknowledgedRevision.set(message.getLong(172));
                        acknowledgedRequest.set(message.getLong(180));
                        acknowledgedWorld.set(message.getLong(196));
                        acknowledgedEntity.set(message.getLong(252));
                        acknowledgedEntityId.set(message.getInt(216));
                        dropped.accumulateAndGet(message.getLong(188), Math::max);
                        if (pause.get()) {
                            blocked.countDown();
                            require(unblock.await(80, TimeUnit.MILLISECONDS), "Saturation must complete inside the existing capture lease");
                        }
                        if (message.getLong(76) != 0) {
                            events.add(message);
                        }
                        ByteBuffer reply = ByteBuffer.allocate(32).putLong(revision.get()).putLong(request.get())
                            .putLong(world.get()).putLong(message.getInt(212) == 2 ? entityLifetime.get() : 0);
                        reply.flip();
                        while (reply.hasRemaining()) { channel.write(reply); }
                    } catch (Exception failure) {
                        if (running.get()) { throw new RuntimeException(failure); }
                    }
                }
            }, "legacy-input-server");
            worker.setDaemon(true);
            worker.start();
            press(client, 0);
            require(client.gameplay == 2, "Disarmed polling must pass press and release unchanged");
            ClientInputCapture.login(fingerprint, secret, socket);
            revision.set(1);
            request.set(7);
            await(renderer, () -> acknowledgedRevision.get() == 1 && acknowledgedRequest.get() == 7, "Legacy input must acknowledge persistent capture");
            World retainedWorld = client.world;
            client.world = null;
            target(renderer);
            poll(client);
            require(!captureActive(), "Missing gameplay context must immediately stop capturing clicks");
            client.world = retainedWorld;
            await(renderer, LegacyInputTests::captureActive,
                "A fresh matching gameplay context must recover the existing authenticated request without rearming");
            pollBeforeFreshTarget(client, renderer);
            Mouse.push(0, true);
            Mouse.push(0, true);
            Mouse.push(0, false);
            Mouse.push(-1, false);
            poll(client);
            await(renderer, () -> events.size() == 1, "Polling before a fresh target must preserve capture; held-button repeats and movement must not duplicate selections");
            ByteBuffer selected = events.get(0);
            require(selected.getLong(196) == 77 && selected.getInt(208) == 42 && selected.getInt(212) == 1 &&
                selected.getInt(216) == -302 && selected.getInt(220) == 70 && selected.getInt(224) == -80,
                "Both historical coordinate formats must preserve negative coordinates and world/player ownership");
            require(selected.getDouble(92) == 10.5 && selected.getDouble(116) == -1, "The ray must use vanilla interpolated targeting methods");
            for (int count = 0; count < 4; ++count) { press(client, 0); }
            await(renderer, () -> events.size() == 5, "Two further Region pairs must remain in the same armed request");
            Entity target = new Entity(client.world, 43);
            client.world.entities.put(43, target);
            client.hit.kind = Kind.ENTITY;
            client.hit.entity = target;
            target(renderer);
            await(renderer, () -> acknowledgedEntity.get() == 88, "Hover evidence must bind the native entity lifetime before selection");
            press(client, 1);
            await(renderer, () -> events.size() == 6, "Entity selection must remain persistent");
            require(events.get(5).getInt(216) == 43 && events.get(5).getLong(252) == 88,
                "Client entity IDs must carry the acknowledged native lifetime");
            Entity other = new Entity(client.world, 44);
            client.world.entities.put(44, other);
            client.hit.entity = other;
            await(renderer, () -> acknowledgedEntityId.get() == 44 && acknowledgedEntity.get() == 88,
                "Switching crosshair targets must bind the other entity independently");
            entityLifetime.set(89);
            await(renderer, () -> acknowledgedEntity.get() == 0, "A changed native lifetime must revoke the old client object binding");
            client.hit.entity = target;
            await(renderer, () -> acknowledgedEntityId.get() == 43 && acknowledgedEntity.get() == 0,
                "Returning to a previous client object must retain its original lifetime binding and reject ID reuse");
            press(client, 0);
            await(renderer, () -> events.size() == 7, "An invalid entity click must still have an ordered observation");
            require(events.get(6).getLong(252) == 0, "The old client entity object must never adopt a reused native ID's new lifetime");
            target = new Entity(client.world, 43);
            client.world.entities.put(43, target);
            client.hit.entity = target;
            await(renderer, () -> acknowledgedEntity.get() == 89, "A replacement client object may bind its new observed lifetime");
            press(client, 0);
            await(renderer, () -> events.size() == 8, "A replacement entity object must remain selectable in the persistent mode");
            require(events.get(7).getLong(252) == 89, "Replacement entity identity must carry its new acknowledged lifetime");
            int before = events.size();
            if (sdlInput) {
                int gameplay = client.gameplay;
                for (int code : new int[] {0, 2, 8}) {
                    mouseHandler.button(42, new Button(code), 1);
                    mouseHandler.button(42, new Button(code), 0);
                }
                require(client.gameplay == gameplay + 6, "SDL middle, auxiliary and invalid buttons must retain ordinary input");
            }
            client.screen = new Object(); press(client, 0); client.screen = null;
            client.focused = false; press(client, 0); client.focused = true;
            Mouse.grabbed = false; press(client, 0); Mouse.grabbed = true;
            Display.active = false; press(client, 0); Display.active = true;
            Thread.sleep(30);
            require(events.size() == before, "GUI, focus and mouse capture restrictions must preserve ordinary input without selections");
            if (glfwInput) {
                AtomicBoolean consumed = new AtomicBoolean();
                AtomicBoolean completed = new AtomicBoolean();
                Thread unrelated = new Thread(() -> {
                    consumed.set(ClientInputCapture.mouse(mouseHandler, 42, 0, 1));
                    completed.set(true);
                }, "unrelated-input");
                unrelated.start();
                unrelated.join();
                require(completed.get() && !consumed.get() && events.size() == before, "Off-thread callbacks must not read targets or alter client input ownership");
            } else {
                AtomicBoolean consumed = new AtomicBoolean();
                Thread unrelated = new Thread(() -> consumed.set(ClientInputCapture.legacyMouse(client)), "unrelated-legacy-input");
                unrelated.start();
                unrelated.join();
                require(!consumed.get() && events.size() == before, "Off-thread LWJGL2 callbacks must not read native mouse events or change capture ownership");
            }
            if (preCameraInput) {
                Thread.sleep(175);
                press(client, 0);
                require(events.size() == before, "An expired render snapshot must not fabricate an eye origin or selection");
                client.camera = new Entity(new World(), 42);
                target(renderer);
                press(client, 0);
                require(events.size() == before, "A camera entity from another world must invalidate pre-Camera capture");
                client.camera = client.player;
                revision.incrementAndGet();
                await(renderer, () -> acknowledgedRevision.get() == revision.get() && acknowledgedRequest.get() == 7,
                    "Explicit rearming must recover after invalid historical targeting context");
            }
            revision.incrementAndGet(); request.set(8);
            await(renderer, () -> acknowledgedRequest.get() == 8, "Mode replacement must acknowledge the new request");
            press(client, 0);
            await(renderer, () -> events.size() == 9, "Replacement mode must capture repeated input");
            require(events.get(8).getLong(68) == 8, "A mode change must not retain the old request identity");
            if (saturationCase) {
                pause.set(true);
                require(blocked.await(1, TimeUnit.SECONDS), "The worker must pause while the bounded queue is saturated");
                target(renderer);
                int gameplay = client.gameplay;
                for (int count = 0; count < 256; ++count) { press(client, 0); }
                require(client.gameplay == gameplay + 256, "Armed presses must remain consumed; releases must retain normal handling during saturation");
                pause.set(false);
                unblock.countDown();
                await(renderer, () -> dropped.get() > 0, "Lost observations must be reported through the existing bounded queue diagnostics");
            }
            revision.incrementAndGet(); request.set(0);
            await(renderer, () -> acknowledgedRequest.get() == 0 && acknowledgedRevision.get() == revision.get(), "Disarm must be acknowledged atomically");
            int stopped = events.size();
            press(client, 0);
            require(events.size() == stopped, "Disarmed clicks must not be transmitted");
            world.set(78);
            revision.incrementAndGet(); request.set(9);
            await(renderer, () -> acknowledgedWorld.get() == 0, "An old client world object must not adopt a new native world generation");
            press(client, 0);
            require(events.size() == stopped, "A new native world must not arm stale client state");
            client.world = new World(); client.player = new Entity(client.world, 42); client.camera = client.player;
            client.hit.kind = Kind.BLOCK; client.hit.entity = null;
            target(renderer);
            await(renderer, () -> acknowledgedRequest.get() == 9, "World replacement must require a new explicit arm revision");
            press(client, 0);
            await(renderer, () -> events.size() == stopped + 1, "A fresh world must permit a newly owned request");
            require(events.get(stopped).getLong(196) == 78, "Old world acknowledgements must not cross a world replacement");
            client.player = new Entity(client.world, 42); client.camera = client.player;
            target(renderer);
            press(client, 0);
            require(events.size() == stopped + 1, "Respawn must invalidate the previous player object's selection ownership");
            world.set(79); revision.incrementAndGet(); request.set(10);
            await(renderer, () -> acknowledgedRequest.get() == 10, "Explicit rearming after respawn must bind the new player and world generation");
            client.player = null;
            poll(client);
            press(client, 0);
            require(events.size() == stopped + 1, "Missing players must invalidate capture");
            new Listener().disconnect(new Object());
            press(client, 0);
            require(events.size() == stopped + 1, "Disconnected clients must preserve normal input");
            running.set(false);
            ClientInputCapture.disconnect();
            server.close();
            worker.join(1000);
        } finally {
            running.set(false);
            ClientInputCapture.disconnect();
            Files.deleteIfExists(socket);
            Files.delete(root);
        }
        System.out.println("Instrumented " + (sdlInput ? "SDL" : glfwInput ? "GLFW" : "LWJGL2") +
            " events, coordinate families, entity identity, persistent pairs, disarm and world/session isolation passed (simulated client).");
    }
}
