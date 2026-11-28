// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.google.gson.JsonPrimitive;
import com.m1tmc.agent.client.LegacyInputTests.Button;
import com.m1tmc.agent.client.LegacyInputTests.Camera;
import com.m1tmc.agent.client.LegacyInputTests.Client;
import com.m1tmc.agent.client.LegacyInputTests.Dimension;
import com.m1tmc.agent.client.LegacyInputTests.Entity;
import com.m1tmc.agent.client.LegacyInputTests.Gui;
import com.m1tmc.agent.client.LegacyInputTests.Hit;
import com.m1tmc.agent.client.LegacyInputTests.Key;
import com.m1tmc.agent.client.LegacyInputTests.Listener;
import com.m1tmc.agent.client.LegacyInputTests.MouseHandler;
import com.m1tmc.agent.client.LegacyInputTests.Position;
import com.m1tmc.agent.client.LegacyInputTests.Renderer;
import com.m1tmc.agent.client.LegacyInputTests.SdlInputConstants;
import com.m1tmc.agent.client.LegacyInputTests.Vector;
import com.m1tmc.agent.client.LegacyInputTests.Window;
import com.m1tmc.agent.client.LegacyInputTests.World;

final class LegacyInputMappings {
    private LegacyInputMappings() {
    }

    static ClientMappings lwjgl(String family, boolean separatePoll) {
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

    static ClientMappings glfw(boolean early) {
        return ClientMappings.legacy(glfwSelection(early));
    }

    static ClientMappings preCamera(String family) {
        JsonObject selection = glfwSelection(true);
        selection.addProperty("pre_camera", true);

        JsonObject classes = selection.getAsJsonObject("classes");
        classes.remove("net.minecraft.client.Camera");
        classes.remove("net.minecraft.world.phys.BlockHitResult");
        classes.remove("net.minecraft.world.phys.EntityHitResult");

        JsonObject members = selection.getAsJsonObject("members");

        String[] removedMembers = {
            "net.minecraft.client.Camera:level",
            "net.minecraft.client.Camera:getPosition()",
            "net.minecraft.client.Camera:getLookVector()",
            "net.minecraft.client.renderer.GameRenderer:getMainCamera()",
            "net.minecraft.world.phys.HitResult:getType()",
            "net.minecraft.world.phys.HitResult:getLocation()",
            "net.minecraft.world.phys.BlockHitResult:getBlockPos()",
            "net.minecraft.world.phys.EntityHitResult:getEntity()"
        };

        for (String name : removedMembers) {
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

    static ClientMappings buttons(boolean namedClient, boolean sdlInput) {
        JsonObject selection = glfwSelection(false);

        JsonObject classes = selection.getAsJsonObject("classes");
        classes.addProperty("net.minecraft.client.input.MouseButtonInfo", Button.class.getName());

        JsonObject members = selection.getAsJsonObject("members");
        members.remove("net.minecraft.client.MouseHandler:onPress(long,int,int,int)");
        members.remove("net.minecraft.client.MouseHandler:turnPlayer()");

        binding(members, "net.minecraft.client.MouseHandler:onButton(long,net.minecraft.client.input.MouseButtonInfo,int)", "button", "(JL" + Button.class.getName().replace('.', '/') + ";I)V");
        binding(members, "net.minecraft.client.MouseHandler:handleAccumulatedMovement()", "turn", "()V");
        binding(members, "net.minecraft.client.input.MouseButtonInfo:button()", "button", "()I");

        if (namedClient) {
            classes.addProperty("net.minecraft.client.gui.Gui", Gui.class.getName());
            String[] removedMembers = {
                "net.minecraft.client.Minecraft:screen",
                "net.minecraft.client.Minecraft:overlay",
                "net.minecraft.resources.ResourceKey:location()",
                "net.minecraft.client.Camera:getPosition()",
                "net.minecraft.client.Camera:getLookVector()",
                "net.minecraft.client.renderer.GameRenderer:getMainCamera()",
                "com.mojang.blaze3d.platform.Window:getWindow()"
            };

            for (String member : removedMembers) {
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

        String[][] fields = {
            {"level", "world"},
            {"player", "player"},
            {"gameRenderer", "renderer"},
            {"screen", "screen"},
            {"overlay", "overlay"},
            {"window", "window"},
            {"hitResult", "hit"}
        };

        for (String[] field : fields) {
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

    private static void binding(JsonObject members, String key, String name, String descriptor) {
        JsonArray value = new JsonArray();
        value.add(new JsonPrimitive(name));
        value.add(new JsonPrimitive(descriptor));
        members.add(key, value);
    }
}
