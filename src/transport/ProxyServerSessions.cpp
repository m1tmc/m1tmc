// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxyServer.hpp"

#include "transport/ProxySession.hpp"

#include <utility>

namespace m1tmc {

using std::expected;
using std::int32_t;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

vector<SessionSnapshot> ProxyServer::session_snapshots() const {
    vector<SessionSnapshot> result;
    result.reserve(sessions->size());

    for (const auto& [number, session] : *sessions) {
        if (!session->is_closed()) {
            result.push_back(session->snapshot(number));
        }
    }

    return result;
}

PacketHistorySnapshot ProxyServer::history_snapshot(uint64_t number, const PacketHistoryFilter& filter) const {
    const auto session = active_session(number);

    if (!session) {
        return {};
    }

    return session->history_snapshot(filter);
}

expected<PacketHistoryEntry, string> ProxyServer::packet_snapshot(uint64_t number, uint64_t sequence) const {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active. Timeline metadata cannot supply packet bytes.");
    }

    return session->packet_snapshot(sequence);
}

std::optional<EntityAliasServer> ProxyServer::entity_alias_server(uint64_t number) const {
    if (!active_session(number)) {
        return {};
    }

    return EntityAliasServer{target.host, target.port};
}

EntityTargetSnapshot ProxyServer::targeting_snapshot(uint64_t number, std::string_view release) const {
    const auto session = active_session(number);

    return session ? session->targeting_snapshot(release) : EntityTargetSnapshot{};
}

EntityViewpoint ProxyServer::viewpoint_snapshot(uint64_t number, int32_t id, uint64_t lifetime, std::string_view release) const {
    const auto session = active_session(number);

    if (session) {
        return session->viewpoint_snapshot(id, lifetime, release);
    }

    EntityViewpoint unavailable;
    unavailable.sample.issue = "The POV connection is no longer active";

    return unavailable;
}

EntitySnapshot ProxyServer::entity_snapshot(uint64_t number, string_view filter, bool include_removed, std::size_t maximum_entries, std::span<const string> named_uuids) const {
    const auto session = active_session(number);

    if (!session) {
        return {};
    }

    return session->entity_snapshot(filter, include_removed, maximum_entries, named_uuids);
}

EntityHistorySnapshot ProxyServer::entity_history_snapshot(uint64_t number, int32_t id, uint64_t generation) const {
    const auto session = active_session(number);

    if (!session) {
        return {};
    }

    return session->entity_history_snapshot(id, generation);
}

FingerprintSnapshot ProxyServer::fingerprint_snapshot(uint64_t number) const {
    if (!fingerprint_collector) {
        return {};
    }

    return fingerprint_collector->snapshot(number);
}

DraftWorkspaceSnapshot ProxyServer::draft_snapshot(uint64_t number) const {
    const auto session = active_session(number);

    if (!session) {
        return {};
    }

    return session->draft_snapshot();
}

expected<uint64_t, string> ProxyServer::create_draft(uint64_t number, const PacketHistoryEntry& entry) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active.");
    }

    return session->create_draft(entry);
}

expected<void, string> ProxyServer::change_draft(uint64_t number, const DraftCommand& command) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active.");
    }

    return session->change_draft(command);
}

expected<uint64_t, string> ProxyServer::send_draft(uint64_t number, uint64_t id) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active.");
    }

    return session->send_draft(id);
}

expected<uint64_t, string> ProxyServer::send_packet_draft(uint64_t number, const PacketHistoryEntry& source, const vector<std::byte>& payload) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active.");
    }

    const auto created = session->create_draft(source);

    if (!created) {
        return unexpected(created.error());
    }

    const auto changed = session->change_draft({DraftAction::Edit, *created, payload});
    const auto sent = changed ? session->send_draft(*created) : expected<uint64_t, string>(unexpected(changed.error()));
    static_cast<void>(session->change_draft({DraftAction::Delete, *created, {}}));

    return sent;
}

