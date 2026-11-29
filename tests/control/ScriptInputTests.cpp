// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "app/ConnectionService.hpp"
#include "control/ExperimentRunner.hpp"

#include <chrono>
#include <cstdio>
#include <limits>

namespace {

using m1tmc::ExperimentInputs;
using m1tmc::ExperimentPhase;
using m1tmc::ExperimentRunner;
using m1tmc::test::require;
using nlohmann::json;
using std::chrono::milliseconds;

const std::string SOURCE = "protocol 772\ninput target object\nshow-any object {\"input\":\"target\"}\n";

class CampaignServiceHarness : public m1tmc::ConnectionService {
public:
    CampaignServiceHarness() {
        session.identity = "campaign-connection";
        start_experiments();
        campaign = std::make_unique<m1tmc::PacketCampaignRunner>(io_context(), [this](auto, const auto&, auto, auto) -> std::expected<std::uint64_t, std::string> {
            ++sends;

            return 101;
        },
            [this](auto) {
                return std::optional{session};
            });
    }

    using ConnectionService::accept_campaign;

    void confirm_write() {
        m1tmc::PlayPacketEvent event;
        event.session_id = session.identity;
        event.delivery = m1tmc::PlayPacketDelivery{101, true, {}};
        campaign->observer()(session.number, event);
    }

    unsigned sends = 0;

private:
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
};

void declarations_and_limits() {
    const auto script = m1tmc::parse_experiment_script(SOURCE);

    require(script && script->input_types.at("target") == "object", "Input declarations must establish real typed native values without running anything.");
    require(!m1tmc::validate_experiment_inputs(*script, {}), "Declared inputs must be bound explicitly.");
    require(!m1tmc::validate_experiment_inputs(*script, {{"target", 5}}), "Wrong input types must fail before acceptance.");
    require(!m1tmc::validate_experiment_inputs(*script, {{"other", json::object()}}), "Bindings must not silently substitute a different input name.");
    require(!m1tmc::parse_experiment_script("input target object\ninput target object\nshow-any number 1"), "Duplicate declarations must be rejected.");
    require(!m1tmc::parse_experiment_script("input target object\nevent-packet packet\nshow-any number 1"), "External inputs must not leak into persistent event handlers.");
    require(!m1tmc::parse_experiment_script("show-any number 1\ninput target object"), "Declarations after execution must be rejected.");
    require(!m1tmc::validate_experiment_inputs(*script, {{"target", {{"kind", "entity_reference"}}}}), "Malformed lifetime references must not degrade into ordinary snapshots.");
    require(!m1tmc::validate_experiment_inputs(*script, {{"target", {{"position", {std::numeric_limits<double>::quiet_NaN(), 0, 0}}}}}), "Nonfinite observations must not enter native input values.");
    require(!m1tmc::validate_experiment_inputs(*script, {{"target", {{"data", std::string(m1tmc::MAXIMUM_SCRIPT_INPUT_BYTES, 'x')}}}}), "Source size limits must not replace the separate input byte budget.");

    const auto bytes = m1tmc::parse_experiment_script("input payload bytes\nshow-any bytes {\"input\":\"payload\"}");

    require(bytes && m1tmc::validate_experiment_inputs(*bytes, {{"payload", std::vector<unsigned>(m1tmc::MAXIMUM_NATIVE_BYTE_VALUE_BYTES, 0)}}), "Typed byte bindings must preserve the existing 4 KiB native byte-value capacity.");

    const json literal{{"object", {{"details", {{"operation", "divide"}, {"inputs", {1, 0}}}}, {"values", json::array({1, 2, 3})}}}};
    const auto value = m1tmc::evaluate_experiment_input(literal, {});

    require(value && value->at("details").at("operation") == "divide", "Nested recorded data must remain literal data, including expression-looking keys.");

    auto deep = json(1);

    for (int level = 0; level < 40; ++level) {
        deep = json{{"nested", deep}};
    }

    require(!m1tmc::validate_experiment_inputs(*script, {{"target", deep}}), "Native input nesting must remain bounded.");
}

void immutable_local_inputs() {
    m1tmc::ConnectionService service;
    ExperimentInputs inputs{{"target", {{"kind", "block_snapshot"}, {"stateId", 9}, {"position", {1, 64, -2}}, {"source", "recorded observation"}}}};
    const auto accepted = service.start_script(0, SOURCE, nullptr, {}, inputs);

    require(accepted.has_value(), "The shared connection service must accept explicitly bound local inputs through the existing runner.");

    inputs["target"]["stateId"] = 0;
    service.io_context().run_for(milliseconds(30));
    const auto state = service.script_snapshot();

    require(
        state.phase == ExperimentPhase::Completed &&
        state.shown_values &&
        state.shown_values->at(3)->value.at("stateId") == 9,
        "An accepted run must retain an immutable input snapshot, independent of subsequent UI edits."
    );

    const auto id = state.run_id;

    require(!service.start_script(0, SOURCE) && service.script_snapshot().run_id == id, "Missing bindings must not replace an existing accepted run.");
}

void plain_scripts_retain_session_binding() {
    enum class Change {
        None,
        Generation,
        Identity,
        Readiness,
        Disconnect
    };

    for (const auto change : {Change::None, Change::Generation, Change::Identity, Change::Readiness, Change::Disconnect}) {
        boost::asio::io_context context;
        std::optional<m1tmc::SessionSnapshot> session = m1tmc::SessionSnapshot{7, m1tmc::ProtocolState::Play, 772, true, true};
        session->identity = "accepted-connection";
        session->protocol_generation = 3;
        unsigned sends = 0;
        ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, std::string> {
            return ++sends;
        },
            {}, {}, {}, [&](auto) {
                return session;
            });
        runner.run(7, 772, "wait 50\nsend c2s 0x34 0005");
        context.poll();

        require(runner.snapshot().active() && sends == 0, "A plain script must wait before its explicitly requested send.");

        switch (change) {
        case Change::None:
            break;
        case Change::Generation:
            ++session->protocol_generation;
            break;
        case Change::Identity:
            session->identity = "replacement-connection";
            break;
        case Change::Readiness:
            session->ready = false;
            break;
        case Change::Disconnect:
            session.reset();
            break;
        }

        context.run_for(milliseconds(200));

        if (change == Change::None) {
            require(sends == 1 && runner.snapshot().phase == ExperimentPhase::Completed, "A plain script must still send on its unchanged accepted connection.");

        } else {
            require(sends == 0 && runner.snapshot().phase == ExperimentPhase::Failed, "Plain scripts must reject changed connection identity, generation, readiness or lifetime before sending.");
        }

        session.reset();
        const auto run = runner.snapshot().run_id;
        runner.run(7, 772, "send c2s 0x34 0005");

        require(runner.snapshot().run_id == run, "A missing connection must reject a plain script before accepting a new execution.");
    }
}


