// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

final class ClientHooks {
    static final String MOUSE = "net.minecraft.client.MouseHandler";
    static final String PACKET_LISTENER = "net.minecraft.network.PacketListener";

    final String press;
    final String frame;
    final String listener;
    final String disconnect;
    final boolean buttonInfo;
    final boolean legacy;
    final boolean preCamera;

    ClientHooks(ClientMappings mappings) {
        legacy = mappings.legacy();
        preCamera = mappings.preCamera();

        if (legacy) {
            press = mappings.firstMember("net.minecraft.client.Minecraft", "poll()", "tick()");
            frame = "target(float)";
            listener = "legacy.Listener";
            disconnect = "disconnect(legacy.Text)";
            buttonInfo = false;
            return;
        }

        press = mappings.firstMember(MOUSE, "onPress(long,int,int,int)", "onButton(long,net.minecraft.client.input.MouseButtonInfo,int)");
        buttonInfo = press.startsWith("onButton(");
        frame = buttonInfo
            ? mappings.firstMember(MOUSE, "handleAccumulatedMovement()")
            : mappings.firstMember(MOUSE, "turnPlayer(double)", "turnPlayer()");

        listener = mappings.hasType("net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl")
            ? "net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl"
            : "net.minecraft.client.multiplayer.ClientPacketListener";
        disconnect = mappings.firstMember(PACKET_LISTENER, "onDisconnect(net.minecraft.network.DisconnectionDetails)", "onDisconnect(net.minecraft.network.chat.Component)");
    }
}