expected<PacketVariantBatch, string> ProxyServer::generate_variants(uint64_t number, uint64_t draft, const PacketVariationSettings& recipe) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active.");
    }

    return session->generate_variants(draft, recipe);
}

expected<uint64_t, string> ProxyServer::stage_variant(uint64_t number, string_view batch_id, size_t index) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active.");
    }

    return session->stage_variant(batch_id, index);
}

expected<PacketVariantBatch, string> ProxyServer::variant_snapshot(uint64_t number, string_view batch_id) const {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active.");
    }

    return session->variant_snapshot(batch_id);
}

InterceptionSnapshot ProxyServer::interception_snapshot(uint64_t number) {
    const auto session = active_session(number);

    if (!session) {
        return {};
    }

    return session->interception_snapshot();
}

string ProxyServer::interception_command(uint64_t number, const InterceptionCommand& command) {
    const auto session = active_session(number);

    if (!session) {
        return "Session is no longer active or does not exist.";
    }

    return session->interception_command(command);
}

expected<uint64_t, string> ProxyServer::script_send(uint64_t number, const MinecraftPacket& packet, PacketDirection direction, optional<uint64_t> replay_of) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active or does not exist.");
    }

    return session->queue_injected_packet(packet, direction, replay_of);
}

expected<void, string> ProxyServer::script_replace(uint64_t number, const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms, ReplacementCompletion completion, ExecutionPermission permission) {
    const auto session = active_session(number);

    if (!session) {
        return unexpected("Session is no longer active or does not exist.");
    }

    return session->arm_script_replacement(packet, direction, timeout_ms, std::move(completion), std::move(permission));
}

void ProxyServer::cancel_script_replacement(uint64_t number) {
    const auto session = active_session(number);

    if (session) {
        session->cancel_script_replacement();
    }
}

expected<uint64_t, string> ProxyServer::arm_interception_rule(const SessionSnapshot& binding, const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms, string name, ExecutionPermission permission) {
    const auto session = active_session(binding);

    if (!session) {
        return unexpected("Session or protocol generation changed; rule not enabled.");
    }

    return session->arm_interception_rule(packet, direction, timeout_ms, std::move(name), std::move(permission));
}

void ProxyServer::disarm_interception_rule(const SessionSnapshot& binding, uint64_t id) {
    if (const auto session = active_session(binding)) {
        session->disarm_interception_rule(id);
    }
}

vector<PacketReplacementSnapshot> ProxyServer::interception_rules(uint64_t number) {
    const auto session = active_session(number);
    auto result = session ? session->interception_rules() : vector<PacketReplacementSnapshot>{};

    for (auto& rule : result) {
        rule.session = number;
    }

    return result;
}

std::expected<InterfaceReceipt, string> ProxyServer::update_interface(const SessionSnapshot& binding, const InterfaceRequest& request) {
    const auto session = active_session(binding);
    if (!session) {
        return unexpected("The Minecraft connection or protocol generation changed.");
    }

    return session->update_interface(request);
}

std::expected<void, string> ProxyServer::set_network_delay(const SessionSnapshot& binding, optional<uint64_t> c2s, optional<uint64_t> s2c, std::function<bool()> valid) {
    const auto session = active_session(binding);

    if (!session) {
        return unexpected("Network Delay session or protocol generation changed.");
    }

    return session->set_network_delay(c2s, s2c, std::move(valid));
}

shared_ptr<ProxySession> ProxyServer::active_session(uint64_t number) const {
    const auto found = sessions->find(number);

    if (found == sessions->end() || found->second->is_closed()) {
        return {};
    }

    return found->second;
}

shared_ptr<ProxySession> ProxyServer::active_session(const SessionSnapshot& binding) const {
    const auto session = active_session(binding.number);

    if (!session) {
        return {};
    }

    const auto current = session->snapshot(binding.number);

    if (current.identity != binding.identity ||
        current.protocol_generation != binding.protocol_generation ||
        current.protocol != binding.protocol ||
        current.state != binding.state) {
        return {};
    }

    return session;
}

}