void scripts_and_campaigns_share_execution_ownership() {
    CampaignServiceHarness service;
    const m1tmc::PacketMutationSource source{1, 81, {772, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer}, {0x34, {std::byte{0}, std::byte{2}}}};
    const auto recipe = m1tmc::parse_packet_mutation_recipe("field slotId 0,1");

    require(recipe.has_value(), "The execution ownership fixture recipe must parse.");

    const auto batch = m1tmc::generate_packet_mutations(source, *recipe);

    require(batch.has_value(), "The execution ownership fixture batch must generate.");

    const auto script = service.start_script(0, "protocol 772\nwait 1000\nshow-any number 42");

    require(script.has_value(), "A local script must start through the shared service.");
    require(!service.accept_campaign(7, *batch, {1, 2, 0}, {}, true) && service.campaign_snapshot().run_id == 0, "The TUI campaign path must reject an active script without accepting or queuing cases.");

    service.stop_script(*script);
    const auto campaign = service.accept_campaign(7, *batch, {1, 2, 0}, {}, true);

    require(campaign.has_value(), "Stopping the script must allow an explicitly requested campaign.");
    require(!service.start_script(0, "protocol 772\nshow-any number 42") && service.script_snapshot().run_id == *script, "An active campaign must reject a script without replacing its last accepted result.");

    m1tmc::test::run_until(service.io_context(), [&] {
        return service.sends == 1;
    },
        "The campaign must queue its first write before Stop.");

    require(service.campaign_snapshot().cases.front().status == m1tmc::PacketCampaignCaseStatus::Queued, "The queued campaign write must still await transport confirmation before Stop.");

    service.stop_campaign(*campaign);

    require(service.sends == 1 && service.campaign_snapshot().status == m1tmc::PacketCampaignStatus::Stopping, "Stopping a campaign with a queued write must retain its pending transport outcome.");
    require(!service.start_script(0, "protocol 772\nshow-any number 42"), "A stopping campaign must retain execution ownership until its queued write resolves.");

    service.confirm_write();
    const auto next = service.start_script(0, "protocol 772\nshow-any number 42");

    require(next && *next > *script, "A resolved campaign must release execution ownership for the next explicit script.");

    service.io_context().restart();
    service.io_context().run();

    require(service.script_snapshot().phase == ExperimentPhase::Completed && service.sends == 1, "The next local calculation must complete without executing cancelled campaign cases.");
}

