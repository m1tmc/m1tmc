// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "codec/MinecraftCompression.hpp"
#include "codec/VarInt.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/play/PlayPacketName.hpp"

namespace m1tmc {

using std::byte;
using std::string;
using std::unexpected;
using std::vector;
using std::chrono::steady_clock;

std::expected<InterfaceReceipt, string> ProxySession::update_interface(const InterfaceRequest& request) {
    if (!can_inject() || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        return unexpected("Minecraft interface updates require an inspected, encrypted Play connection.");
    }

    constexpr auto direction = PacketDirection::ServerToClient;
    const PacketContext context{*client_protocol_version, ProtocolState::Play, direction};
    const bool release = request.operation.empty();
    auto next = minecraft;
    auto resolved = request;
    if (entity_tracker && (world_visual_operation(request.operation) || request.operation == "play_sound" || request.operation == "particles")) {
        if (const auto* position = entity_tracker->player_position()) {
            resolved.player = EffectPosition{position->x, position->y, position->z};
        }
    }
    auto update = next.apply(*client_protocol_version, resolved, steady_clock::now());
    if (!update) {
        return unexpected(update.error());
    }

    InterfaceReceipt result{{}, std::move(update->notice), update->opened_menu};
    if (update->packets.empty()) {
        minecraft = std::move(next);
        return result;
    }
    if (update->packets.size() > request.available) {
        return unexpected("This Minecraft update would exceed the 64 packet limit.");
    }

    vector<byte> plaintext;
    for (const auto& packet : update->packets) {
        const auto frame = encode_injected_packet(packet, context, compression_threshold);
        if (!frame) {
            return unexpected(frame.error());
        }
        plaintext.insert(plaintext.end(), frame->begin(), frame->end());
    }

    if (interception.blocks(direction) || !client_endpoint.queue.can_push(plaintext.size())) {
        if (release) {
            pending_interface_cleanup[request.owner] = request.let_messages_expire;
            return InterfaceReceipt{{}, "Minecraft cleanup is waiting for the client write queue."};
        }
        return unexpected("Release held client packets and wait for room in the write queue.");
    }
    if (!release && !request.permission->load()) {
        return unexpected("Minecraft interface update cancelled.");
    }

    auto encrypted = client_endpoint.encryptor->process(plaintext);
    if (!encrypted) {
        close_connection();
        return unexpected("Minecraft interface encryption failed. Connection closed.");
    }

    vector<PlayPacketEvent> events;
    vector<std::pair<std::uint64_t, std::int32_t>> deliveries;
    for (const auto& packet : update->packets) {
        const auto& event = events.emplace_back(play_event_source.make_injected_event(packet, context));
        deliveries.emplace_back(event.sequence, packet.identifier);
        result.sequences.push_back(event.sequence);
    }
    const bool queued = queue_write(direction, std::move(*encrypted), [this, context, deliveries = std::move(deliveries)](const auto& error, std::size_t) {
        for (const auto& [sequence, id] : deliveries) {
            publish_event(play_event_source.make_delivery_event(sequence, context, id, !error, error ? error.message() : string{}));
        }
    });
    if (!queued) {
        return unexpected("Connection closed before the Minecraft update could be queued.");
    }

    minecraft = std::move(next);
    for (auto& event : events) {
        publish_event(std::move(event));
    }
    return result;
}

void ProxySession::correct_menu(const std::vector<MinecraftPacket>& packets) {
    if (packets.empty()) {
        return;
    }
    const PacketContext context{*client_protocol_version, ProtocolState::Play, PacketDirection::ServerToClient};
    vector<byte> plaintext;
    for (const auto& packet : packets) {
        const auto frame = encode_injected_packet(packet, context, compression_threshold);
        if (!frame) {
            close_connection();
            return;
        }
        plaintext.insert(plaintext.end(), frame->begin(), frame->end());
    }
    if (!client_endpoint.queue.can_push(plaintext.size())) {
        close_connection();
        return;
    }
    auto encrypted = client_endpoint.encryptor->process(plaintext);
    if (!encrypted || !queue_write(context.direction, std::move(*encrypted), {})) {
        close_connection();
    }
}

void ProxySession::flush_interface_cleanup() {
    if (!pending_interface_cleanup.empty() && can_inject() && !interception.blocks(PacketDirection::ServerToClient)) {
        const auto pending = std::exchange(pending_interface_cleanup, {});
        for (const auto& [owner, let_messages_expire] : pending) {
            InterfaceRequest release{owner, {}, {}, {}};
            release.let_messages_expire = let_messages_expire;
            update_interface(release);
        }
    }
}

bool ProxySession::observe_interface(const PacketContext& context, std::int32_t identifier, std::span<const byte> payload, vector<byte>& output) {
    if (!agent_encryption_enabled) {
        return false;
    }
    const auto name = get_play_packet_name(identifier, context);
    if (!name) {
        return false;
    }
    const bool to_server = context.direction == PacketDirection::ClientToServer;
    if (to_server && (minecraft.menu.local(context.protocol_version, *name, payload) || minecraft.local_interaction(*name, payload))) {
        return true;
    }
    const auto translated = minecraft.menu.translate_window(context.protocol_version, to_server, identifier, *name, payload);
    const auto forward = [&] {
        if (!translated) {
            return false;
        }
        const auto frame = encode_injected_packet(*translated, context, compression_threshold);
        if (!frame) {
            close_connection();
        } else {
            output.insert(output.end(), frame->begin(), frame->end());
        }
        return true;
    };
    if (to_server) {
        return forward();
    }
    if (*name == "update_time" || *name == "game_state_change") {
        if (const auto replacement = minecraft.atmosphere(context.protocol_version, *name, payload)) {
            if (const auto frame = encode_injected_packet(*replacement, context, compression_threshold)) {
                output.insert(output.end(), frame->begin(), frame->end());
                return true;
            }
        }
        return false;
    }
    const bool leaving = is_play_state_transition_packet(identifier, context);
    if (leaving) {
        pending_interface_cleanup.clear();
    }
    const auto before = leaving ? minecraft.reset(context.protocol_version) :
        minecraft.observe(context.protocol_version, *name, payload, steady_clock::now());

    for (const auto& packet : before) {
        const auto frame = encode_injected_packet(packet, context, compression_threshold);
        if (frame) {
            output.insert(output.end(), frame->begin(), frame->end());
        }
    }
    return forward();
}

void ProxySession::observe_released_frames(vector<byte>& frames, const PacketContext& context) {
    std::span<const byte> remaining(frames);
    vector<byte> output;
    while (!remaining.empty()) {
        const auto length = decode_varint(remaining);
        if (!length || !*length || (**length).value <= 0) {
            return;
        }
        const auto header = (**length).encoded_byte_count;
        const auto size = header + static_cast<std::size_t>((**length).value);
        if (size > remaining.size()) {
            return;
        }

        const auto frame = remaining.first(size);
        const auto body = frame.subspan(header);
        bool replaced = false;
        if (compression_threshold) {
            const auto decoded = decode_compressed_packet(body, *compression_threshold);
            if (decoded) {
                if (const auto packet = decode_minecraft_packet(*decoded)) {
                    replaced = observe_interface(context, packet->identifier, packet->payload, output);
                }
            }
        } else if (const auto packet = decode_minecraft_packet(body)) {
            replaced = observe_interface(context, packet->identifier, packet->payload, output);
        }

        if (!replaced) {
            output.insert(output.end(), frame.begin(), frame.end());
        }
        remaining = remaining.subspan(size);
    }
    frames = std::move(output);
}

}
