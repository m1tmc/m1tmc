// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyApplication.hpp"

#include <csignal>
#include <iostream>
#include <stdexcept>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::asio::ip::tcp;
using boost::system::error_code;
using std::cout;
using std::expected;
using std::int32_t;
using std::make_unique;
using std::move;
using std::optional;
using std::osyncstream;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::filesystem::path;

ProxyApplication::ProxyApplication(ProxyOptions options) : ConnectionService(move(options)), signals(context, SIGINT, SIGTERM) {
}

ProxyApplication::~ProxyApplication() {
    shutdown();
}

UpstreamTarget ProxyApplication::resolve_target() {
    tcp::resolver resolver(context);
    error_code error;
    const auto targets = resolver.resolve(options.target_host, to_string(options.target_port), error);
    if (error || targets.empty()) {
        throw runtime_error("Could not resolve target host " + options.target_host + ':' + to_string(options.target_port) + '.');
    }
    return {options.target_host, options.target_port, targets.begin()->endpoint()};
}

void ProxyApplication::run() {
    if (options.tui && !TerminalUi::supported()) {
        throw runtime_error("TUI requires an interactive terminal with TERM set (not dumb).");
    }
    const auto target = resolve_target();
    start_capture();
    start_agent();
    start_events();
    proxy = make_unique<ProxyServer>(context, options.listen, target, options.mode, observations->dispatcher(), keys);
    if (options.tui) {
        start_ui();
    }
    signals.async_wait([this](const error_code& error, int) {
        if (!error) {
            context.stop();
        }
    });
    proxy->start();
    context.run();
    shutdown();
}

ScriptWorkspaceAccess ProxyApplication::script_workspace() {
    ScriptWorkspaceAccess scripts;
    scripts.directory = default_script_directory();
    scripts.check = [](string_view source) {
        const auto parsed = parse_experiment_script(source);
        if (!parsed) {
            return parsed.error();
        }
        return string("Syntax valid; runtime values checked during execution. Nothing sent.");
    };
    scripts.run = [this](uint64_t number, string_view source) {
        const auto started = start_script(number, source);
        return started ? (number ? string("Script started for session ") + to_string(number) + ". Stop cancels future steps."
                                 : string("Local calculation started. No Minecraft connection is used."))
                       : started.error();
    };
    scripts.stop = [this] {
        return stop_script();
    };
    scripts.status = [this] {
        if (!experiment) {
            return string("Proxy stopped.");
        }
        return experiment->status();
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
    tui->set_entity_workspace(move(entities));
    FingerprintWorkspaceAccess fingerprints;
    fingerprints.snapshot = [this] {
        if (!proxy) {
            return FingerprintSnapshot{};
        }
        return proxy->fingerprint_snapshot();
    };
    fingerprints.target = options.target_host + ':' + to_string(options.target_port);
    tui->set_fingerprint_workspace(move(fingerprints));
    MutationWorkspaceAccess mutations;
    mutations.generate = [this](uint64_t number, uint64_t draft, const PacketMutationRecipe& recipe) -> expected<PacketMutationBatch, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->generate_mutations(number, draft, recipe);
    };
    mutations.stage = [this](uint64_t number, string_view batch, size_t index) -> expected<uint64_t, string> {
        if (!proxy) {
            return unexpected("Proxy stopped.");
        }
        return proxy->stage_mutation(number, batch, index);
    };
    mutations.run = [this](uint64_t number, string_view batch_id, const PacketCampaignOptions& options) -> expected<void, string> {
        if (!proxy || !campaign) {
            return unexpected("Start the proxy before running a campaign.");
        }
        const auto batch = proxy->mutation_snapshot(number, batch_id);
        if (!batch) {
            return unexpected(batch.error());
        }
        const auto started = accept_campaign(number, *batch, options, {}, true);
        if (!started) {
            return unexpected(started.error());
        }
        return {};
    };
    mutations.stop = [this](uint64_t number) {
        if (!campaign || campaign->snapshot().session != number) {
            return string("No campaign is running for this session.");
        }
        return campaign->stop();
    };
    mutations.campaign = [this] {
        if (!campaign) {
            return PacketCampaignSnapshot{};
        }
        return campaign->snapshot();
    };
    tui->set_mutation_workspace(move(mutations), script_directory);
}

void ProxyApplication::start_ui(ProxyConnectionAccess connection) {
    if (proxy) {
        proxy->enable_history();
        start_experiments();
    }
    auto scripts = script_workspace();
    const auto script_directory = scripts.directory;
    auto drafts = draft_workspace();
    auto interception = interception_workspace();
    const auto read_sessions = [this] {
        if (!proxy) {
            return vector<SessionSnapshot>{};
        }
        return proxy->session_snapshots();
    };
    const auto read_history = [this](uint64_t session, const PacketHistoryFilter& filter) {
        if (!proxy) {
            return PacketHistorySnapshot{};
        }
        return proxy->history_snapshot(session, filter);
    };
    const auto read_status = [this] {
        auto lines = status_lines();
        if (proxy) {
            const auto endpoint = proxy->listen_endpoint();
            const auto address = endpoint.address().to_string();
            const auto listener = (endpoint.address().is_v6() ? '[' + address + ']' : address) + ':' + to_string(endpoint.port());
            lines.insert(lines.begin(), "Connection status: listening | " + listener);
        } else {
            lines.insert(lines.begin(), connection_status.state == ProxyConnectionState::Starting ? "Connection status: starting" : "Connection status: stopped");
            if (connection_status.state == ProxyConnectionState::Stopped && !connection_status.message.empty() && connection_status.message != "Proxy stopped.") {
                lines.push_back("Proxy error: " + connection_status.message);
            }
        }
        return lines;
    };
    tui = make_unique<TerminalUi>(context, read_sessions, read_history, move(drafts), read_status, move(interception), move(scripts), move(connection));
    configure_research_workspaces(script_directory);
    tui->start();
}

void ProxyApplication::on_started() {
    if (tui) {
        tui->reset_workspaces();
        configure_research_workspaces(default_script_directory());
    }
}

void ProxyApplication::on_stopped() {
    if (tui) {
        tui->reset_workspaces();
    }
}

void ProxyApplication::shutdown() {
    if (stopped) {
        return;
    }
    stopped = true;
    context.stop();
    if (tui) {
        tui->stop();
    }
    stop_proxy();
    if (tui) {
        osyncstream(cout) << "TUI closed. Proxy stopped.\n";
    }
}

}
