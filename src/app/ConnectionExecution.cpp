// SPDX-License-Identifier: MPL-2.0

#include "app/ConnectionService.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <algorithm>
#include <iostream>
#include <utility>

namespace m1tmc {

using std::cout;
using std::expected;
using std::make_unique;
using std::optional;
using std::string;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr std::size_t MAXIMUM_SCRIPT_TRACE_LINES = 128;
constexpr std::size_t MAXIMUM_SCRIPT_TRACE_CHARACTERS = 1024;

}

void ConnectionService::start_experiments() {
    const auto read_session = [this](uint64_t number) -> optional<SessionSnapshot> {
        if (proxy) {
            for (const auto& session : proxy->session_snapshots()) {
                if (session.number == number) {
                    return session;
                }
            }
        }

        return {};
    };

    if (!experiment) {
        const auto send_packet = [this](uint64_t session, const MinecraftPacket& packet, PacketDirection direction) -> expected<uint64_t, string> {
            return proxy ? proxy->script_send(session, packet, direction) : unexpected("Proxy stopped.");
        };

        const auto replace_packet = [this](uint64_t session, const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout, ReplacementCompletion completion, ExecutionPermission permission) -> expected<void, string> {
            return proxy ? proxy->script_replace(session, packet, direction, timeout, std::move(completion), std::move(permission)) : unexpected("Proxy stopped.");
        };

        const auto cancel_replacement = [this](uint64_t session) {
            if (proxy) {
                proxy->cancel_script_replacement(session);
            }
        };

        const auto read_entity = [this](uint64_t session, std::int32_t id) -> optional<EntityRecord> {
            auto snapshot = proxy ? proxy->entity_snapshot(session, "id:" + to_string(id), false, 1) : EntitySnapshot{};

            return snapshot.entries.empty() ? std::nullopt : optional<EntityRecord>{std::move(snapshot.entries.front())};
        };

        const auto read_world = [this](uint64_t session) { return world_snapshot(session); };
        const auto write_trace = [this](const string& line) { record_script_trace(line); };
        const auto change_network_delay = [this](const SessionSnapshot& binding, optional<uint64_t> c2s, optional<uint64_t> s2c, std::function<bool()> valid) -> expected<void, string> {
            return proxy ? proxy->set_network_delay(binding, c2s, s2c, std::move(valid)) : unexpected("Proxy stopped.");
        };

        const auto select_entities = [this](uint64_t session, std::string_view filter, std::string_view scope) {
            if (!scope.empty()) {
                const auto server = entity_alias_server(session);

                if (!server || entity_alias_server_key(*server) != scope) {
                    return EntitySnapshot{};
                }
            }

            return entity_snapshot(session, filter, false, 2);
        };

        experiment = make_unique<ExperimentRunner>(context, send_packet, write_trace, replace_packet, cancel_replacement, read_session, read_entity, read_world, change_network_delay, select_entities);
    }

    if (!proxy) {
        return;
    }

    if (options.program_sessions.size() > 1 && observers.empty()) {
        for (const auto number : options.program_sessions) {
            const auto report = [number](const string& line) {
                SynchronizedOutput(cout) << "[Session " << number << "] " << line << '\n';
            };

            observers.emplace(number, make_unique<ExperimentRunner>(context, ExperimentRunner::Send{}, report,
                ExperimentRunner::Replace{}, ExperimentRunner::CancelReplacement{}, read_session));
        }
    }

    configure_block_observer();
    ProxyServer* server = proxy.get();
    campaign_replay_source = true;
    retained_campaign = {};

    const auto send_case = [this, server](uint64_t session, const MinecraftPacket& packet, PacketDirection direction, uint64_t source_sequence) {
        const auto replay_sequence = campaign_replay_source && source_sequence ? optional<uint64_t>(source_sequence) : std::nullopt;

        return server->script_send(session, packet, direction, replay_sequence);
    };
    campaign = make_unique<PacketCampaignRunner>(context, send_case, read_session);

    const auto generation = startup_generation;
    proxy->set_packet_observer([this, generation, script = experiment->observer(), cases = campaign->observer()](uint64_t number, const PlayPacketEvent& event) {
        if (generation != startup_generation) {
            return;
        }

        script(number, event);
        cases(number, event);

        const auto observer = packet_observer;

        if (observer) {
            observer(number, event);
        }
    });

    proxy->set_session_closed_observer([this, generation, script = experiment->closed_observer(), cases = campaign->closed_observer()](uint64_t number) {
        if (generation == startup_generation) {
            script(number);
            cases(number);

            if (const auto found = observers.find(number); found != observers.end()) {
                found->second->closed_observer()(number);
            }
        }
    });
}

expected<uint64_t, string> ConnectionService::start_script(uint64_t number, std::string_view source, const ExperimentEventInvocation* event, ExecutionPermission permission, const ExperimentInputs& inputs) {
    if (!number) {
        const auto parsed = parse_experiment_script(source);

        if (!parsed) {
            return unexpected(parsed.error());
        }

        if (event || experiment_requires_session(*parsed) || experiment_inputs_require_session(inputs)) {
            return unexpected("This workflow requires a compatible Minecraft connection.");
        }

        if (!experiment) {
            start_experiments();
        }

        return accept_script({0, ProtocolState::Play, parsed->protocol_version, false, false}, source, event, std::move(permission), inputs);
    }

    if (!proxy || !experiment) {
        return unexpected("Start the proxy before running a network workflow.");
    }

    for (const auto& session : proxy->session_snapshots()) {
        if (session.number == number) {
            return accept_script(session, source, event, std::move(permission), inputs);
        }
    }

    return unexpected("Connection is no longer active.");
}