void live_lifetimes() {
    boost::asio::io_context context;
    m1tmc::SessionSnapshot session{7, m1tmc::ProtocolState::Play, 772, true, true};
    session.identity = "original-connection";
    session.protocol_generation = 5;
    m1tmc::EntityRecord entity;
    entity.id = 43;
    entity.generation = 12;
    entity.world = 3;
    entity.protocol = 772;
    entity.state = m1tmc::EntityState::Spawned;
    entity.type_name = "zombie";
    entity.position = m1tmc::EntityPosition{};
    entity.position->x = 1;
    entity.position->y = 64;
    entity.position->z = 2;
    const json reference{{"kind", "entity_reference"}, {"entityId", 43}, {"localPlayer", false}, {"session", session.identity}, {"protocolGeneration", "5"}, {"world", "3"}, {"lifetime", "12"}};
    ExperimentInputs inputs{{"target", reference}};
    unsigned sends = 0;
    ExperimentRunner runner(context, [&](auto, const auto&, auto) -> std::expected<std::uint64_t, std::string> {
        return ++sends;
    },
        {}, {}, {}, [&](auto) {
            return std::optional{session};
        },
        [&](auto, auto) {
            return std::optional{entity};
        });

    require(runner.run(0, 772, SOURCE, nullptr, {}, inputs).contains("original") && runner.snapshot().run_id == 0, "A live reference must never run as a local snapshot by accident.");

    const std::string live = "protocol 772\ninput target object\nshow-any object {\"operation\":\"entity_state\",\"inputs\":[{\"input\":\"target\"}]}";
    runner.run(7, 772, live, nullptr, {}, inputs);
    context.run_for(milliseconds(20));

    require(runner.snapshot().phase == ExperimentPhase::Completed && runner.snapshot().shown_values->at(3)->value.at("entityId") == 43, "Bound native entity_state must resolve the exact tracked lifetime.");

    const std::string delayed = "protocol 772\ninput target object\nwait 100\nsend c2s 0x34 0005";

    for (const auto condition : {0, 1, 2, 3}) {
        entity.generation = 12;
        entity.world = 3;
        entity.state = m1tmc::EntityState::Spawned;
        session.protocol_generation = 5;
        context.restart();
        runner.run(7, 772, delayed, nullptr, {}, inputs);
        context.run_for(milliseconds(10));

        if (condition == 0) {
            ++entity.generation;
        } else if (condition == 1) {
            ++entity.world;
        } else if (condition == 2) {
            entity.state = m1tmc::EntityState::Removed;
        } else {
            ++session.protocol_generation;
        }

        context.run_for(milliseconds(140));

        require(runner.snapshot().phase == ExperimentPhase::Failed && sends == 0, "ID reuse, world changes, despawn and protocol transitions must cancel later actions without queuing traffic.");
    }

    entity.generation = 12;
    entity.world = 3;
    entity.state = m1tmc::EntityState::Spawned;
    session.protocol_generation = 5;
    context.restart();
    runner.run(7, 772, delayed, nullptr, {}, inputs);
    context.run_for(milliseconds(10));
    runner.stop();
    context.run_for(milliseconds(140));

    require(runner.snapshot().phase == ExperimentPhase::Stopped && sends == 0, "Stop must cancel pending target-bound actions without forwarding traffic.");

    context.restart();
    const std::string workflow = "protocol 772\nstore selected object " + json{{"operation", "entity_state"}, {"inputs", {json{{"object", reference}}}}}.dump() +
                                 "\nwait 100\nsend c2s 0x34 0005";
    runner.run(7, 772, workflow);
    context.run_for(milliseconds(10));
    ++entity.generation;
    context.run_for(milliseconds(140));

    require(runner.snapshot().phase == ExperimentPhase::Failed && sends == 0, "Workflow entity reads must pin their resolved lifetime before later consequential steps, including after values are stored.");

    context.restart();
    runner.run(0, 772, SOURCE, nullptr, {}, {{"target", {{"kind", "entity_snapshot"}, {"entityId", 43}}}});
    context.run_for(milliseconds(20));

    require(runner.snapshot().phase == ExperimentPhase::Completed, "A recorded snapshot must remain inspectable after the corresponding live lifetime ends.");
}

}

int main() {
    try {
        declarations_and_limits();
        immutable_local_inputs();
        plain_scripts_retain_session_binding();
        scripts_and_campaigns_share_execution_ownership();
        live_lifetimes();
        std::puts("PASS: typed Script inputs, immutable snapshots, native entity reads and bound lifetime safeguards");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
