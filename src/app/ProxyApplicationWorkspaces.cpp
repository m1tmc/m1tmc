// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyApplication.hpp"

#include "ui/localization/Localization.hpp"

#include <utility>

namespace m1tmc {

using std::expected;
using std::int32_t;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::filesystem::path;

ScriptWorkspaceAccess ProxyApplication::script_workspace() {
    ScriptWorkspaceAccess scripts;
    scripts.directory = default_script_directory();

    scripts.check = [](string_view source) {
        const auto parsed = parse_program(source);

        if (!parsed) {
            return parsed.error();
        }

        return string(community_messages().text("tui.proxyapplicationworkspaces.syntax_valid_runtime_values_checked_during_execution_nothing_sent"));
    };

    scripts.run = [this](uint64_t number, string_view source, const ProgramInputs& values) {
        const auto started = start_script(number, source, nullptr, {}, values);

        if (!started) {
            return started.error();
        }

        if (number) {
            return community_messages().text("tui.proxyapplicationworkspaces.script_started_for_session_stop_cancels_future_steps", {{"number", to_string(number)}});
        }

        return string(community_messages().text("tui.proxyapplicationworkspaces.local_calculation_started_no_minecraft_connection_is_used"));
    };

    scripts.stop = [this] {
        return stop_script();
    };
    scripts.status = [this] {
        if (!program_runner) {
            return string("Proxy stopped.");
        }

        return program_runner->status();
    };

    scripts.snapshot = [this] {
        return script_snapshot();
    };
    scripts.trace = [this] {
        return script_trace;
    };

    return scripts;
}

DraftWorkspaceAccess ProxyApplication::draft_workspace() {
    DraftWorkspaceAccess drafts;

    drafts.snapshot = [this](uint64_t number) {
        if (!proxy) {
            return DraftWorkspaceSnapshot{};
        }

        return proxy->draft_snapshot(number);
    };

    drafts.create = [this](uint64_t number, const PacketHistoryEntry& entry) -> expected<uint64_t, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }

        return proxy->create_draft(number, entry);
    };

    drafts.change = [this](uint64_t number, const DraftCommand& command) -> expected<void, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }

        return proxy->change_draft(number, command);
    };

    drafts.send = [this](uint64_t number, uint64_t id) -> expected<uint64_t, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }

        return proxy->send_draft(number, id);
    };

    return drafts;
}

InterceptionWorkspaceAccess ProxyApplication::interception_workspace() {
    InterceptionWorkspaceAccess interception;

    interception.snapshot = [this](uint64_t session) {
        if (!proxy) {
            return InterceptionSnapshot{};
        }

        return proxy->interception_snapshot(session);
    };

    interception.command = [this](uint64_t session, const InterceptionCommand& command) {
        if (!proxy) {
            return string("Proxy stopped.");
        }

        return proxy->interception_command(session, command);
    };

    return interception;
}

void ProxyApplication::configure_research_workspaces(const path& script_directory) {
    EntityWorkspaceAccess entities;
    entities.aliases_file = default_entity_aliases_path();

    entities.reference_release = [this](uint64_t number) { return entity_reference_release(number); };
    entities.server = [this](uint64_t number) {
        return proxy ? proxy->entity_alias_server(number) : std::nullopt;
    };

    entities.snapshot = [this](uint64_t number, string_view filter, bool include_removed) {
        if (!proxy) {
            return EntitySnapshot{};
        }

        return proxy->entity_snapshot(number, filter, include_removed);
    };

    entities.named_snapshot = [this](uint64_t number, string_view filter, bool include_removed, std::span<const string> named) {
        return proxy ? proxy->entity_snapshot(number, filter, include_removed, 50, named) : EntitySnapshot{};
    };

    entities.history = [this](uint64_t number, int32_t id, uint64_t generation) {
        if (!proxy) {
            return EntityHistorySnapshot{};
        }

        return proxy->entity_history_snapshot(number, id, generation);
    };

    entities.packet = [this](uint64_t number, uint64_t sequence) -> expected<PacketHistoryEntry, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }

        return proxy->packet_snapshot(number, sequence);
    };

    tui->set_entity_workspace(std::move(entities));

    FingerprintWorkspaceAccess fingerprints;
    fingerprints.snapshot = [this] {
        if (!proxy) {
            return FingerprintSnapshot{};
        }

        return proxy->fingerprint_snapshot();
    };
    if (proxy) {
        fingerprints.target = connection_status.server.empty() ? options.target_host + ':' + to_string(options.target_port) : connection_status.server;
    }

    tui->set_fingerprint_workspace(std::move(fingerprints));

    PacketVariationWorkspaceAccess packet_testing;
    packet_testing.generate = [this](uint64_t number, uint64_t draft, const PacketVariationSettings& recipe) -> expected<PacketVariantBatch, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }

        return proxy->generate_variants(number, draft, recipe);
    };

    packet_testing.stage = [this](uint64_t number, string_view batch, size_t index) -> expected<uint64_t, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }

        return proxy->stage_variant(number, batch, index);
    };

    packet_testing.run = [this](uint64_t number, string_view batch_id, const PacketTestRunOptions& options) -> expected<void, string> {
        if (!proxy || !test_run) {
            return unexpected(community_messages().text("tui.proxyapplicationworkspaces.start_the_proxy_before_running_a_campaign"));
        }

        const auto batch = proxy->variant_snapshot(number, batch_id);

        if (!batch) {
            return unexpected(batch.error());
        }

        const auto started = accept_test_run(number, *batch, options, {}, true);

        if (!started) {
            return unexpected(started.error());
        }

        return {};
    };

    packet_testing.stop = [this](uint64_t number) {
        if (!test_run || test_run->snapshot().session != number) {
            return string(community_messages().text("tui.proxyapplicationworkspaces.no_campaign_is_running_for_this_session"));
        }

        return test_run->stop();
    };
    packet_testing.test_run = [this] {
        if (!test_run) {
            return PacketTestRunSnapshot{};
        }

        return test_run->snapshot();
    };

    tui->set_packet_testing(std::move(packet_testing), script_directory);
}

}