expected<uint64_t, string> ConnectionService::accept_script(const SessionSnapshot& session, std::string_view source, const ExperimentEventInvocation* event, ExecutionPermission permission, const ExperimentInputs& inputs) {
    const auto current_campaign = campaign_snapshot();

    if (current_campaign.status == PacketCampaignStatus::Running || current_campaign.status == PacketCampaignStatus::Stopping) {
        return unexpected("Stop the active campaign and wait for its queued write before starting a Script or Workflow run.");
    }

    bool eligible = session.protocol.has_value();

    if (eligible && session.number) {
        eligible = event ? event->eligible_session(session) : session.can_run_packet_handler() || session.can_observe_entities();
    }

    if (!eligible) {
        return unexpected("Execution requires an eligible observed event, or a ready encrypted Play session for ordinary scripts.");
    }

    if (options.access_path && !program_access.delivery && program_access.datasets.empty()) {
        auto access = load_program_access(*options.access_path);

        if (!access) {
            return unexpected(access.error());
        }

        program_access = std::move(*access);
    }

    const auto before = experiment->snapshot().run_id;
    const auto result = experiment->run(session.number, *session.protocol, source, event, std::move(permission), inputs, program_access);
    const auto after = experiment->snapshot();

    if (after.run_id == before) {
        return unexpected(result);
    }

    script_trace.clear();
    record_script_trace(result);

    return after.run_id;
}

string ConnectionService::stop_script(uint64_t run_id) {
    if (!experiment || !experiment->snapshot().active()) {
        return "No script is running.";
    }

    if (run_id && experiment->snapshot().run_id != run_id) {
        return "Run no longer matches. The current script was not stopped.";
    }

    const auto message = experiment->stop();
    record_script_trace(message);

    return message;
}

ExperimentSnapshot ConnectionService::script_snapshot() const {
    if (experiment && experiment->snapshot().run_id) {
        return experiment->snapshot();
    }

    return {};
}

void ConnectionService::record_script_trace(const string& line) {
    if (script_trace.size() == MAXIMUM_SCRIPT_TRACE_LINES) {
        script_trace.erase(script_trace.begin());
    }

    script_trace.push_back(line.substr(0, MAXIMUM_SCRIPT_TRACE_CHARACTERS));

    const auto phase = experiment ? experiment->phase() : ExperimentPhase::Idle;
    const bool failed = phase == ExperimentPhase::Failed || phase == ExperimentPhase::TimedOut;
    SynchronizedOutput(cout) << (failed ? "[ERROR] [Experiment] " : "[INFO] [Experiment] ") << line << '\n';
}

expected<uint64_t, string> ConnectionService::arm_interception_rule(const SessionSnapshot& binding, std::string_view source, string name, ExecutionPermission permission) {
    if (!proxy) {
        return unexpected("Proxy stopped; rule not armed.");
    }

    const auto parsed = parse_experiment_script(source);

    if (!parsed ||
        parsed->steps.size() != 1 ||
        parsed->steps.front().action != ExperimentAction::Replace ||
        !parsed->steps.front().input ||
        binding.protocol != parsed->protocol_version) {
        return unexpected(parsed ? "Expected one native interception rule matching the session protocol." : parsed.error());
    }

    const auto& step = parsed->steps.front();
    const auto rule = parse_packet_replacement_rule(*step.input);

    if (!rule) {
        return unexpected(rule.error());
    }

    PacketReplacementRequest request{step.packet};
    request.rule = *rule;

    return proxy->arm_interception_rule(binding, request, step.direction, step.wait_ms, std::move(name), std::move(permission));
}

void ConnectionService::disarm_interception_rule(const SessionSnapshot& binding, uint64_t id) {
    if (proxy) {
        proxy->disarm_interception_rule(binding, id);
    }
}

vector<PacketReplacementSnapshot> ConnectionService::interception_rules(uint64_t session) {
    return proxy ? proxy->interception_rules(session) : vector<PacketReplacementSnapshot>{};
}

expected<uint64_t, string> ConnectionService::start_campaign(const SessionSnapshot& binding, const PacketMutationBatch& batch, const PacketCampaignOptions& options, ExecutionPermission permission) {
    if (!proxy || !campaign || !permission || !permission->load()) {
        return unexpected("Campaign requires an active proxy and explicit execution approval.");
    }

    const auto sessions = session_snapshots();
    const auto current = std::find_if(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item.number == binding.number &&
            !binding.identity.empty() &&
            item.identity == binding.identity &&
            item.protocol_generation == binding.protocol_generation &&
            item.protocol == binding.protocol &&
            item.state == binding.state;
    });

    if (current == sessions.end()) {
        return unexpected("The approved campaign connection or protocol generation is no longer current.");
    }

    return accept_campaign(binding.number, batch, options, std::move(permission), false);
}

expected<uint64_t, string> ConnectionService::accept_campaign(uint64_t session, const PacketMutationBatch& batch, const PacketCampaignOptions& options, ExecutionPermission permission, bool replay_source) {
    if (!campaign) {
        return unexpected("Start the proxy before running a campaign.");
    }

    if (script_snapshot().active()) {
        return unexpected("Stop the active Script or Workflow run before starting a campaign.");
    }

    const auto started = campaign->start(session, batch, options, std::move(permission));

    if (!started) {
        return unexpected(started.error());
    }

    campaign_replay_source = replay_source;
    return campaign->snapshot().run_id;
}

string ConnectionService::stop_campaign(uint64_t run_id) {
    if (!campaign || !run_id || campaign->snapshot().run_id != run_id) {
        return "The requested campaign is no longer active.";
    }

    return campaign->stop();
}

PacketCampaignSnapshot ConnectionService::campaign_snapshot() const {
    return campaign ? campaign->snapshot() : retained_campaign;
}

}
