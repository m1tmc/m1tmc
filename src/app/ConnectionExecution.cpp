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

}

void ConnectionService::initialize_runners() {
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

    if (!program_runner) {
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

        const auto update_interface = [this](const SessionSnapshot& binding, const InterfaceRequest& request) -> expected<InterfaceReceipt, string> {
            return proxy ? proxy->update_interface(binding, request) : unexpected("Proxy stopped.");
        };

        program_runner = make_unique<ProgramRunner>(context, send_packet, write_trace, replace_packet, cancel_replacement, read_session, read_entity, read_world, change_network_delay, select_entities, update_interface);
    }

    if (!proxy) {
        return;
    }

    if (options.program_sessions.size() > 1 && observers.empty()) {
        for (const auto number : options.program_sessions) {
            const auto report = [number](const string& line) {
                SynchronizedOutput(cout) << "[Session " << number << "] " << line << '\n';
            };

            observers.emplace(number, make_unique<ProgramRunner>(context, ProgramRunner::Send{}, report,
                ProgramRunner::Replace{}, ProgramRunner::CancelReplacement{}, read_session));
        }
    }

    configure_block_observer();
    ProxyServer* server = proxy.get();
    test_run_replay_source = true;
    retained_test_run = {};

    const auto send_case = [this, server](uint64_t session, const MinecraftPacket& packet, PacketDirection direction, uint64_t source_sequence) {
        const auto replay_sequence = test_run_replay_source && source_sequence ? optional<uint64_t>(source_sequence) : std::nullopt;

        return server->script_send(session, packet, direction, replay_sequence);
    };
    test_run = make_unique<PacketTestRunRunner>(context, send_case, read_session);

    const auto generation = startup_generation;
    proxy->set_packet_observer([this, generation, script = program_runner->observer(), cases = test_run->observer()](uint64_t number, const PlayPacketEvent& event) {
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

    proxy->set_session_end_observer([this, generation, script = program_runner->closed_observer(), cases = test_run->closed_observer()](uint64_t number, SessionEnd reason) {
        if (generation == startup_generation) {
            if (reason != SessionEnd::None) {
                connection_status.last_session_end = reason;
            }

            script(number);
            cases(number);

            if (const auto found = observers.find(number); found != observers.end()) {
                found->second->closed_observer()(number);
            }
        }
    });
}

expected<uint64_t, string> ConnectionService::start_script(uint64_t number, std::string_view source, const ProgramEventInvocation* event, ExecutionPermission permission, const ProgramInputs& inputs) {
    if (!number) {
        const auto parsed = parse_program(source);

        if (!parsed) {
            return unexpected(parsed.error());
        }

        if (event || program_requires_session(*parsed) || program_inputs_require_session(inputs)) {
            return unexpected("This workflow requires a compatible Minecraft connection.");
        }

        if (!program_runner) {
            initialize_runners();
        }

        return accept_script({0, ProtocolState::Play, parsed->protocol_version, false, false}, source, event, std::move(permission), inputs);
    }

    if (!proxy || !program_runner) {
        return unexpected("Start the proxy before running a network workflow.");
    }

    for (const auto& session : proxy->session_snapshots()) {
        if (session.number == number) {
            return accept_script(session, source, event, std::move(permission), inputs);
        }
    }

    return unexpected("Connection is no longer active.");
}

expected<uint64_t, string> ConnectionService::accept_script(const SessionSnapshot& session, std::string_view source, const ProgramEventInvocation* event, ExecutionPermission permission, const ProgramInputs& inputs) {
    const auto current_test_run = test_run_snapshot();

    if (current_test_run.status == PacketTestRunStatus::Running || current_test_run.status == PacketTestRunStatus::Stopping) {
        return unexpected("Stop the active test run and wait for its queued write before starting a script or workflow.");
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

    const auto before = program_runner->snapshot().run_id;
    const auto result = program_runner->run(session.number, *session.protocol, source, event, std::move(permission), inputs, program_access);
    const auto after = program_runner->snapshot();

    if (after.run_id == before) {
        return unexpected(result);
    }

    script_trace.clear();
    record_script_trace(result);

    return after.run_id;
}

string ConnectionService::stop_script(uint64_t run_id) {
    const auto current = script_snapshot();
    if (!current.active()) {
        return "No script is running.";
    }

    if (run_id && current.run_id != run_id) {
        return "Run no longer matches. The current script was not stopped.";
    }

    const auto message = program_runner->stop();
    record_script_trace(message);

    return message;
}

ProgramSnapshot ConnectionService::script_snapshot() const {
    if (program_runner) {
        auto current = program_runner->snapshot();
        if (current.run_id) {
            return current;
        }
    }

    return {};
}

void ConnectionService::record_script_trace(const string& line) {
    if (script_trace.size() == MAXIMUM_SCRIPT_TRACE_LINES) {
        script_trace.erase(script_trace.begin());
    }

    script_trace.push_back(ProgramTrace::bounded_line(line));

    const auto phase = program_runner ? program_runner->phase() : ProgramPhase::Idle;
    const bool failed = phase == ProgramPhase::Failed || phase == ProgramPhase::TimedOut;
    SynchronizedOutput(cout) << (failed ? "[ERROR] [Program] " : "[INFO] [Program] ") << line << '\n';
}

expected<uint64_t, string> ConnectionService::arm_interception_rule(const SessionSnapshot& binding, std::string_view source, string name, ExecutionPermission permission) {
    if (!proxy) {
        return unexpected("Proxy stopped; rule not enabled.");
    }

    const auto parsed = parse_program(source);

    if (!parsed ||
        parsed->steps.size() != 1 ||
        parsed->steps.front().action != ProgramAction::Replace ||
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

expected<uint64_t, string> ConnectionService::start_test_run(const SessionSnapshot& binding, const PacketVariantBatch& batch, const PacketTestRunOptions& options, ExecutionPermission permission) {
    if (!proxy || !test_run || !permission || !permission->load()) {
        return unexpected("A test run requires an active proxy and explicit execution approval.");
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
        return unexpected("The approved test connection or protocol generation is no longer current.");
    }

    return accept_test_run(binding.number, batch, options, std::move(permission), false);
}

expected<uint64_t, string> ConnectionService::accept_test_run(uint64_t session, const PacketVariantBatch& batch, const PacketTestRunOptions& options, ExecutionPermission permission, bool replay_source) {
    if (!test_run) {
        return unexpected("Start the connection before running a test.");
    }

    if (script_snapshot().active()) {
        return unexpected("Stop the active script or workflow before starting a test.");
    }

    const auto started = test_run->start(session, batch, options, std::move(permission));

    if (!started) {
        return unexpected(started.error());
    }

    test_run_replay_source = replay_source;
    return test_run->snapshot().run_id;
}

string ConnectionService::stop_test_run(uint64_t run_id) {
    if (!test_run || !run_id || test_run->snapshot().run_id != run_id) {
        return "The requested test run is no longer active.";
    }

    return test_run->stop();
}

PacketTestRunSnapshot ConnectionService::test_run_snapshot() const {
    return test_run ? test_run->snapshot() : retained_test_run;
}

}
